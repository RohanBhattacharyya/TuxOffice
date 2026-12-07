/*
 * Wayland window handling
 *
 * Copyright 2020 Alexandros Frantzis for Collabora Ltd
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <assert.h>
#include <math.h>
#include <stdlib.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS

#include "waylanddrv.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(waylanddrv);
WINE_DECLARE_DEBUG_CHANNEL(uistack);


static int wayland_win_data_cmp_rb(const void *key,
                                   const struct rb_entry *entry)
{
    HWND key_hwnd = (HWND)key; /* cast to work around const */
    const struct wayland_win_data *entry_win_data =
        RB_ENTRY_VALUE(entry, const struct wayland_win_data, entry);

    if (key_hwnd < entry_win_data->hwnd) return -1;
    if (key_hwnd > entry_win_data->hwnd) return 1;
    return 0;
}

static pthread_mutex_t win_data_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct rb_tree win_data_rb = { wayland_win_data_cmp_rb };
static BOOL is_mso_border_effect_window(HWND hwnd);
static void foreign_popup_release(struct wayland_win_data *data);

/***********************************************************************
 *           wayland_win_data_create
 *
 * Create a data window structure for an existing window.
 */
static struct wayland_win_data *wayland_win_data_create(HWND hwnd, const struct window_rects *rects)
{
    struct wayland_win_data *data;
    struct rb_entry *rb_entry;
    HWND parent;

    /* Don't create win data for desktop or HWND_MESSAGE windows. */
    if (!(parent = NtUserGetAncestor(hwnd, GA_PARENT))) return NULL;
    if (parent != NtUserGetDesktopWindow() && !NtUserGetAncestor(parent, GA_PARENT))
        return NULL;

    if (!(data = calloc(1, sizeof(*data)))) return NULL;

    data->hwnd = hwnd;
    data->rects = *rects;
    data->mso_border_effect = is_mso_border_effect_window(hwnd);
    wl_list_init(&data->overlays);
    wl_list_init(&data->foreign_popups);

    pthread_mutex_lock(&win_data_mutex);

    /* Check that another thread hasn't already created the wayland_win_data. */
    if ((rb_entry = rb_get(&win_data_rb, hwnd)))
    {
        free(data);
        return RB_ENTRY_VALUE(rb_entry, struct wayland_win_data, entry);
    }

    rb_put(&win_data_rb, hwnd, &data->entry);

    TRACE("hwnd=%p\n", data->hwnd);

    return data;
}

/***********************************************************************
 *           wayland_win_data_destroy
 */
static void wayland_win_data_destroy(struct wayland_win_data *data)
{
    TRACE("hwnd=%p\n", data->hwnd);

    rb_remove(&win_data_rb, &data->entry);

    pthread_mutex_unlock(&win_data_mutex);

    if (data->foreign_root)
        NtUserPostMessage(data->foreign_root, WM_WAYLAND_FOREIGN_POPUP, (WPARAM)data->hwnd, 0);
    foreign_popup_release(data);
    wayland_destroy_overlays(data);
    if (data->wayland_surface) wayland_surface_destroy(data->wayland_surface);
    if (data->window_contents) wayland_shm_buffer_unref(data->window_contents);
    free(data);
}

/***********************************************************************
 *           wayland_win_data_get_nolock
 *
 * Return the data structure associated with a window. This function does
 * not lock the win_data_mutex, so it must be externally synchronized.
 */
struct wayland_win_data *wayland_win_data_get_nolock(HWND hwnd)
{
    struct rb_entry *rb_entry;

    if ((rb_entry = rb_get(&win_data_rb, hwnd)))
        return RB_ENTRY_VALUE(rb_entry, struct wayland_win_data, entry);

    return NULL;
}

/***********************************************************************
 *           wayland_win_data_get
 *
 * Lock and return the data structure associated with a window.
 */
struct wayland_win_data *wayland_win_data_get(HWND hwnd)
{
    struct wayland_win_data *data;

    pthread_mutex_lock(&win_data_mutex);
    if ((data = wayland_win_data_get_nolock(hwnd))) return data;
    pthread_mutex_unlock(&win_data_mutex);

    return NULL;
}

/***********************************************************************
 *           wayland_win_data_release
 *
 * Release the data returned by wayland_win_data_get.
 */
void wayland_win_data_release(struct wayland_win_data *data)
{
    assert(data);
    pthread_mutex_unlock(&win_data_mutex);
}

/* The frame that Windows places outside the monitor when it maximizes a
 * window, as in get_min_max_info(). */
static SIZE wayland_maximized_frame(HWND hwnd, DWORD style, UINT dpi)
{
    RECT frame = {0};
    SIZE size;

    NtUserAdjustWindowRect(&frame, (style & WS_CAPTION) == WS_CAPTION ? style & ~WS_BORDER : style,
                           FALSE, NtUserGetWindowLongW(hwnd, GWL_EXSTYLE), dpi);
    size.cx = max(0, (int)-frame.left);
    size.cy = max(0, (int)-frame.top);
    return size;
}

static void wayland_win_data_get_config(struct wayland_win_data *data,
                                        struct wayland_window_config *conf)
{
    struct wayland_win_data *root_data;
    enum wayland_surface_config_state window_state = 0;
    DWORD style = NtUserGetWindowLongW(data->hwnd, GWL_STYLE);
    UINT dpi = NtUserGetWinMonitorDpi(data->hwnd, MDT_RAW_DPI);

    /* A minimized window has the small iconic rectangle far off the screen.
     * The compositor shows nothing of a minimized toplevel, and restores it
     * as it was, so keep its geometry and state for then. */
    conf->minimized = (style & WS_MINIMIZE) && !(style & WS_CHILD);
    if (conf->minimized && !IsRectEmpty(&conf->rect))
    {
        conf->visible = (style & WS_VISIBLE) == WS_VISIBLE;
        conf->managed = data->managed;
        return;
    }

    conf->rect = data->rects.window;
    conf->client_rect = data->rects.client;
    conf->region_clip = data->region_clip;
    conf->region_clipped = data->region_clipped;
    /* Win32u gives child rectangles in parent-client coordinates. Wayland
     * subsurface placement subtracts the root's screen rectangle, so first
     * express a child's rectangles in that same coordinate system. Keep the
     * mapping relative to the root client to handle monitor DPI/origins. */
    if (data->root_hwnd && data->root_hwnd != data->hwnd &&
        (root_data = wayland_win_data_get_nolock(data->root_hwnd)))
    {
        int x = root_data->rects.client.left + data->root_client_offset.x;
        int y = root_data->rects.client.top + data->root_client_offset.y;
        OffsetRect(&conf->rect, x, y);
        OffsetRect(&conf->client_rect, x, y);
    }

    TRACE("window=%s style=%#x\n", wine_dbgstr_rect(&conf->rect), style);

    /* The fullscreen state is implied by the window position and style. */
    if (data->is_fullscreen)
    {
        /* A window that keeps its caption and its resizing frame is a normal
         * window which happens to cover the monitor, not a fullscreen one:
         * applications drop their decorations when they go fullscreen. Making
         * it fullscreen would leave it stuck to the monitor, since a Wayland
         * fullscreen window cannot be moved or resized. */
        if ((style & WS_CAPTION) == WS_CAPTION && (style & WS_THICKFRAME))
        {
            if (style & WS_MAXIMIZE)
                window_state |= WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED;
        }
        else if (!(style & WS_MINIMIZE))
            window_state |= WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN;
    }
    else if (style & WS_MAXIMIZE)
    {
        window_state |= WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED;
    }

    conf->state = window_state;
    if (!dpi) dpi = NtUserGetSystemDpiForProcess(NULL);
    conf->max_frame.cx = conf->max_frame.cy = 0;
    if (window_state == WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED && !(style & WS_CHILD))
        conf->max_frame = wayland_maximized_frame(data->hwnd, style, dpi);
    conf->scale = dpi / 96.0;
    conf->visible = (style & WS_VISIBLE) == WS_VISIBLE;
    conf->managed = data->managed;
}

static void reapply_cursor_clipping(void)
{
    RECT rect;
    UINT context = NtUserSetThreadDpiAwarenessContext(NTUSER_DPI_PER_MONITOR_AWARE);
    if (NtUserGetClipCursor(&rect )) NtUserClipCursor(&rect);
    NtUserSetThreadDpiAwarenessContext(context);
}

/* Pass through mouse events for layered, transparent windows, to match
 * Windows behavior. Child windows only get a subsurface to host their
 * client surface; their pointer input belongs to the toplevel, which
 * routes it to the right child by position. */
static void update_input_region(struct wayland_surface *surface, enum wayland_surface_role role,
                                DWORD style, DWORD exstyle)
{
    struct wl_region *input_region;

    input_region = (((exstyle & WS_EX_TRANSPARENT) && (exstyle & WS_EX_LAYERED)) ||
                    (role == WAYLAND_SURFACE_ROLE_SUBSURFACE && (style & WS_CHILD))) ?
                   wl_compositor_create_region(process_wayland.wl_compositor) :
                   NULL;
    wl_surface_set_input_region(surface->wl_surface, input_region);
    if (input_region) wl_region_destroy(input_region);
}

static BOOL wayland_win_data_create_wayland_surface(struct wayland_win_data *data, struct wayland_surface *toplevel_surface)
{
    struct wayland_client_surface *client = data->client_surface;
    struct wayland_surface *surface;
    enum wayland_surface_role role;
    BOOL visible;
    DWORD style = NtUserGetWindowLongW(data->hwnd, GWL_STYLE);
    DWORD exstyle = NtUserGetWindowLongW(data->hwnd, GWL_EXSTYLE);

    TRACE("hwnd=%p\n", data->hwnd);

    /* No path, including GPU client-surface creation, may promote an
     * unowned Office shadow strip to an independent desktop window. */
    if (data->mso_border_effect && !toplevel_surface) return FALSE;

    visible = ((style & WS_VISIBLE) == WS_VISIBLE) &&
               (!(exstyle & WS_EX_LAYERED) || data->layered_attribs_set || data->client_surface);

    if (!visible) role = WAYLAND_SURFACE_ROLE_NONE;
    else if (toplevel_surface) role = WAYLAND_SURFACE_ROLE_SUBSURFACE;
    else role = WAYLAND_SURFACE_ROLE_TOPLEVEL;

    /* we can temporarily clear the role of a surface but cannot assign a different one after it's set */
    if ((surface = data->wayland_surface) && role && surface->role && surface->role != role)
    {
        if (client) wayland_client_surface_attach(client, NULL);
        wayland_destroy_overlays(data);
        wayland_surface_destroy(data->wayland_surface);
        data->wayland_surface = NULL;
    }

    if (!(surface = data->wayland_surface) && !(surface = wayland_surface_create(data->hwnd))) return FALSE;

    update_input_region(surface, role, style, exstyle);

    /* A window the application restored, which the compositor would not
     * activate (PowerPoint after a screen recording, when the recorder had the
     * focus): show it again. */
    if (role == WAYLAND_SURFACE_ROLE_TOPLEVEL && surface->minimized && surface->restore_refused &&
        !(style & WS_MINIMIZE))
        wayland_surface_clear_role(surface);

    /* If the window is a visible toplevel make it a wayland
     * xdg_toplevel. Otherwise keep it role-less to avoid polluting the
     * compositor with empty xdg_toplevels. */
    switch (role)
    {
    case WAYLAND_SURFACE_ROLE_NONE:
        wayland_surface_clear_role(surface);
        break;
    case WAYLAND_SURFACE_ROLE_TOPLEVEL:
        wayland_surface_make_toplevel(surface);
        break;
    case WAYLAND_SURFACE_ROLE_SUBSURFACE:
        wayland_surface_make_subsurface(surface, toplevel_surface);
        break;
    }

    if (visible && client) wayland_client_surface_attach(client, data->hwnd);
    wayland_win_data_get_config(data, &surface->window);

    /* Size/position changes affect the effective pointer constraint, so update
     * it as needed. */
    if (data->hwnd == NtUserGetForegroundWindow()) reapply_cursor_clipping();

    TRACE("hwnd=%p surface=%p=>%p\n", data->hwnd, data->wayland_surface, surface);
    data->wayland_surface = surface;
    return TRUE;
}

static void wayland_surface_update_state_toplevel(struct wayland_surface *surface)
{
    BOOL processing_config = surface->processing.serial &&
                             !surface->processing.processed;

    TRACE("hwnd=%p window_state=%#x %s->state=%#x\n",
          surface->hwnd, surface->window.state,
          processing_config ? "processing" : "current",
          processing_config ? surface->processing.state : surface->current.state);

    /* If we are not processing a compositor requested config, use the
     * window state to determine and update the Wayland state. */
    if (!processing_config)
    {
         /* First do all state unsettings, before setting new state. Some
          * Wayland compositors misbehave if the order is reversed. */
        if (!(surface->window.state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED) &&
            (surface->current.state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED))
        {
            xdg_toplevel_unset_maximized(surface->xdg_toplevel);
        }
        if (!(surface->window.state & WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN) &&
            (surface->current.state & WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN))
        {
            xdg_toplevel_unset_fullscreen(surface->xdg_toplevel);
        }

        if ((surface->window.state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED) &&
           !(surface->current.state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED))
        {
            xdg_toplevel_set_maximized(surface->xdg_toplevel);
        }
        if ((surface->window.state & WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN) &&
           !(surface->current.state & WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN))
        {
            xdg_toplevel_set_fullscreen(surface->xdg_toplevel, NULL);
        }

        if (surface->window.minimized && !surface->minimized)
        {
            xdg_toplevel_set_minimized(surface->xdg_toplevel);
            surface->minimized = TRUE;
            surface->restore_requested = surface->restore_refused = FALSE;
        }
        else if (!surface->window.minimized && surface->minimized && !surface->restore_requested)
        {
            surface->restore_requested = TRUE;
            wayland_surface_request_restore(surface);
        }
    }
    else
    {
        surface->processing.processed = TRUE;
    }
}

static void wayland_win_data_update_wayland_state(struct wayland_win_data *data)
{
    struct wayland_surface *surface = data->wayland_surface;

    switch (surface->role)
    {
    case WAYLAND_SURFACE_ROLE_NONE:
        break;
    case WAYLAND_SURFACE_ROLE_TOPLEVEL:
        if (!surface->xdg_surface) break; /* surface role has been cleared */
        wayland_surface_update_state_toplevel(surface);
        break;
    case WAYLAND_SURFACE_ROLE_SUBSURFACE:
        TRACE("hwnd=%p subsurface parent=%p\n", surface->hwnd, surface->toplevel_hwnd);
        /* Although subsurfaces don't have a dedicated surface config mechanism,
         * we use the config fields to mark them as updated. */
        surface->processing.serial = 1;
        surface->processing.processed = TRUE;
        break;
    }

    wl_display_flush(process_wayland.wl_display);
}

static BOOL is_managed(HWND hwnd)
{
    struct wayland_win_data *data = wayland_win_data_get(hwnd);
    BOOL ret = data && data->managed;
    if (data) wayland_win_data_release(data);
    return ret;
}

static HWND *build_hwnd_list(void)
{
    NTSTATUS status;
    HWND *list;
    ULONG count = 128;

    for (;;)
    {
        if (!(list = malloc(count * sizeof(*list)))) return NULL;
        status = NtUserBuildHwndList(0, 0, 0, 0, 0, count, list, &count);
        if (!status) return list;
        free(list);
        if (status != STATUS_BUFFER_TOO_SMALL) return NULL;
    }
}

static BOOL has_owned_popups(HWND hwnd)
{
    HWND *list;
    UINT i;
    BOOL ret = FALSE;

    if (!(list = build_hwnd_list())) return FALSE;

    for (i = 0; list[i] != HWND_BOTTOM; i++)
    {
        if (list[i] == hwnd) break;  /* popups are always above owner */
        if (NtUserGetWindowRelative(list[i], GW_OWNER) != hwnd) continue;
        if ((ret = is_managed(list[i]))) break;
    }

    free(list);
    return ret;
}

static inline HWND get_active_window(void)
{
    GUITHREADINFO info;
    info.cbSize = sizeof(info);
    return NtUserGetGUIThreadInfo(GetCurrentThreadId(), &info) ? info.hwndActive : 0;
}

/***********************************************************************
 *		is_window_managed
 *
 * Check if a given window should be managed
 */
static BOOL is_window_managed(HWND hwnd, UINT swp_flags, BOOL fullscreen)
{
    DWORD style, ex_style;

    /* child windows are not managed */
    style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
    if ((style & (WS_CHILD|WS_POPUP)) == WS_CHILD) return FALSE;
    /* tool popups (tooltips, menus, flyouts) stay attached to the window they
     * belong to, even when active, since a Wayland toplevel cannot be
     * positioned. They do not always have an owner, tooltips of an application
     * that makes its own often have none, and without this they would show up
     * as separate windows. */
    ex_style = NtUserGetWindowLongW(hwnd, GWL_EXSTYLE);
    if ((style & WS_POPUP) && !(style & (WS_CAPTION|WS_THICKFRAME)) &&
        (ex_style & WS_EX_TOOLWINDOW))
        return FALSE;
    /* activated windows are managed */
    if (!(swp_flags & (SWP_NOACTIVATE|SWP_HIDEWINDOW))) return TRUE;
    if (hwnd == get_active_window()) return TRUE;
    /* windows with caption are managed */
    if ((style & WS_CAPTION) == WS_CAPTION) return TRUE;
    /* windows with thick frame are managed */
    if (style & WS_THICKFRAME) return TRUE;
    if (style & WS_POPUP)
    {
        /* popup with sysmenu == caption are managed */
        if (style & WS_SYSMENU) return TRUE;
        /* full-screen popup windows are managed */
        if (fullscreen) return TRUE;
    }
    /* application windows are managed */
    if (ex_style & WS_EX_APPWINDOW) return TRUE;
    /* windows that own popups are managed */
    if (has_owned_popups(hwnd)) return TRUE;
    /* default: not managed */
    return FALSE;
}

/***********************************************************************
 *           WAYLAND_DestroyWindow
 */
void WAYLAND_DestroyWindow(HWND hwnd)
{
    HWND toplevel = NtUserGetAncestor(hwnd, GA_ROOT);
    struct wayland_win_data *data;
    BOOL restack;

    TRACE("%p\n", hwnd);

    wayland_forget_foreign_child(hwnd);
    if (!(data = wayland_win_data_get(hwnd))) return;
    wayland_win_data_destroy(data);

    /* drop the overlay a destroyed child may have */
    if (!toplevel || toplevel == hwnd || !(data = wayland_win_data_get(toplevel))) return;
    if ((restack = !wl_list_empty(&data->overlays))) data->restack_pending = TRUE;
    wayland_win_data_release(data);
    if (restack) wayland_restack_client_surfaces(toplevel);
}

/***********************************************************************
 *           WAYLAND_WindowPosChanging
 */
BOOL WAYLAND_WindowPosChanging(HWND hwnd, UINT swp_flags, BOOL shaped, const struct window_rects *rects)
{
    struct wayland_win_data *data = wayland_win_data_get(hwnd);

    TRACE("hwnd %p, swp_flags %04x, shaped %u, rects %s\n", hwnd, swp_flags, shaped, debugstr_window_rects(rects));

    if (!data && !(data = wayland_win_data_create(hwnd, rects))) return FALSE;

    wayland_win_data_release(data);

    return TRUE;
}

/* WebView2 hosted through a composition visual, as Office's Help and other
 * task panes, falls back to an unowned, non-activating tool window over the
 * host's pane when it cannot use DirectComposition. Its host is the window
 * of the process that started this one under the middle of the popup. */
static HWND get_host_window(HWND hwnd)
{
    DWORD exstyle = NtUserGetWindowLongW(hwnd, GWL_EXSTYLE), pid;
    PROCESS_BASIC_INFORMATION info;
    HWND *list, host = 0;
    ULONG count = 128, i;
    NTSTATUS status;
    POINT center;
    RECT rect, popup;

    if ((exstyle & (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW)) != (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW)) return 0;
    if (NtQueryInformationProcess(GetCurrentProcess(), ProcessBasicInformation, &info, sizeof(info), NULL))
        return 0;
    if (!NtUserGetWindowRect(hwnd, &popup, NtUserGetDpiForWindow(hwnd))) return 0;
    center.x = (popup.left + popup.right) / 2;
    center.y = (popup.top + popup.bottom) / 2;

    for (;;)
    {
        if (!(list = malloc(count * sizeof(*list)))) return 0;
        if (!(status = NtUserBuildHwndList(0, 0, FALSE, FALSE, 0, count, list, &count))) break;
        free(list);
        if (status != STATUS_BUFFER_TOO_SMALL) return 0;
    }
    /* toplevels from the top; the list ends with HWND_BOTTOM */
    for (i = 0; i + 1 < count && !host; i++)
    {
        if (list[i] == hwnd || !NtUserIsWindowVisible(list[i])) continue;
        NtUserGetWindowThread(list[i], &pid);
        if (pid != info.InheritedFromUniqueProcessId) continue;
        if (NtUserGetWindowLongW(list[i], GWL_STYLE) & WS_POPUP && !NtUserGetWindowRelative(list[i], GW_OWNER) &&
            (NtUserGetWindowLongW(list[i], GWL_STYLE) & WS_CAPTION) != WS_CAPTION) continue;
        /* A popup that covers the whole window is not one of its dropdowns but
         * an overlay of its own, as the area chooser of PowerPoint's screen
         * recorder over the whole screen. */
        if (NtUserGetWindowRect(list[i], &rect, NtUserGetDpiForWindow(hwnd)) &&
            center.x >= rect.left && center.x < rect.right && center.y >= rect.top && center.y < rect.bottom &&
            !(popup.left <= rect.left && popup.top <= rect.top && popup.right >= rect.right && popup.bottom >= rect.bottom))
            host = list[i];
    }
    free(list);
    return host;
}

/* A popup owned by a window of another process, as the panes, tooltips and
 * dropdowns of a web view hosted in an Office window, cannot be a subsurface
 * of its owner's surface, and an xdg_toplevel for it would take the keyboard
 * focus from the owner and land anywhere. The owner's process shows it. */
static HWND get_foreign_popup_root(HWND hwnd, DWORD *pid)
{
    DWORD style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
    HWND owner;

    *pid = 0;
    if ((style & (WS_POPUP | WS_CHILD)) != WS_POPUP || (style & WS_CAPTION) == WS_CAPTION) return 0;
    if (!(owner = NtUserGetWindowRelative(hwnd, GW_OWNER)) && !(owner = get_host_window(hwnd))) return 0;
    if (!(owner = NtUserGetAncestor(owner, GA_ROOT))) return 0;
    /* A minimized or hidden owner has no surface to show it in, as
     * PowerPoint's frame while its screen recording helper shows the area
     * selection overlay; the popup then needs a surface of its own. */
    if ((NtUserGetWindowLongW(owner, GWL_STYLE) & (WS_VISIBLE | WS_MINIMIZE)) != WS_VISIBLE) return 0;
    NtUserGetWindowThread(owner, pid);
    return *pid && *pid != GetCurrentProcessId() ? owner : 0;
}

static void foreign_popup_release(struct wayland_win_data *data)
{
    if (data->foreign_shared) NtUnmapViewOfSection(GetCurrentProcess(), data->foreign_shared);
    if (data->foreign_section) NtClose(data->foreign_section);
    data->foreign_shared = NULL;
    data->foreign_section = 0;
    data->foreign_remote = 0;
}

/* Copies the popup's pixels into the section shared with its owner's process,
 * and returns the handle of that section in that process. */
static HANDLE foreign_popup_export(struct wayland_win_data *data, struct wayland_shm_buffer *buffer)
{
    SIZE_T pixels = (SIZE_T)buffer->width * buffer->height * WINEWAYLAND_BYTES_PER_PIXEL, view_size = 0;
    struct wayland_foreign_popup_shared *shared = data->foreign_shared;
    OBJECT_ATTRIBUTES attr;
    LARGE_INTEGER size;
    HANDLE process;
    CLIENT_ID cid;

    if (shared && (shared->width != buffer->width || shared->height != buffer->height))
        foreign_popup_release(data);
    if (!data->foreign_section)
    {
        size.QuadPart = WAYLAND_FOREIGN_POPUP_PIXELS + pixels;
        if (NtCreateSection(&data->foreign_section, SECTION_ALL_ACCESS, NULL, &size, PAGE_READWRITE, SEC_COMMIT, 0))
            return 0;
        if (NtMapViewOfSection(data->foreign_section, GetCurrentProcess(), (void **)&data->foreign_shared, 0, 0,
                               NULL, &view_size, ViewShare, 0, PAGE_READWRITE))
        {
            foreign_popup_release(data);
            return 0;
        }
        InitializeObjectAttributes(&attr, NULL, 0, NULL, NULL);
        cid.UniqueProcess = ULongToHandle(data->foreign_pid);
        cid.UniqueThread = 0;
        if (!NtOpenProcess(&process, PROCESS_DUP_HANDLE, &attr, &cid))
        {
            NtDuplicateObject(GetCurrentProcess(), data->foreign_section, process, &data->foreign_remote,
                              0, 0, DUPLICATE_SAME_ACCESS);
            NtClose(process);
        }
        if (!data->foreign_remote)
        {
            WARN("cannot share popup %p with process %04x\n", data->hwnd, (int)data->foreign_pid);
            foreign_popup_release(data);
            return 0;
        }
        shared = data->foreign_shared;
        shared->width = buffer->width;
        shared->height = buffer->height;
        shared->magic = WAYLAND_FOREIGN_POPUP_MAGIC;
    }
    shared = data->foreign_shared;
    shared->format = buffer->format;
    memcpy((char *)shared + WAYLAND_FOREIGN_POPUP_PIXELS, buffer->map_data, pixels);
    InterlockedIncrement(&shared->serial);
    return data->foreign_remote;
}

static BOOL is_mso_border_effect_window(HWND hwnd)
{
    static const WCHAR border_effect[] = u"MSO_BORDEREFFECT_WINDOW_CLASS";
    WCHAR class_name[ARRAY_SIZE(border_effect)];
    UNICODE_STRING name = {.Buffer = class_name, .MaximumLength = sizeof(class_name)};
    return NtUserGetClassName(hwnd, FALSE, &name) == ARRAY_SIZE(border_effect) - 1 &&
           !wcsncmp(class_name, border_effect, ARRAY_SIZE(border_effect) - 1);
}

/* Office's frame shadow strips have neither a parent nor an owner, and are
 * outside the frame, so WindowFromPoint cannot find the frame behind them.
 * Match their edges to a managed window in this process instead. Called with
 * win_data_mutex held; use only cached rectangles, never Wine window calls. */
static HWND find_mso_border_parent(HWND hwnd, HWND active, const RECT *border)
{
    struct wayland_win_data *candidate;
    LONGLONG best_score = 129;
    HWND best = NULL;

    RB_FOR_EACH_ENTRY(candidate, &win_data_rb, struct wayland_win_data, entry)
    {
        const RECT *frame = &candidate->rects.window;
        LONGLONG score;

        if (candidate->hwnd == hwnd || !candidate->managed || !candidate->wayland_surface ||
            frame->right <= frame->left || frame->bottom <= frame->top) continue;

        if ((LONGLONG)border->right - border->left > (LONGLONG)border->bottom - border->top)
            score = llabs((LONGLONG)border->left - frame->left) +
                    llabs((LONGLONG)border->right - frame->right) +
                    min(llabs((LONGLONG)border->bottom - frame->top),
                        llabs((LONGLONG)border->top - frame->bottom));
        else
            score = llabs((LONGLONG)border->top - frame->top) +
                    llabs((LONGLONG)border->bottom - frame->bottom) +
                    min(llabs((LONGLONG)border->right - frame->left),
                        llabs((LONGLONG)border->left - frame->right));

        if (score <= 128 && (score < best_score || (score == best_score && candidate->hwnd == active)))
        {
            best_score = score;
            best = candidate->hwnd;
        }
    }
    return best;
}

/***********************************************************************
 *           WAYLAND_WindowPosChanged
 */
/* The largest rectangle inside a region, from its y-x banded rectangles: a
 * rectangle spans contiguous bands and lies in the intersection of their
 * spans. A beak or rounded corner splits the region into one band per
 * scanline, so the largest single rectangle can miss most of the window. */
static INT64 get_largest_region_rect(const RECT *rects, UINT count, RECT *best_rect)
{
    LONG (*spans)[2], (*next)[2];
    UINT *bands, band_count = 0, span_count, next_count, i, j, k, a, b;
    INT64 best = 0, area;

    if (!count) return 0;
    bands = malloc((count + 1) * sizeof(*bands));
    spans = malloc(count * sizeof(*spans));
    next = malloc(count * sizeof(*next));
    if (!bands || !spans || !next) goto done;

    for (i = 0; i < count; i++)
        if (!i || rects[i].top != rects[i - 1].top) bands[band_count++] = i;
    bands[band_count] = count;

    for (i = 0; i < band_count; i++)
    {
        /* The spans of band i, joining touching rectangles. */
        span_count = 0;
        for (k = bands[i]; k < bands[i + 1]; k++)
        {
            if (span_count && rects[k].left <= spans[span_count - 1][1])
                spans[span_count - 1][1] = max(spans[span_count - 1][1], rects[k].right);
            else
            {
                spans[span_count][0] = rects[k].left;
                spans[span_count++][1] = rects[k].right;
            }
        }
        for (j = i; span_count; j++)
        {
            if (j > i)
            {
                if (j == band_count || rects[bands[j]].top != rects[bands[j - 1]].bottom) break;
                /* Intersect the spans so far with band j's rectangles. */
                next_count = 0;
                for (a = 0, b = bands[j]; a < span_count && b < bands[j + 1];)
                {
                    LONG left = max(spans[a][0], rects[b].left), right = min(spans[a][1], rects[b].right);
                    if (left < right)
                    {
                        if (next_count && left <= next[next_count - 1][1])
                            next[next_count - 1][1] = max(next[next_count - 1][1], right);
                        else
                        {
                            next[next_count][0] = left;
                            next[next_count++][1] = right;
                        }
                    }
                    if (spans[a][1] < rects[b].right) a++;
                    else b++;
                }
                memcpy(spans, next, next_count * sizeof(*spans));
                span_count = next_count;
            }
            for (k = 0; k < span_count; k++)
            {
                area = (INT64)(spans[k][1] - spans[k][0]) * (rects[bands[j]].bottom - rects[bands[i]].top);
                if (area <= best) continue;
                best = area;
                SetRect(best_rect, spans[k][0], rects[bands[i]].top, spans[k][1], rects[bands[j]].bottom);
            }
        }
    }

done:
    free(bands);
    free(spans);
    free(next);
    return best;
}

/* Windows clips child windows, and so their GPU contents, to their toplevel's
 * window region. A Wayland subsurface can only be cropped to a rectangle: use
 * the largest one inside the region. Office's callouts trim an 11 pixel strip
 * from their region and shape a beak in it; their DirectUI child drew the
 * whole window, so the trimmed strips showed as solid bands. */
static BOOL get_region_clip(HWND hwnd, const RECT *window, UINT raw_dpi, RECT *clip)
{
    HRGN region;
    RGNDATA *data = NULL;
    INT64 best = 0;
    UINT dpi;
    int type;

    if (!(region = NtGdiCreateRectRgn(0, 0, 0, 0))) return FALSE;
    type = NtUserGetWindowRgnEx(hwnd, region, 0);
    if ((type == SIMPLEREGION || type == COMPLEXREGION) && (data = get_region_data(region)))
    {
        best = get_largest_region_rect((RECT *)data->Buffer, data->rdh.nCount, clip);
        free(data);
    }
    NtGdiDeleteObjectApp(region);
    if (!best) return FALSE;

    /* The region is in the window's DPI, the rectangles in raw pixels. */
    dpi = NtUserGetDpiForWindow(hwnd);
    if (dpi && raw_dpi && dpi != raw_dpi)
    {
        clip->left = (INT64)clip->left * raw_dpi / dpi;
        clip->top = (INT64)clip->top * raw_dpi / dpi;
        clip->right = (INT64)clip->right * raw_dpi / dpi;
        clip->bottom = (INT64)clip->bottom * raw_dpi / dpi;
    }
    /* A region covering the window needs no clipping. */
    return clip->left > 0 || clip->top > 0 || clip->right < window->right - window->left ||
           clip->bottom < window->bottom - window->top;
}

void WAYLAND_WindowPosChanged(HWND hwnd, HWND insert_after, HWND owner_hint, UINT swp_flags,
                              const struct window_rects *new_rects, struct window_surface *surface)
{
    HWND toplevel = NtUserGetAncestor(hwnd, GA_ROOT);
    HWND root = toplevel, parent;
    POINT root_client_offset = {0};
    struct wayland_surface *toplevel_surface;
    struct wayland_client_surface *client;
    struct wayland_win_data *data, *toplevel_data;
    HWND active = NULL, border_parent, owner;
    BOOL managed, orphan_border, moved_only;
    BOOL border_effect = is_mso_border_effect_window(hwnd);
    BOOL layered = !!(NtUserGetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED);
    DWORD foreign_pid;
    HWND foreign_root = get_foreign_popup_root(hwnd, &foreign_pid), notify_root = 0;
    HANDLE notify_section = 0;
    BOOL foreign_visible = foreign_root && NtUserIsWindowVisible(hwnd);
    BOOL fullscreen = swp_flags & WINE_SWP_FULLSCREEN;
    RECT region_clip = {0};
    BOOL region_clipped;
    struct wayland_surface *old_surface;
    HWND old_host;

    TRACE("hwnd %p new_rects %s after %p flags %08x\n", hwnd,
          debugstr_window_rects(new_rects), insert_after, swp_flags);
    region_clipped = toplevel == hwnd &&
                     get_region_clip(hwnd, &new_rects->window, NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI), &region_clip);
    if (region_clipped) TRACE("hwnd %p clips GPU children to %s\n", hwnd, wine_dbgstr_rect(&region_clip));

    /* Get the managed state with win_data unlocked, as is_window_managed
     * may need to query win_data information about other HWNDs and thus
     * acquire the lock itself internally. */
    managed = !border_effect && is_window_managed(hwnd, swp_flags, fullscreen);
    if (border_effect) active = NtUserGetAncestor(get_active_window(), GA_ROOT);
    if (root && root != hwnd && (parent = NtUserGetAncestor(hwnd, GA_PARENT)))
        NtUserMapWindowPoints(parent, root, &root_client_offset, 1,
                             NtUserGetWinMonitorDpi(root, MDT_WINE_RAW_DPI));
    if (!managed && surface) toplevel = owner_hint;
    owner = managed ? NtUserGetWindowRelative(hwnd, GW_OWNER) : NULL;

    if (!(data = wayland_win_data_get(hwnd))) return;
    if (border_effect && (border_parent = find_mso_border_parent(hwnd, active, &new_rects->window)))
        toplevel = border_parent;
    toplevel_data = toplevel && toplevel != hwnd ? wayland_win_data_get_nolock(toplevel) : NULL;
    toplevel_surface = toplevel_data ? toplevel_data->wayland_surface : NULL;
    TRACE_(uistack)("position hwnd %p root %p host %p flags %#x buffer %d client %d own_surface %d rect %s\n",
                   hwnd, root, toplevel, swp_flags, !!surface, !!data->client_surface,
                   !!data->wayland_surface, wine_dbgstr_rect(&new_rects->window));
    orphan_border = border_effect && !toplevel_surface;
    /* a moved child or popup may change the stacking of its toplevel */
    if (toplevel_data) toplevel_data->restack_pending = TRUE;
    moved_only = (data->rects.window.left != new_rects->window.left ||
                  data->rects.window.top != new_rects->window.top) &&
                 data->rects.window.right - data->rects.window.left ==
                     new_rects->window.right - new_rects->window.left &&
                 data->rects.window.bottom - data->rects.window.top ==
                     new_rects->window.bottom - new_rects->window.top;
    data->rects = *new_rects;
    data->root_hwnd = root;
    data->root_client_offset = root_client_offset;
    data->is_fullscreen = fullscreen;
    data->managed = managed;
    data->mso_border_effect = border_effect;
    data->region_clip = region_clip;
    data->region_clipped = region_clipped;

    /* A GPU child already belongs to the root's client-surface stack. Do
     * not create an extra SHM subsurface for it on a position change: that
     * reparents the GPU surface root -> child -> root on its next present,
     * exposing the GDI background between those commits. Foreign roots
     * still need the existing standalone/import fallback. */
    /* tell the owner's process where a shown popup moved, or that it is hidden */
    if (data->foreign_root && (data->foreign_root != foreign_root || !foreign_visible))
    {
        notify_root = data->foreign_root;
        foreign_popup_release(data);
    }
    else if (foreign_root && data->foreign_remote)
    {
        notify_root = foreign_root;
        notify_section = data->foreign_remote;
    }
    data->foreign_root = foreign_visible ? foreign_root : 0;
    data->foreign_pid = foreign_pid;

    old_surface = data->wayland_surface;
    old_host = old_surface && old_surface->role == WAYLAND_SURFACE_ROLE_SUBSURFACE ? old_surface->toplevel_hwnd : NULL;

    if (orphan_border || foreign_root || (!surface && (!NtUserIsWindowVisible(hwnd) ||
        (toplevel != hwnd && (!data->client_surface || (root != hwnd && toplevel_surface))))))
    {
        if ((client = data->client_surface))
        {
            if (!orphan_border && toplevel && NtUserIsWindowVisible(hwnd))
                wayland_client_surface_attach(client, toplevel);
            else
                wayland_client_surface_attach(client, NULL);
        }

        if (data->wayland_surface)
        {
            wayland_destroy_overlays(data);
            wayland_surface_destroy(data->wayland_surface);
            data->wayland_surface = NULL;
        }
    }
    else if (wayland_win_data_create_wayland_surface(data, toplevel_surface))
    {
        struct wayland_win_data *owner_data = owner ? wayland_win_data_get_nolock(owner) : NULL;

        wayland_surface_set_parent(data->wayland_surface, owner_data ? owner_data->wayland_surface : NULL);
        wayland_win_data_update_wayland_state(data);
        /* A subsurface's position is otherwise applied with its next buffer.
         * A window that only moves needs no repaint, so without this it stays
         * at its old place, e.g. Office's frame shadow strip on the edge that
         * does not change size during an interactive resize. Office draws its
         * dialog shadow strips once with UpdateLayeredWindow and then shows
         * them; making the surface a subsurface detached those pixels, so
         * attach them again. A layered window keeps its pixels until the
         * next update; other windows repaint when shown. */
        if (data->window_contents && data->wayland_surface->role == WAYLAND_SURFACE_ROLE_SUBSURFACE)
        {
            BOOL new_host = layered && (data->wayland_surface != old_surface ||
                                        data->wayland_surface->toplevel_hwnd != old_host);

            if ((moved_only || new_host) && wayland_surface_reconfigure(data->wayland_surface) && new_host)
            {
                wayland_surface_attach_shm(data->wayland_surface, data->window_contents, NULL);
                wl_surface_damage_buffer(data->wayland_surface->wl_surface, 0, 0, INT32_MAX, INT32_MAX);
                wl_surface_commit(data->wayland_surface->wl_surface);
            }
        }
    }

    wayland_win_data_release(data);

    if (notify_root) NtUserPostMessage(notify_root, WM_WAYLAND_FOREIGN_POPUP, (WPARAM)hwnd, (LPARAM)notify_section);
    if (toplevel) wayland_restack_client_surfaces(toplevel);
}

static void wayland_notify_dpi_change(HWND hwnd, UINT old_dpi)
{
    HWND buffer[32], *children = buffer;
    UINT dpi = NtUserGetDpiForWindow(hwnd), context = NtUserGetWindowDpiAwarenessContext(hwnd);
    ULONG count = 0, i;
    NTSTATUS status;
    RECT rect;

    if (!dpi || dpi == old_dpi || !NTUSER_DPI_CONTEXT_IS_MONITOR_AWARE(context) ||
        !NtUserGetWindowRect(hwnd, &rect, 0)) return;

    if (NTUSER_DPI_CONTEXT_GET_VERSION(context) == 2)
    {
        status = NtUserBuildHwndList(0, hwnd, TRUE, TRUE, 0, ARRAY_SIZE(buffer), buffer, &count);
        if (status == STATUS_BUFFER_TOO_SMALL && (children = malloc(count * sizeof(*children))))
            status = NtUserBuildHwndList(0, hwnd, TRUE, TRUE, 0, count, children, &count);
        count = status ? 0 : count - 1; /* Exclude the HWND_BOTTOM sentinel. */
    }

    /* The list is in parent-first order, so send the before messages in reverse. */
    for (i = count; i; --i) send_message(children[i - 1], WM_DPICHANGED_BEFOREPARENT, 0, 0);
    send_message(hwnd, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), (LPARAM)&rect);
    for (i = 0; i < count; ++i) send_message(children[i], WM_DPICHANGED_AFTERPARENT, 0, 0);
    if (children != buffer) free(children);
}

static void wayland_move_to_output(HWND hwnd)
{
    struct wayland_win_data *data;
    struct wayland_surface *surface;
    RECT rect, output_rect;
    MONITORINFO old = {sizeof(old)};
    HMONITOR monitor;
    DWORD style;
    UINT context, dpi, old_dpi, raw_old_dpi, flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER;
    int x, y, width, height;
    BOOL found;

    if (!(data = wayland_win_data_get(hwnd))) return;
    surface = data->wayland_surface;
    found = surface && wayland_surface_is_toplevel(surface) &&
            wayland_output_get_rect(&surface->output_ids, (SIZE){0}, &output_rect, &dpi);
    rect = data->rects.window;
    raw_old_dpi = surface ? lround(surface->window.scale * 96.0) : 0;
    wayland_win_data_release(data);
    if (!found || IsRectEmpty(&rect)) return;

    style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
    if (!(style & WS_VISIBLE) || (style & WS_MINIMIZE)) return;
    context = NtUserSetThreadDpiAwarenessContext(NTUSER_DPI_PER_MONITOR_AWARE);
    monitor = NtUserMonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST);
    found = monitor && NtUserGetMonitorInfo(monitor, &old);
    NtUserSetThreadDpiAwarenessContext(context);
    if (!found || (EqualRect(&old.rcMonitor, &output_rect) && dpi == raw_old_dpi)) return;

    /* A Wayland toplevel has no desktop position. Preserve its last known
     * offset within the output and keep its center on the new output. */
    x = rect.left - old.rcMonitor.left;
    y = rect.top - old.rcMonitor.top;
    width = rect.right - rect.left;
    height = rect.bottom - rect.top;
    old_dpi = NtUserGetDpiForWindow(hwnd);
    if (!raw_old_dpi || dpi == raw_old_dpi) flags |= SWP_NOSIZE;
    else if (style & WS_MAXIMIZE)
    {
        SIZE frame = wayland_maximized_frame(hwnd, style, dpi);
        x = -frame.cx;
        y = -frame.cy;
        width = output_rect.right - output_rect.left + frame.cx * 2;
        height = output_rect.bottom - output_rect.top + frame.cy * 2;
    }
    else
    {
        UINT awareness = NtUserGetWindowDpiAwarenessContext(hwnd);
        SIZE size;

        width = lround((double)width * dpi / raw_old_dpi);
        height = lround((double)height * dpi / raw_old_dpi);
        size = (SIZE){width, height};
        if (NTUSER_DPI_CONTEXT_IS_MONITOR_AWARE(awareness) && NTUSER_DPI_CONTEXT_GET_VERSION(awareness) == 2 &&
            send_message(hwnd, WM_GETDPISCALEDSIZE, dpi, (LPARAM)&size) && size.cx > 0 && size.cy > 0)
        {
            width = size.cx;
            height = size.cy;
        }
    }
    if (!(style & WS_MAXIMIZE))
    {
        x = min(max(x, 0), max(0, output_rect.right - output_rect.left - width));
        y = min(max(y, 0), max(0, output_rect.bottom - output_rect.top - height));
    }
    SetRect(&rect, output_rect.left + x, output_rect.top + y,
            output_rect.left + x + width, output_rect.top + y + height);
    TRACE("hwnd %p moved to output %s\n", hwnd, wine_dbgstr_rect(&output_rect));
    if (NtUserSetRawWindowPos(hwnd, rect, flags, FALSE)) wayland_notify_dpi_change(hwnd, old_dpi);
}

static void wayland_configure_window(HWND hwnd)
{
    struct wayland_surface *surface;
    INT width, height, window_width, window_height;
    INT window_surf_width, window_surf_height;
    UINT flags = 0, dpi, old_dpi;
    uint32_t state;
    DWORD style;
    BOOL needs_enter_size_move = FALSE;
    BOOL needs_exit_size_move = FALSE, have_output = FALSE;
    struct wayland_win_data *data;
    RECT rect, output_rect;

    if (!(data = wayland_win_data_get(hwnd))) return;
    if (!(surface = data->wayland_surface))
    {
        wayland_win_data_release(data);
        return;
    }

    if (!wayland_surface_is_toplevel(surface))
    {
        TRACE("missing xdg_toplevel, returning\n");
        wayland_win_data_release(data);
        return;
    }

    if (!surface->requested.serial)
    {
        TRACE("requested configure event already handled, returning\n");
        wayland_win_data_release(data);
        return;
    }

    surface->processing = surface->requested;
    memset(&surface->requested, 0, sizeof(surface->requested));

    state = surface->processing.state;
    /* Ignore size hints if we don't have a state that requires strict
     * size adherence, in order to avoid spurious resizes. When the
     * compositor takes a window out of the maximized or fullscreen state,
     * its size is the one to restore to; keeping the old size would leave a
     * restored window covering the screen, which Office then treats as
     * neither maximized nor restored. A restore the application made
     * itself already has its size. */
    if (state || (surface->window.state & (WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED |
                                           WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN)))
    {
        width = surface->processing.width;
        height = surface->processing.height;
    }
    else
    {
        width = height = 0;
    }

    if ((state & WAYLAND_SURFACE_CONFIG_STATE_RESIZING) && !surface->resizing)
    {
        surface->resizing = TRUE;
        needs_enter_size_move = TRUE;
    }

    if (!(state & WAYLAND_SURFACE_CONFIG_STATE_RESIZING) && surface->resizing)
    {
        surface->resizing = FALSE;
        needs_exit_size_move = TRUE;
    }

    /* Transitions between normal/max/fullscreen may entail a frame change. */
    if ((state ^ surface->current.state) &
        (WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED |
         WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN))
    {
        flags |= SWP_FRAMECHANGED;
    }

    wayland_surface_coords_from_window(surface,
                                       surface->window.rect.right -
                                           surface->window.rect.left,
                                       surface->window.rect.bottom -
                                           surface->window.rect.top,
                                       &window_surf_width, &window_surf_height);

    /* If the window is already fullscreen and its size is compatible with what
     * the compositor is requesting, don't force a resize, since some applications
     * are very insistent on a particular fullscreen size (which may not match
     * the monitor size). */
    if ((surface->window.state & WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN) &&
        wayland_surface_config_is_compatible(&surface->processing,
                                             window_surf_width, window_surf_height,
                                             surface->window.state))
    {
        flags |= SWP_NOSIZE;
    }

    /* A window Win32 maximized reaches past the monitor by its frame, as on
     * Windows, and the surface does not show that frame: keep the window
     * when the rest has the configured size. */
    if ((state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED) &&
        !(state & WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN) &&
        (surface->window.state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED))
    {
        RECT shown;

        wayland_surface_get_shown(surface, &shown);
        if (wayland_surface_size_from_window(surface, shown.right - shown.left) == width &&
            wayland_surface_size_from_window(surface, shown.bottom - shown.top) == height)
            flags |= SWP_NOSIZE;
    }

    dpi = lround(surface->window.scale * 96.0);
    if (state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED)
        have_output = wayland_output_get_rect(&surface->output_ids, (SIZE){width, height}, &output_rect, &dpi);
    window_width = lround(width * (dpi / 96.0));
    window_height = lround(height * (dpi / 96.0));

    rect = data->rects.window;

    wayland_win_data_release(data);

    TRACE("processing=%dx%d,%#x\n", width, height, state);

    if (needs_enter_size_move) send_message(hwnd, WM_ENTERSIZEMOVE, 0, 0);
    if (needs_exit_size_move) send_message(hwnd, WM_EXITSIZEMOVE, 0, 0);

    flags |= SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOMOVE;
    if (window_width == 0 || window_height == 0) flags |= SWP_NOSIZE;

    style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
    /* A minimized window keeps its iconic place; it is restored through
     * Win32, which sets its size and maximized state again. */
    if (style & WS_MINIMIZE) flags |= SWP_NOSIZE;
    else if (!(state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED) != !(style & WS_MAXIMIZE))
        NtUserSetWindowLong(hwnd, GWL_STYLE, style ^ WS_MAXIMIZE, FALSE);

    /* The Wayland maximized and fullscreen states are very strict about
     * surface size, so don't let the application override it. The tiled state
     * is not as strict, but it indicates a strong size preference, so try to
     * respect it. */
    if (state & (WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED |
                 WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN |
                 WAYLAND_SURFACE_CONFIG_STATE_TILED))
    {
        flags |= SWP_NOSENDCHANGING;
    }

    rect.right = rect.left + window_width;
    rect.bottom = rect.top + window_height;

    /* Center a maximized window on the output that the compositor chose. */
    if ((state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED) && !(flags & SWP_NOSIZE))
    {
        HMONITOR hmonitor;
        MONITORINFO mi;

        mi.cbSize = sizeof(mi);
        if (!have_output && (hmonitor = NtUserMonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST)) &&
            NtUserGetMonitorInfo(hmonitor, &mi))
        {
            output_rect = mi.rcWork;
            have_output = TRUE;
        }
        if (have_output)
        {
            OffsetRect(&rect,
                       output_rect.left + (output_rect.right - output_rect.left - window_width) / 2 - rect.left,
                       output_rect.top + (output_rect.bottom - output_rect.top - window_height) / 2 - rect.top);
            flags &= ~SWP_NOMOVE;
        }
        /* and, as Windows maximizes, with its frame outside the monitor */
        if (!(style & WS_MINIMIZE) && !(state & WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN))
        {
            SIZE frame = wayland_maximized_frame(hwnd, style, dpi);
            InflateRect(&rect, frame.cx, frame.cy);
        }
    }

    old_dpi = NtUserGetDpiForWindow(hwnd);
    if (NtUserSetRawWindowPos(hwnd, rect, flags, FALSE)) wayland_notify_dpi_change(hwnd, old_dpi);
}

/**********************************************************************
 *           WAYLAND_WindowMessage
 */
/* The parent of a child of another process has been hidden, destroyed or shown
 * again, which the process of the child only sees through a new window
 * position; a shown parent is then imported again. Called in the process of
 * the child with no other window, or in the process of the parent with the
 * child, whose own thread then gets the new position. */
static void wayland_refresh_foreign_child(HWND hwnd, HWND child)
{
    struct wayland_win_data *data;
    UINT flags = SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE |
                 SWP_NOOWNERZORDER | SWP_FRAMECHANGED;

    TRACE("hwnd %p child %p\n", hwnd, child);
    if (child)
    {
        NtUserSetWindowPos(child, 0, 0, 0, 0, 0, flags | SWP_ASYNCWINDOWPOS);
        return;
    }
    NtUserSetWindowPos(hwnd, 0, 0, 0, 0, 0, flags);
    if (!(data = wayland_win_data_get(hwnd))) return;
    if (data->wayland_surface) wayland_surface_update_foreign_parent(data->wayland_surface);
    wayland_win_data_release(data);
}

/***********************************************************************
 *          wayland_raise
 *
 * Wayland does not tell a client where its windows are, so the top-level
 * windows of different programs overlap in Win32 coordinates: Word and Excel
 * side by side were both near 0,0, and two maximized Word windows have the
 * same rectangle. WindowFromPoint then answers from the Win32 stacking order,
 * not from what is on screen. OLE drag and drop picks its target with it, and
 * Word sends the wheel to the window it finds there: cells dragged in Excel
 * were dropped into Word, and scrolling the Word window on top scrolled the
 * one beneath it. Raise hwnd's top-level window, with its owner and owned
 * windows, above the windows of other owners.
 */
static void wayland_raise(HWND hwnd, const char *why)
{
    HWND root = NtUserGetAncestor(hwnd, GA_ROOTOWNER), prev;
    BOOL topmost;

    if (!root) return;
    topmost = !!(NtUserGetWindowLongW(root, GWL_EXSTYLE) & WS_EX_TOPMOST);

    /* skip windows only the root's own popups or topmost windows are above */
    for (prev = root; (prev = NtUserGetWindowRelative(prev, GW_HWNDPREV));)
    {
        if (!NtUserIsWindowVisible(prev) || NtUserGetAncestor(prev, GA_ROOTOWNER) == root) continue;
        if (!topmost && (NtUserGetWindowLongW(prev, GWL_EXSTYLE) & WS_EX_TOPMOST)) continue;
        break;
    }
    if (!prev) return;

    TRACE("raising %p for %p above %p: %s\n", root, hwnd, prev, why);
    NtUserSetWindowPos(root, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

/* Windows raises the window the user activates. */
static void wayland_raise_activated(HWND hwnd)
{
    if (NtUserGetForegroundWindow() == hwnd) wayland_raise(hwnd, "activated");
}

/* The pointer entered hwnd, so the compositor shows it there: make Win32 find
 * it there too, as Windows does for the window under the pointer whether or
 * not it is active. Windows scrolls the window under the pointer, active or
 * not, and Word picks that window with WindowFromPoint. */
static void wayland_raise_under_pointer(HWND hwnd)
{
    HWND top = NtUserGetAncestor(hwnd, GA_ROOT), hit;
    POINT pt;

    if (!top || wayland_pointer_get_focused_hwnd() != hwnd || !NtUserGetCursorPos(&pt)) return;
    if (NtUserGetWindowLongW(top, GWL_STYLE) & WS_MINIMIZE) return;
    if (!(hit = NtUserWindowFromPoint(pt.x, pt.y))) return;
    hit = NtUserGetAncestor(hit, GA_ROOT);
    /* an owned window over its owner is not another program's: leave it */
    if (NtUserGetAncestor(hit, GA_ROOTOWNER) == NtUserGetAncestor(top, GA_ROOTOWNER)) return;
    wayland_raise(top, "under the pointer");
}

LRESULT WAYLAND_WindowMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_WAYLAND_FOREIGN_PARENT_CHANGED:
        wayland_refresh_foreign_child(hwnd, (HWND)wp);
        return 0;
    case WM_WAYLAND_FOREIGN_POPUP:
        wayland_foreign_popup_update(hwnd, (HWND)wp, (HANDLE)lp);
        return 0;
    case WM_WAYLAND_FOREIGN_CURSOR:
        wayland_set_foreign_cursor(lp);
        return 0;
    case WM_WAYLAND_INIT_DISPLAY_DEVICES:
        NtUserCallNoParam(NtUserCallNoParam_DisplayModeChanged);
        return 0;
    case WM_WAYLAND_CONFIGURE:
        wayland_configure_window(hwnd);
        return 0;
    case WM_WAYLAND_OUTPUT_CHANGED:
        wayland_move_to_output(hwnd);
        return 0;
    case WM_WAYLAND_SET_FOREGROUND:
        /* The compositor restored a minimized window, from the taskbar for
         * example: restore it as Windows does when its button is clicked. */
        if (NtUserGetWindowLongW(hwnd, GWL_STYLE) & WS_MINIMIZE)
        {
            struct wayland_win_data *data;

            if ((data = wayland_win_data_get(hwnd)))
            {
                if (data->wayland_surface)
                    data->wayland_surface->minimized = data->wayland_surface->restore_requested = FALSE;
                wayland_win_data_release(data);
            }
            send_message(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
        }
        NtUserSetForegroundWindowInternal(hwnd);
        wayland_raise_activated(hwnd);
        return 0;
    case WM_WAYLAND_POINTER_ENTER:
        wayland_raise_under_pointer(hwnd);
        return 0;
    case WM_WAYLAND_KEYBOARD_LEAVE:
        wayland_keyboard_leave_window(hwnd);
        return 0;
    case WM_WAYLAND_ACTIVATE_FOREIGN:
        wayland_surface_activate_from_token(hwnd);
        return 0;
    case WM_WAYLAND_RESTORE_REFUSED:
    {
        struct wayland_win_data *data;
        BOOL remap = FALSE;

        if ((data = wayland_win_data_get(hwnd)))
        {
            struct wayland_surface *surface = data->wayland_surface;

            if (surface && surface->minimized && !(NtUserGetWindowLongW(hwnd, GWL_STYLE) & WS_MINIMIZE))
                remap = surface->restore_refused = TRUE;
            wayland_win_data_release(data);
        }
        if (remap)
            NtUserSetWindowPos(hwnd, 0, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE |
                               SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        return 0;
    }
    default:
        FIXME("got window msg %x hwnd %p wp %lx lp %lx\n", msg, hwnd, (long)wp, lp);
        return 0;
    }
}

/**********************************************************************
 *           WAYLAND_DesktopWindowProc
 */
LRESULT WAYLAND_DesktopWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return NtUserMessageCall(hwnd, msg, wp, lp, 0, NtUserDefWindowProc, FALSE);
}

/*****************************************************************
 *		WAYLAND_SetLayeredWindowAttributes
 */
void WAYLAND_SetLayeredWindowAttributes(HWND hwnd, COLORREF key, BYTE alpha, DWORD flags)
{
    struct wayland_win_data *data;

    if (!(data = wayland_win_data_get(hwnd))) return;
    data->layered_attribs_set = TRUE;
    wayland_win_data_release(data);
}

static enum xdg_toplevel_resize_edge hittest_to_resize_edge(WPARAM hittest)
{
    switch (hittest)
    {
    case WMSZ_LEFT:        return XDG_TOPLEVEL_RESIZE_EDGE_LEFT;
    case WMSZ_RIGHT:       return XDG_TOPLEVEL_RESIZE_EDGE_RIGHT;
    case WMSZ_TOP:         return XDG_TOPLEVEL_RESIZE_EDGE_TOP;
    case WMSZ_TOPLEFT:     return XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT;
    case WMSZ_TOPRIGHT:    return XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT;
    case WMSZ_BOTTOM:      return XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM;
    case WMSZ_BOTTOMLEFT:  return XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT;
    case WMSZ_BOTTOMRIGHT: return XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT;
    default:               return XDG_TOPLEVEL_RESIZE_EDGE_NONE;
    }
}

/*****************************************************************
 *		WAYLAND_SetWindowIcons
 */
void WAYLAND_SetWindowIcons(HWND hwnd, HICON icon, const ICONINFO *ii, HICON icon_small, const ICONINFO *ii_small)
{
    struct wayland_surface *surface;
    struct wayland_win_data *data;

    TRACE("hwnd=%p icon=%p ii=%p icon_small=%p ii_small=%p\n", hwnd, icon, ii, icon_small, ii_small);

    if (process_wayland.xdg_toplevel_icon_manager_v1)
    {
        if ((data = wayland_win_data_get(hwnd)))
        {
            if ((surface = data->wayland_surface))
            {
                wayland_surface_set_icon_buffer(surface, ICON_BIG, ii);
                if (icon_small) wayland_surface_set_icon_buffer(surface, ICON_SMALL, ii_small);
                if (wayland_surface_is_toplevel(surface))
                    wayland_surface_assign_icon(surface);
            }
            wayland_win_data_release(data);
        }
    }
}

/***********************************************************************
 *		WAYLAND_SetWindowStyle
 */
void WAYLAND_SetWindowStyle(HWND hwnd, INT offset, STYLESTRUCT *style)
{
    struct wayland_win_data *data;
    DWORD changed = style->styleNew ^ style->styleOld;

    if (hwnd == NtUserGetDesktopWindow()) return;
    if (!(data = wayland_win_data_get(hwnd))) return;

    /* Changing WS_EX_LAYERED resets attributes */
    if (offset == GWL_EXSTYLE && (changed & WS_EX_LAYERED))
        data->layered_attribs_set = FALSE;

    /* A window that becomes click-through, as the outline PowerPoint's
     * screen recorder lays over its area chooser, lets the pointer go
     * through it from now on. */
    if (offset == GWL_EXSTYLE && (changed & (WS_EX_LAYERED | WS_EX_TRANSPARENT)) &&
        data->wayland_surface && data->wayland_surface->wl_surface)
    {
        update_input_region(data->wayland_surface, data->wayland_surface->role,
                            NtUserGetWindowLongW(hwnd, GWL_STYLE), style->styleNew);
        wl_surface_commit(data->wayland_surface->wl_surface);
        wl_display_flush(process_wayland.wl_display);
    }

    wayland_win_data_release(data);
}

/*****************************************************************
 *		WAYLAND_SetWindowText
 */
void WAYLAND_SetWindowText(HWND hwnd, LPCWSTR text)
{
    struct wayland_surface *surface;
    struct wayland_win_data *data;

    TRACE("hwnd=%p text=%s\n", hwnd, wine_dbgstr_w(text));

    if ((data = wayland_win_data_get(hwnd)))
    {
        if ((surface = data->wayland_surface) && wayland_surface_is_toplevel(surface))
            wayland_surface_set_title(surface, text);
        wayland_win_data_release(data);
    }
}

/***********************************************************************
 *          WAYLAND_SysCommand
 */
LRESULT WAYLAND_SysCommand(HWND hwnd, WPARAM wparam, LPARAM lparam, const POINT *pos)
{
    LRESULT ret = -1;
    WPARAM command = wparam & 0xfff0;
    uint32_t button_serial;
    HWND focused;
    struct wl_seat *wl_seat;
    struct wayland_surface *surface;
    struct wayland_win_data *data;

    TRACE("cmd=%lx hwnd=%p, %lx, %lx\n",
          (long)command, hwnd, (long)wparam, lparam);

    pthread_mutex_lock(&process_wayland.pointer.mutex);
    focused = process_wayland.pointer.focused_hwnd;
    button_serial = process_wayland.pointer.button_serial;
    pthread_mutex_unlock(&process_wayland.pointer.mutex);

    /* Office resizes its frame from the shadow strips around it, which are
     * subsurfaces of the frame: the press on them starts the resize too. */
    if (focused != hwnd)
    {
        HWND host = 0;

        if ((data = wayland_win_data_get(focused)))
        {
            if (data->wayland_surface && data->wayland_surface->role == WAYLAND_SURFACE_ROLE_SUBSURFACE)
                host = data->wayland_surface->toplevel_hwnd;
            wayland_win_data_release(data);
        }
        if (host != hwnd) button_serial = 0;
    }

    if (command == SC_MOVE || command == SC_SIZE)
    {
        if ((data = wayland_win_data_get(hwnd)))
        {
            pthread_mutex_lock(&process_wayland.seat.mutex);
            wl_seat = process_wayland.seat.wl_seat;
            if (wl_seat && (surface = data->wayland_surface) &&
                wayland_surface_is_toplevel(surface) && button_serial)
            {
                if (command == SC_MOVE)
                {
                    xdg_toplevel_move(surface->xdg_toplevel, wl_seat, button_serial);
                }
                else if (command == SC_SIZE)
                {
                    xdg_toplevel_resize(surface->xdg_toplevel, wl_seat, button_serial,
                                        hittest_to_resize_edge(wparam & 0x0f));
                }
            }
            pthread_mutex_unlock(&process_wayland.seat.mutex);
            wayland_win_data_release(data);
            ret = 0;
        }
    }

    wl_display_flush(process_wayland.wl_display);
    return ret;
}

void set_client_surface(HWND hwnd, struct wayland_client_surface *new_client)
{
    HWND toplevel = NtUserGetAncestor(hwnd, GA_ROOT);
    /* called on every present, query this before taking the win_data lock */
    BOOL visible = toplevel && NtUserIsWindowVisible(hwnd);
    struct wayland_client_surface *old_client;
    struct wayland_win_data *data;

    /* ownership is shared with the callers, the last caller to release
     * its reference will also destroy it and clear our pointer. */

    if (!(data = wayland_win_data_get(hwnd))) return;

    if (new_client != data->client_surface)
    {
        if ((old_client = data->client_surface))
            wayland_client_surface_attach(old_client, NULL);

        if ((data->client_surface = new_client))
        {
            if (visible)
                wayland_client_surface_attach(new_client, toplevel);
            else
                wayland_client_surface_attach(new_client, NULL);
        }
    }

    if (new_client && visible && !new_client->toplevel)
    {
        wayland_client_surface_attach(new_client, toplevel);
        if (!new_client->toplevel && toplevel != hwnd &&
            wayland_win_data_create_wayland_surface(data, NULL))
            wayland_win_data_update_wayland_state(data);
    }

    wayland_win_data_release(data);

    if (toplevel) wayland_restack_client_surfaces(toplevel);
}

BOOL set_window_surface_contents(HWND hwnd, struct wayland_shm_buffer *shm_buffer, HRGN damage_region)
{
    struct wayland_surface *wayland_surface;
    struct wayland_win_data *data;
    BOOL committed = FALSE;
    HANDLE notify_section = 0;
    HWND notify_root = 0;

    if (!(data = wayland_win_data_get(hwnd))) return FALSE;

    if ((wayland_surface = data->wayland_surface) && wayland_surface->window.minimized)
    {
        /* The iconic window's pixels are not shown; the restored window
         * paints again. */
        committed = TRUE;
    }
    else if (wayland_surface)
    {
        /* Check before reconfiguring: the new size would be pending state
         * that any other commit of the surface, as a restack, applies to the
         * buffer it shows. */
        if (wayland_surface_buffer_fits(wayland_surface, shm_buffer) &&
            wayland_surface_reconfigure(wayland_surface))
        {
            wayland_update_overlays(data, shm_buffer, damage_region);
            wayland_surface_attach_shm(wayland_surface, shm_buffer, damage_region);
            wl_surface_commit(wayland_surface->wl_surface);
            committed = TRUE;
        }
        else
        {
            TRACE("Wayland surface not configured yet, not flushing\n");
        }
    }
    else if (data->mso_border_effect)
    {
        /* Keep the most recent pixels until a frame is available, without
         * retrying a flush that cannot yet be presented. */
        committed = TRUE;
    }
    else if ((notify_root = data->foreign_root))
    {
        notify_section = foreign_popup_export(data, shm_buffer);
        committed = TRUE;
    }
    /* Update the latest window buffer for the wayland surface. Note that we
     * only care whether the buffer contains the latest window contents,
     * it's irrelevant if it was actually committed or not. */
    if (data->window_contents)
        wayland_shm_buffer_unref(data->window_contents);
    wayland_shm_buffer_ref((data->window_contents = shm_buffer));

    wayland_win_data_release(data);

    if (notify_section)
        NtUserPostMessage(notify_root, WM_WAYLAND_FOREIGN_POPUP, (WPARAM)hwnd, (LPARAM)notify_section);
    return committed;
}

struct wayland_shm_buffer *get_window_surface_contents(HWND hwnd)
{
    struct wayland_shm_buffer *shm_buffer;
    struct wayland_win_data *data;

    if (!(data = wayland_win_data_get(hwnd))) return NULL;
    if ((shm_buffer = data->window_contents)) wayland_shm_buffer_ref(shm_buffer);
    wayland_win_data_release(data);

    return shm_buffer;
}

void ensure_window_surface_contents(HWND hwnd)
{
    struct wayland_surface *wayland_surface;
    struct wayland_win_data *data;

    if (!(data = wayland_win_data_get(hwnd))) return;

    if ((wayland_surface = data->wayland_surface))
    {
        wayland_surface_ensure_contents(wayland_surface);

        /* Handle any processed configure request, to ensure the related
         * surface state is applied by the compositor. */
        if (wayland_surface->processing.serial &&
            wayland_surface->processing.processed &&
            wayland_surface_reconfigure(wayland_surface))
        {
            wl_surface_commit(wayland_surface->wl_surface);
        }
    }

    wayland_win_data_release(data);
}
