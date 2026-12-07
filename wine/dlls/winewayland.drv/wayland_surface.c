/*
 * Wayland surfaces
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
#include <stdlib.h>
#include <unistd.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS

#include "waylanddrv.h"
#include "wine/debug.h"
#include "wine/server.h"

WINE_DEFAULT_DEBUG_CHANNEL(waylanddrv);
WINE_DECLARE_DEBUG_CHANNEL(uistack);

static const WCHAR xdg_foreign_handle_prop[] =
    {'_','_','w','i','n','e','_','w','a','y','l','a','n','d','_','x','d','g','_',
     'f','o','r','e','i','g','n','_','h','a','n','d','l','e',0};
static const WCHAR xdg_foreign_child_prop[] =
    {'_','_','w','i','n','e','_','w','a','y','l','a','n','d','_','x','d','g','_',
     'f','o','r','e','i','g','n','_','c','h','i','l','d',0};
static const WCHAR xdg_activation_token_prop[] =
    {'_','_','w','i','n','e','_','w','a','y','l','a','n','d','_','x','d','g','_',
     'a','c','t','i','v','a','t','i','o','n','_','t','o','k','e','n',0};

struct foreign_activation_request
{
    struct xdg_activation_token_v1 *token;
    HWND child;
};

static BOOL atom_get_ascii(RTL_ATOM atom, char *string, size_t size)
{
    char buffer[sizeof(ATOM_BASIC_INFORMATION) + MAX_ATOM_LEN * sizeof(WCHAR)];
    ATOM_BASIC_INFORMATION *info = (ATOM_BASIC_INFORMATION *)buffer;
    unsigned int i, len;

    if (!atom || NtQueryInformationAtom(atom, AtomBasicInformation,
                                        info, sizeof(buffer), NULL))
        return FALSE;

    len = info->NameLength / sizeof(WCHAR);
    if (!len || len >= size) return FALSE;

    for (i = 0; i < len; i++)
    {
        if (info->Name[i] > 0x7f) return FALSE;
        string[i] = info->Name[i];
    }
    string[len] = 0;
    return TRUE;
}

static void foreign_activation_token_handle_done(void *private,
                                                 struct xdg_activation_token_v1 *token,
                                                 const char *token_string)
{
    struct foreign_activation_request *request = private;
    WCHAR tokenW[MAX_ATOM_LEN + 1];
    RTL_ATOM atom, old_atom;
    size_t i, len = strlen(token_string);

    TRACE("done child=%p token=%s\n", request->child, token_string);

    if (request->token != token || len > MAX_ATOM_LEN || !NtUserIsWindow(request->child))
        goto done;

    for (i = 0; i < len; i++) tokenW[i] = (unsigned char)token_string[i];
    tokenW[len] = 0;
    if (NtAddAtom(tokenW, len * sizeof(WCHAR), &atom)) goto done;

    old_atom = HandleToULong(NtUserRemoveProp(request->child, xdg_activation_token_prop));
    if (old_atom) NtDeleteAtom(old_atom);
    if (!NtUserSetProp(request->child, xdg_activation_token_prop, ULongToHandle(atom)) ||
        !NtUserPostMessage(request->child, WM_WAYLAND_ACTIVATE_FOREIGN, 0, 0))
    {
        NtUserRemoveProp(request->child, xdg_activation_token_prop);
        NtDeleteAtom(atom);
    }

done:
    xdg_activation_token_v1_destroy(token);
    free(request);
}

static const struct xdg_activation_token_v1_listener foreign_activation_token_listener =
{
    foreign_activation_token_handle_done,
};

/* KWin answers a client that does not have the focus with a token it will
 * not honour, so the window would stay minimized: show it again instead. */
static void restore_token_handle_done(void *private, struct xdg_activation_token_v1 *token,
                                      const char *token_string)
{
    struct foreign_activation_request *request = private;

    TRACE("restore hwnd=%p token=%s\n", request->child, token_string);
    if (request->token == token && !strncmp(token_string, "not-granted", 11))
    {
        NtUserPostMessage(request->child, WM_WAYLAND_RESTORE_REFUSED, 0, 0);
        xdg_activation_token_v1_destroy(token);
        free(request);
        return;
    }
    foreign_activation_token_handle_done(private, token, token_string);
}

static const struct xdg_activation_token_v1_listener restore_token_listener =
{
    restore_token_handle_done,
};

/* Wayland has no request to unminimize a toplevel; activating it does. */
void wayland_surface_request_restore(struct wayland_surface *surface)
{
    struct foreign_activation_request *request;
    struct wl_seat *seat;
    uint32_t serial = InterlockedCompareExchange(&process_wayland.input_serial, 0, 0);

    if (!process_wayland.xdg_activation_v1 || !surface->wl_surface ||
        !(request = calloc(1, sizeof(*request))))
    {
        NtUserPostMessage(surface->hwnd, WM_WAYLAND_RESTORE_REFUSED, 0, 0);
        return;
    }
    request->child = surface->hwnd;
    if (!(request->token = xdg_activation_v1_get_activation_token(process_wayland.xdg_activation_v1)))
    {
        free(request);
        NtUserPostMessage(surface->hwnd, WM_WAYLAND_RESTORE_REFUSED, 0, 0);
        return;
    }
    xdg_activation_token_v1_add_listener(request->token, &restore_token_listener, request);
    pthread_mutex_lock(&process_wayland.seat.mutex);
    if ((seat = process_wayland.seat.wl_seat) && serial)
        xdg_activation_token_v1_set_serial(request->token, serial, seat);
    pthread_mutex_unlock(&process_wayland.seat.mutex);
    xdg_activation_token_v1_set_surface(request->token, surface->wl_surface);
    xdg_activation_token_v1_commit(request->token);
    wl_display_flush(process_wayland.wl_display);
}

static void wayland_request_surface_activation(struct wayland_surface *surface)
{
    struct foreign_activation_request *request;

    if (!process_wayland.xdg_activation_v1 || !surface->wl_surface) return;
    if (!(request = calloc(1, sizeof(*request)))) return;

    request->child = surface->hwnd;
    request->token = xdg_activation_v1_get_activation_token(process_wayland.xdg_activation_v1);
    if (!request->token)
    {
        free(request);
        return;
    }

    xdg_activation_token_v1_add_listener(request->token,
                                         &foreign_activation_token_listener, request);
    xdg_activation_token_v1_set_surface(request->token, surface->wl_surface);
    xdg_activation_token_v1_commit(request->token);
    wl_display_flush(process_wayland.wl_display);
}

void wayland_activate_foreign_child(HWND hwnd, uint32_t serial)
{
    struct foreign_activation_request *request;
    struct wayland_win_data *data;
    struct wl_seat *seat;
    HWND child, root = NtUserGetAncestor(hwnd, GA_ROOT);

    child = root ? NtUserGetProp(root, xdg_foreign_child_prop) : 0;
    TRACE("request hwnd=%p root=%p child=%p serial=%u\n", hwnd, root, child, serial);
    if (!process_wayland.xdg_activation_v1 || !root || !child || child == hwnd ||
        !NtUserIsWindow(child))
        return;

    if (!(data = wayland_win_data_get(hwnd))) return;
    if (!data->wayland_surface || !wayland_surface_is_toplevel(data->wayland_surface))
    {
        wayland_win_data_release(data);
        return;
    }

    if (!(request = calloc(1, sizeof(*request))))
    {
        wayland_win_data_release(data);
        return;
    }

    request->child = child;
    request->token = xdg_activation_v1_get_activation_token(process_wayland.xdg_activation_v1);
    if (!request->token)
    {
        free(request);
        wayland_win_data_release(data);
        return;
    }

    xdg_activation_token_v1_add_listener(request->token,
                                         &foreign_activation_token_listener, request);
    pthread_mutex_lock(&process_wayland.seat.mutex);
    if ((seat = process_wayland.seat.wl_seat) && serial)
        xdg_activation_token_v1_set_serial(request->token, serial, seat);
    pthread_mutex_unlock(&process_wayland.seat.mutex);
    xdg_activation_token_v1_set_surface(request->token,
                                        data->wayland_surface->wl_surface);
    xdg_activation_token_v1_commit(request->token);
    TRACE("committed request for child=%p\n", child);
    wayland_win_data_release(data);
    wl_display_flush(process_wayland.wl_display);
}

void wayland_surface_activate_from_token(HWND hwnd)
{
    struct wayland_win_data *data;
    char token[MAX_ATOM_LEN + 1];
    RTL_ATOM atom;

    atom = HandleToULong(NtUserRemoveProp(hwnd, xdg_activation_token_prop));
    TRACE("consume hwnd=%p atom=%u\n", hwnd, atom);
    if (!atom) return;

    if (process_wayland.xdg_activation_v1 && atom_get_ascii(atom, token, sizeof(token)) &&
        (data = wayland_win_data_get(hwnd)))
    {
        struct wayland_surface *surface = data->wayland_surface;

        if (surface && wayland_surface_is_toplevel(surface) &&
            !(surface->minimized && (NtUserGetWindowLongW(hwnd, GWL_STYLE) & WS_MINIMIZE)))
        {
            xdg_activation_v1_activate(process_wayland.xdg_activation_v1, token, surface->wl_surface);
            wl_display_flush(process_wayland.wl_display);
            surface->minimized = surface->restore_requested = FALSE;
        }
        wayland_win_data_release(data);
    }

    NtDeleteAtom(atom);
}

static void xdg_exported_v2_handle_handle(void *private,
                                          struct zxdg_exported_v2 *exported,
                                          const char *handle)
{
    struct wayland_surface *surface = private;
    WCHAR handleW[MAX_ATOM_LEN + 1];
    RTL_ATOM atom, old_atom;
    size_t i, len = strlen(handle);
    HWND child;

    if (surface->zxdg_exported_v2 != exported || len > MAX_ATOM_LEN) return;

    for (i = 0; i < len; i++) handleW[i] = (unsigned char)handle[i];
    handleW[len] = 0;

    if (NtAddAtom(handleW, len * sizeof(WCHAR), &atom)) return;

    old_atom = HandleToULong(NtUserRemoveProp(surface->hwnd, xdg_foreign_handle_prop));
    if (!NtUserSetProp(surface->hwnd, xdg_foreign_handle_prop, ULongToHandle(atom)))
    {
        NtDeleteAtom(atom);
        return;
    }

    if (old_atom) NtDeleteAtom(old_atom);
    surface->exported_handle_atom = atom;
    TRACE("exported hwnd=%p handle=%s\n", surface->hwnd, handle);
    /* a child window of another process waits for this parent to be shown
     * again; driver messages cannot be posted to another process, so the
     * parent's thread tells the child */
    if ((child = NtUserGetProp(surface->hwnd, xdg_foreign_child_prop)))
    {
        TRACE("foreign child %p\n", child);
        NtUserPostMessage(surface->hwnd, WM_WAYLAND_FOREIGN_PARENT_CHANGED, (WPARAM)child, 0);
    }
}

static const struct zxdg_exported_v2_listener xdg_exported_v2_listener =
{
    xdg_exported_v2_handle_handle,
};

static void xdg_imported_v2_handle_destroyed(void *private,
                                             struct zxdg_imported_v2 *imported)
{
    struct wayland_surface *surface = private;

    if (surface->zxdg_imported_v2 != imported) return;
    zxdg_imported_v2_destroy(imported);
    surface->zxdg_imported_v2 = NULL;
    surface->imported_handle_atom = 0;
    surface->foreign_parent_hwnd = 0;
    surface->foreign_activation_pending = FALSE;
    /* the parent has been hidden or destroyed, which hides this window too */
    NtUserPostMessage(surface->hwnd, WM_WAYLAND_FOREIGN_PARENT_CHANGED, 0, 0);
}

static const struct zxdg_imported_v2_listener xdg_imported_v2_listener =
{
    xdg_imported_v2_handle_destroyed,
};

void wayland_surface_update_foreign_parent(struct wayland_surface *surface)
{
    char handle[MAX_ATOM_LEN + 1];
    RTL_ATOM atom;
    HWND parent;

    if (!process_wayland.zxdg_importer_v2 || !wayland_surface_is_toplevel(surface)) return;
    if (!(parent = NtUserGetAncestor(surface->hwnd, GA_ROOT)) || parent == surface->hwnd) return;

    atom = HandleToULong(NtUserGetProp(parent, xdg_foreign_handle_prop));
    if (!atom || (surface->zxdg_imported_v2 && surface->imported_handle_atom == atom)) return;

    if (surface->zxdg_imported_v2)
    {
        zxdg_imported_v2_destroy(surface->zxdg_imported_v2);
        surface->zxdg_imported_v2 = NULL;
        surface->imported_handle_atom = 0;
    }

    if (!atom_get_ascii(atom, handle, sizeof(handle))) return;

    surface->zxdg_imported_v2 =
        zxdg_importer_v2_import_toplevel(process_wayland.zxdg_importer_v2, handle);
    if (!surface->zxdg_imported_v2) return;

    zxdg_imported_v2_add_listener(surface->zxdg_imported_v2,
                                  &xdg_imported_v2_listener, surface);
    zxdg_imported_v2_set_parent_of(surface->zxdg_imported_v2, surface->wl_surface);
    surface->imported_handle_atom = atom;
    surface->foreign_parent_hwnd = parent;
    NtUserSetProp(parent, xdg_foreign_child_prop, surface->hwnd);
    surface->foreign_activation_pending = TRUE;
    wl_display_flush(process_wayland.wl_display);
    TRACE("imported parent hwnd=%p for hwnd=%p handle=%s\n",
          parent, surface->hwnd, handle);
}

/* The parent keeps its child of another process while the child surface comes
 * and goes with the parent's visibility, until the child window is destroyed. */
void wayland_forget_foreign_child(HWND hwnd)
{
    HWND root = NtUserGetAncestor(hwnd, GA_ROOT);

    if (root && root != hwnd && NtUserGetProp(root, xdg_foreign_child_prop) == hwnd)
        NtUserRemoveProp(root, xdg_foreign_child_prop);
}

static void wayland_surface_update_shown(struct wayland_surface *surface);

/* An application that maximizes or restores its window itself, as Office does
 * with its caption buttons, changes the window first and only then asks the
 * compositor. Until the compositor agrees, the surface keeps its old size and
 * the old buffer, which an application drawing with the GPU never painted:
 * it showed white around the children already laid out at the new size, for
 * as long as the application took to lay out and draw (about 200 ms for
 * PowerPoint), since the configure waited for its message loop. When the
 * configure brings the state the window already has, there is nothing for
 * the window to do: show its contents at once. */
static BOOL wayland_surface_apply_made_state(struct wayland_win_data *data)
{
    struct wayland_surface *surface = data->wayland_surface;
    struct wayland_shm_buffer *contents;
    static const enum wayland_surface_config_state mask = WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED |
                                                          WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN;
    struct wayland_surface_config *conf = &surface->requested;
    int width, height;
    BOOL exact;

    if (surface->processing.serial || surface->resizing || surface->window.minimized) return FALSE;
    if (conf->state & ~mask) return FALSE; /* resizing, tiled */
    if ((conf->state & mask) != (surface->window.state & mask)) return FALSE;
    if ((conf->state & mask) == (surface->current.state & mask)) return FALSE;
    if (conf->state & WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN) return FALSE;

    /* a window Win32 maximized reaches past the monitor by its frame,
     * which the surface does not show */
    wayland_surface_update_shown(surface);
    width = wayland_surface_size_from_window(surface, surface->shown.right - surface->shown.left);
    height = wayland_surface_size_from_window(surface, surface->shown.bottom - surface->shown.top);
    if (!wayland_surface_config_is_compatible(conf, width, height, surface->window.state)) return FALSE;
    /* otherwise the window thread gives it the configured size */
    exact = !(conf->state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED) ||
            (width == conf->width && height == conf->height);

    TRACE("hwnd=%p state %#x already made, %dx%d%s\n", surface->hwnd, conf->state, width, height,
          exact ? "" : " (resize pending)");
    surface->processing = *conf;
    surface->processing.processed = TRUE;
    if (exact) memset(conf, 0, sizeof(*conf));
    /* without contents for the new size, the next flush commits */
    if (wayland_surface_reconfigure(surface) && (contents = data->window_contents) &&
        contents->width >= surface->shown.left + wayland_surface_device_size(surface, surface->shown.right - surface->shown.left) &&
        contents->height >= surface->shown.top + wayland_surface_device_size(surface, surface->shown.bottom - surface->shown.top))
    {
        wayland_update_overlays(data, contents, NULL);
        wayland_surface_attach_shm(surface, contents, NULL);
        wl_surface_damage_buffer(surface->wl_surface, 0, 0, INT32_MAX, INT32_MAX);
        wl_surface_commit(surface->wl_surface);
    }
    return exact;
}

static void xdg_surface_handle_configure(void *private, struct xdg_surface *xdg_surface,
                                         uint32_t serial)
{
    struct wayland_surface *surface;
    BOOL should_post = FALSE, initial_configure = FALSE;
    struct wayland_win_data *data;
    HWND hwnd = private;

    TRACE("serial=%u\n", serial);

    if (!(data = wayland_win_data_get(hwnd))) return;

    /* Handle this event only if wayland_surface is still associated with
     * the target xdg_surface. */
    if ((surface = data->wayland_surface) && wayland_surface_is_toplevel(surface) &&
        surface->xdg_surface == xdg_surface)
    {
        /* If we have a previously requested config, we have already sent a
         * WM_WAYLAND_CONFIGURE which hasn't been handled yet. In that case,
         * avoid sending another message to reduce message queue traffic. */
        should_post = surface->requested.serial == 0;
        initial_configure = surface->current.serial == 0;
        surface->pending.serial = serial;
        surface->requested = surface->pending;
        memset(&surface->pending, 0, sizeof(surface->pending));

        if (!initial_configure && wayland_surface_apply_made_state(data))
            should_post = FALSE;
    }

    wayland_win_data_release(data);

    if (should_post) NtUserPostMessage(hwnd, WM_WAYLAND_CONFIGURE, 0, 0);

    /* Flush the window surface in case there is content that we weren't
     * able to flush before due to the lack of the initial configure. */
    if (initial_configure)
    {
        NtUserExposeWindowSurface(hwnd, 0, NULL, 0);
    }
}

static const struct xdg_surface_listener xdg_surface_listener =
{
    xdg_surface_handle_configure
};

static void xdg_toplevel_handle_configure(void *private,
                                          struct xdg_toplevel *xdg_toplevel,
                                          int32_t width, int32_t height,
                                          struct wl_array *states)
{
    struct wayland_surface *surface;
    HWND hwnd = private;
    uint32_t *state;
    enum wayland_surface_config_state config_state = 0;
    struct wayland_win_data *data;

    wl_array_for_each(state, states)
    {
        switch(*state)
        {
        case XDG_TOPLEVEL_STATE_MAXIMIZED:
            config_state |= WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED;
            break;
        case XDG_TOPLEVEL_STATE_RESIZING:
            config_state |= WAYLAND_SURFACE_CONFIG_STATE_RESIZING;
            break;
        case XDG_TOPLEVEL_STATE_TILED_LEFT:
        case XDG_TOPLEVEL_STATE_TILED_RIGHT:
        case XDG_TOPLEVEL_STATE_TILED_TOP:
        case XDG_TOPLEVEL_STATE_TILED_BOTTOM:
            config_state |= WAYLAND_SURFACE_CONFIG_STATE_TILED;
            break;
        case XDG_TOPLEVEL_STATE_FULLSCREEN:
            config_state |= WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN;
            break;
        default:
            break;
        }
    }

    TRACE("hwnd=%p %dx%d,%#x\n", hwnd, width, height, config_state);

    if (!(data = wayland_win_data_get(hwnd))) return;

    if ((surface = data->wayland_surface) && wayland_surface_is_toplevel(surface))
    {
        surface->pending.width = width;
        surface->pending.height = height;
        surface->pending.state = config_state;
    }

    wayland_win_data_release(data);
}

static void xdg_toplevel_handle_close(void *data, struct xdg_toplevel *xdg_toplevel)
{
    NtUserPostMessage((HWND)data, WM_SYSCOMMAND, SC_CLOSE, 0);
}

static const struct xdg_toplevel_listener xdg_toplevel_listener =
{
    xdg_toplevel_handle_configure,
    xdg_toplevel_handle_close
};

/**********************************************************************
 *          wayland_surface_create
 *
 * Creates a role-less wayland surface.
 */
static void surface_update_outputs(HWND hwnd, struct wl_surface *wl_surface, struct wl_output *wl_output, BOOL enter)
{
    struct wayland_win_data *data;
    struct wayland_surface *surface;
    struct wayland_output *output;
    struct wl_array *ids;
    uint32_t *values, *id;
    size_t i, count;
    BOOL changed = FALSE;

    if (!wl_output || !(output = wl_output_get_user_data(wl_output))) return;
    if (!(data = wayland_win_data_get(hwnd))) return;
    if (!(surface = data->wayland_surface) || surface->wl_surface != wl_surface ||
        !wayland_surface_is_toplevel(surface))
    {
        wayland_win_data_release(data);
        return;
    }

    ids = &surface->output_ids;
    values = ids->data;
    count = ids->size / sizeof(*values);
    for (i = 0; i < count; ++i)
        if (values[i] == output->global_id) break;

    if (i == count)
    {
        if (enter && (id = wl_array_add(ids, sizeof(*id))))
        {
            *id = output->global_id;
            changed = TRUE;
        }
    }
    else if (!enter)
    {
        ids->size -= sizeof(*values);
        memmove(values + i, values + i + 1, (count - i - 1) * sizeof(*values));
        changed = TRUE;
    }

    /* Keep the current output while the surface straddles two displays. */
    changed = changed && ids->size;
    wayland_win_data_release(data);
    if (changed) NtUserPostMessage(hwnd, WM_WAYLAND_OUTPUT_CHANGED, 0, 0);
}

static void surface_handle_enter(void *data, struct wl_surface *surface, struct wl_output *output)
{
    surface_update_outputs(data, surface, output, TRUE);
}

static void surface_handle_leave(void *data, struct wl_surface *surface, struct wl_output *output)
{
    surface_update_outputs(data, surface, output, FALSE);
}

static const struct wl_surface_listener surface_listener =
{
    .enter = surface_handle_enter,
    .leave = surface_handle_leave,
};

struct wayland_surface *wayland_surface_create(HWND hwnd)
{
    struct wayland_surface *surface;

    surface = calloc(1, sizeof(*surface));
    if (!surface)
    {
        ERR("Failed to allocate space for Wayland surface\n");
        goto err;
    }

    TRACE("surface=%p\n", surface);

    surface->hwnd = hwnd;
    wl_array_init(&surface->output_ids);
    surface->wl_surface = wl_compositor_create_surface(process_wayland.wl_compositor);
    if (!surface->wl_surface)
    {
        ERR("Failed to create wl_surface Wayland surface\n");
        goto err;
    }
    wl_surface_add_listener(surface->wl_surface, &surface_listener, hwnd);

    surface->wp_viewport =
        wp_viewporter_get_viewport(process_wayland.wp_viewporter,
                                   surface->wl_surface);
    if (!surface->wp_viewport)
    {
        ERR("Failed to create wp_viewport Wayland surface\n");
        goto err;
    }

    surface->window.scale = 1.0;

    return surface;

err:
    if (surface) wayland_surface_destroy(surface);
    return NULL;
}

/**********************************************************************
 *          wayland_surface_destroy
 *
 * Destroys a wayland surface.
 */
void wayland_surface_destroy(struct wayland_surface *surface)
{
    pthread_mutex_lock(&process_wayland.pointer.mutex);
    if (process_wayland.pointer.focused_hwnd == surface->hwnd)
    {
        process_wayland.pointer.focused_hwnd = NULL;
        process_wayland.pointer.enter_serial = 0;
    }
    if (process_wayland.pointer.constraint_hwnd == surface->hwnd)
        wayland_pointer_clear_constraint();
    pthread_mutex_unlock(&process_wayland.pointer.mutex);

    pthread_mutex_lock(&process_wayland.keyboard.mutex);
    if (process_wayland.keyboard.focused_hwnd == surface->hwnd)
        process_wayland.keyboard.focused_hwnd = NULL;
    pthread_mutex_unlock(&process_wayland.keyboard.mutex);

    pthread_mutex_lock(&process_wayland.text_input.mutex);
    if (process_wayland.text_input.focused_hwnd == surface->hwnd)
        process_wayland.text_input.focused_hwnd = NULL;
    pthread_mutex_unlock(&process_wayland.text_input.mutex);

    wayland_surface_clear_role(surface);

    if (surface->wp_viewport)
    {
        wp_viewport_destroy(surface->wp_viewport);
        surface->wp_viewport = NULL;
    }

    if (surface->wl_surface)
    {
        wl_surface_destroy(surface->wl_surface);
        surface->wl_surface = NULL;
    }

    if (surface->big_icon_buffer)
    {
        wayland_shm_buffer_unref(surface->big_icon_buffer);
        surface->big_icon_buffer = NULL;
    }

    if (surface->small_icon_buffer)
    {
        wayland_shm_buffer_unref(surface->small_icon_buffer);
        surface->small_icon_buffer = NULL;
    }

    wl_display_flush(process_wayland.wl_display);

    wl_array_release(&surface->output_ids);
    free(surface);
}

/**********************************************************************
 *          wayland_surface_make_toplevel
 *
 * Gives the toplevel role to a plain wayland surface.
 */
/* The desktop passes the token of the launch in XDG_ACTIVATION_TOKEN. The
 * first window uses it, so that a document opened from the file manager comes
 * up focused despite focus stealing prevention. Tokens work once. */
static void wayland_surface_use_launch_token(struct wayland_surface *surface)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static BOOL used;
    const char *token = NULL;

    if (!process_wayland.xdg_activation_v1) return;
    pthread_mutex_lock(&lock);
    if (!used)
    {
        used = TRUE;
        token = getenv("XDG_ACTIVATION_TOKEN");
    }
    pthread_mutex_unlock(&lock);
    if (!token || !*token) return;

    TRACE("hwnd=%p uses launch token %s\n", surface->hwnd, debugstr_a(token));
    xdg_activation_v1_activate(process_wayland.xdg_activation_v1, token, surface->wl_surface);
}

void wayland_surface_make_toplevel(struct wayland_surface *surface)
{
    WCHAR text[1024];

    TRACE("surface=%p\n", surface);

    assert(!surface->role || surface->role == WAYLAND_SURFACE_ROLE_TOPLEVEL);
    if (surface->xdg_surface && surface->xdg_toplevel) return;

    wayland_surface_clear_role(surface);
    surface->role = WAYLAND_SURFACE_ROLE_TOPLEVEL;

    surface->xdg_surface =
        xdg_wm_base_get_xdg_surface(process_wayland.xdg_wm_base, surface->wl_surface);
    if (!surface->xdg_surface) goto err;
    xdg_surface_add_listener(surface->xdg_surface, &xdg_surface_listener, surface->hwnd);

    surface->xdg_toplevel = xdg_surface_get_toplevel(surface->xdg_surface);
    if (!surface->xdg_toplevel) goto err;
    xdg_toplevel_add_listener(surface->xdg_toplevel, &xdg_toplevel_listener, surface->hwnd);

    if (process_name)
        xdg_toplevel_set_app_id(surface->xdg_toplevel, process_name);

    if (!NtUserInternalGetWindowText(surface->hwnd, text, ARRAY_SIZE(text)))
        text[0] = 0;
    wayland_surface_set_title(surface, text);

    wayland_surface_assign_icon(surface);

    if (process_wayland.zxdg_exporter_v2 &&
        NtUserGetAncestor(surface->hwnd, GA_ROOT) == surface->hwnd)
    {
        surface->zxdg_exported_v2 =
            zxdg_exporter_v2_export_toplevel(process_wayland.zxdg_exporter_v2,
                                              surface->wl_surface);
        if (surface->zxdg_exported_v2)
            zxdg_exported_v2_add_listener(surface->zxdg_exported_v2,
                                          &xdg_exported_v2_listener, surface);
    }
    else
        wayland_surface_update_foreign_parent(surface);

    wl_surface_commit(surface->wl_surface);
    wayland_surface_use_launch_token(surface);
    wl_display_flush(process_wayland.wl_display);

    return;

err:
    wayland_surface_clear_role(surface);
    ERR("Failed to assign toplevel role to wayland surface\n");
}

/**********************************************************************
 *          wayland_surface_set_parent
 *
 * Makes the toplevel a child of its owner's toplevel. Windows keeps owned
 * windows above their owner; without this the compositor raises the owner
 * over them when it is clicked, which hides a modal dialog behind the
 * disabled window it belongs to.
 */
void wayland_surface_set_parent(struct wayland_surface *surface, struct wayland_surface *parent)
{
    struct xdg_toplevel *toplevel = NULL;

    if (!wayland_surface_is_toplevel(surface)) return;
    if (parent && parent != surface && wayland_surface_is_toplevel(parent)) toplevel = parent->xdg_toplevel;
    if (surface->parent_toplevel == toplevel) return;
    TRACE("hwnd=%p parent=%p\n", surface->hwnd, parent ? parent->hwnd : NULL);
    xdg_toplevel_set_parent(surface->xdg_toplevel, toplevel);
    surface->parent_toplevel = toplevel;
}

/**********************************************************************
 *          wayland_surface_make_subsurface
 *
 * Gives the subsurface role to a plain wayland surface.
 */
void wayland_surface_make_subsurface(struct wayland_surface *surface,
                                     struct wayland_surface *parent)
{
    assert(!surface->role || surface->role == WAYLAND_SURFACE_ROLE_SUBSURFACE);
    if (surface->wl_subsurface && surface->toplevel_hwnd == parent->hwnd) return;

    wayland_surface_clear_role(surface);
    surface->role = WAYLAND_SURFACE_ROLE_SUBSURFACE;

    TRACE("surface=%p parent=%p\n", surface, parent);

    surface->wl_subsurface =
        wl_subcompositor_get_subsurface(process_wayland.wl_subcompositor,
                                        surface->wl_surface,
                                        parent->wl_surface);
    if (!surface->wl_subsurface)
    {
        ERR("Failed to create client wl_subsurface\n");
        goto err;
    }

    surface->role = WAYLAND_SURFACE_ROLE_SUBSURFACE;
    surface->toplevel_hwnd = parent->hwnd;

    /* Present contents independently of the parent surface. */
    wl_subsurface_set_desync(surface->wl_subsurface);

    wl_display_flush(process_wayland.wl_display);

    return;

err:
    wayland_surface_clear_role(surface);
    ERR("Failed to assign subsurface role to wayland surface\n");
}

/**********************************************************************
 *          wayland_surface_clear_role
 *
 * Clears the role related Wayland objects of a Wayland surface, making it a
 * plain surface again. We can later assign the same role (but not a
 * different one!) to the surface.
 */
void wayland_surface_clear_role(struct wayland_surface *surface)
{
    TRACE("surface=%p\n", surface);

    if (surface->zxdg_imported_v2)
    {
        zxdg_imported_v2_destroy(surface->zxdg_imported_v2);
        surface->zxdg_imported_v2 = NULL;
        surface->imported_handle_atom = 0;
        surface->foreign_parent_hwnd = 0;
        surface->foreign_activation_pending = FALSE;
    }

    if (surface->zxdg_exported_v2)
    {
        zxdg_exported_v2_destroy(surface->zxdg_exported_v2);
        surface->zxdg_exported_v2 = NULL;
    }

    if (surface->exported_handle_atom)
    {
        NtUserRemoveProp(surface->hwnd, xdg_foreign_handle_prop);
        NtDeleteAtom(surface->exported_handle_atom);
        surface->exported_handle_atom = 0;
    }

    switch (surface->role)
    {
    case WAYLAND_SURFACE_ROLE_NONE:
        break;

    case WAYLAND_SURFACE_ROLE_TOPLEVEL:
        if (surface->xdg_toplevel_icon)
        {
            xdg_toplevel_icon_manager_v1_set_icon(
                process_wayland.xdg_toplevel_icon_manager_v1,
                surface->xdg_toplevel, NULL);
            xdg_toplevel_icon_v1_destroy(surface->xdg_toplevel_icon);
            surface->xdg_toplevel_icon = NULL;
        }

        if (surface->xdg_toplevel)
        {
            xdg_toplevel_destroy(surface->xdg_toplevel);
            surface->xdg_toplevel = NULL;
            surface->parent_toplevel = NULL;
        }

        if (surface->xdg_surface)
        {
            xdg_surface_destroy(surface->xdg_surface);
            surface->xdg_surface = NULL;
        }
        surface->output_ids.size = 0;
        break;

    case WAYLAND_SURFACE_ROLE_SUBSURFACE:
        if (surface->wl_subsurface)
        {
            wl_subsurface_destroy(surface->wl_subsurface);
            surface->wl_subsurface = NULL;
        }

        surface->toplevel_hwnd = 0;
        break;
    }

    memset(&surface->pending, 0, sizeof(surface->pending));
    memset(&surface->requested, 0, sizeof(surface->requested));
    memset(&surface->processing, 0, sizeof(surface->processing));
    memset(&surface->current, 0, sizeof(surface->current));
    surface->toplevel_hwnd = 0;

    /* Ensure no buffer is attached, otherwise future role assignments may fail. */
    wl_surface_attach(surface->wl_surface, NULL, 0, 0);
    wl_surface_commit(surface->wl_surface);

    surface->content_width = 0;
    surface->content_height = 0;
    surface->minimized = surface->restore_requested = surface->restore_refused = FALSE;

    wl_display_flush(process_wayland.wl_display);
}

/**********************************************************************
 *          wayland_surface_attach_shm
 *
 * Attaches a SHM buffer to a wayland surface.
 *
 * The buffer is marked as unavailable until committed and subsequently
 * released by the compositor.
 */
void wayland_surface_attach_shm(struct wayland_surface *surface,
                                struct wayland_shm_buffer *shm_buffer,
                                HRGN surface_damage_region)
{
    RGNDATA *surface_damage;
    int win_width, win_height;
    RECT shown;

    TRACE("surface=%p shm_buffer=%p (%dx%d)\n",
          surface, shm_buffer, shm_buffer->width, shm_buffer->height);

    shm_buffer->busy = TRUE;
    wayland_shm_buffer_ref(shm_buffer);

    wl_surface_attach(surface->wl_surface, shm_buffer->wl_buffer, 0, 0);

    /* Add surface damage, i.e., which parts of the surface have changed since
     * the last surface commit. Note that this is different from the buffer
     * damage region. */
    surface_damage = get_region_data(surface_damage_region);
    if (surface_damage)
    {
        RECT *rgn_rect = (RECT *)surface_damage->Buffer;
        RECT *rgn_rect_end = rgn_rect + surface_damage->rdh.nCount;

        for (;rgn_rect < rgn_rect_end; rgn_rect++)
        {
            wl_surface_damage_buffer(surface->wl_surface,
                                     rgn_rect->left, rgn_rect->top,
                                     rgn_rect->right - rgn_rect->left,
                                     rgn_rect->bottom - rgn_rect->top);
        }
        free(surface_damage);
    }

    wayland_surface_get_shown(surface, &shown);
    /* Show the window's pixels one to one, see wayland_surface_size_from_window(). */
    win_width = wayland_surface_device_size(surface, shown.right - shown.left);
    win_height = wayland_surface_device_size(surface, shown.bottom - shown.top);

    /* It is an error to specify a wp_viewporter source rectangle that
     * is partially or completely outside of the wl_buffe.
     * 0 is also an invalid width / height value so use 1x1 instead.
     */
    shown.left = max(0, min(shown.left, shm_buffer->width - 1));
    shown.top = max(0, min(shown.top, shm_buffer->height - 1));
    win_width = max(1, min(win_width, shm_buffer->width - shown.left));
    win_height = max(1, min(win_height, shm_buffer->height - shown.top));

    wp_viewport_set_source(surface->wp_viewport,
                           wl_fixed_from_int(shown.left), wl_fixed_from_int(shown.top),
                           wl_fixed_from_int(win_width),
                           wl_fixed_from_int(win_height));

    surface->content_width = win_width;
    surface->content_height = win_height;
}

/**********************************************************************
 *          wayland_surface_config_is_compatible
 *
 * Checks whether a wayland_surface_config object is compatible with the
 * the provided arguments.
 */
BOOL wayland_surface_config_is_compatible(struct wayland_surface_config *conf,
                                          int width, int height,
                                          enum wayland_surface_config_state state)
{
    static enum wayland_surface_config_state mask =
        WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED;

    /* We require the same state. */
    if ((state & mask) != (conf->state & mask)) return FALSE;

    /* The maximized state requires the configured size. During surface
     * reconfiguration we can use surface geometry to provide smaller areas
     * from larger sizes, so only smaller sizes are incompatible. */
    if ((conf->state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED) &&
        (width < conf->width || height < conf->height))
    {
        return FALSE;
    }

    /* The fullscreen state requires a size smaller or equal to the configured
     * size. If we have a larger size, we can use surface geometry during
     * surface reconfiguration to provide the smaller size, so we are always
     * compatible with a fullscreen state. */

    return TRUE;
}

/**********************************************************************
 *          wayland_surface_get_rect_in_monitor
 *
 * Gets the largest rectangle within a surface's window (in window coordinates)
 * that is visible in a monitor.
 */
static void wayland_surface_get_rect_in_monitor(struct wayland_surface *surface,
                                                RECT *rect)
{
    HMONITOR hmonitor;
    MONITORINFO mi;

    mi.cbSize = sizeof(mi);
    if (!(hmonitor = NtUserMonitorFromRect(&surface->window.rect, 0)) ||
        !NtUserGetMonitorInfo(hmonitor, (MONITORINFO *)&mi))
    {
        SetRectEmpty(rect);
        return;
    }

    intersect_rect(rect, &mi.rcMonitor, &surface->window.rect);
    OffsetRect(rect, -surface->window.rect.left, -surface->window.rect.top);
}

/* Windows places a maximized window's frame outside the monitor, and an
 * application that draws its own frame, as Office does, insets its client
 * area by it. The compositor shows the whole surface, so show the window
 * without that frame: it showed as a grey line and band along every edge of
 * the screen, and would on a neighbouring monitor. Cropping the buffer keeps
 * its pixels one to one, which a window geometry offset of a fractional
 * surface size would not. */
static void wayland_surface_update_shown(struct wayland_surface *surface)
{
    struct wayland_window_config *window = &surface->window;
    int width = window->rect.right - window->rect.left, height = window->rect.bottom - window->rect.top;
    RECT client = window->client_rect;

    SetRect(&surface->shown, 0, 0, width, height);
    if (surface->role != WAYLAND_SURFACE_ROLE_TOPLEVEL ||
        (window->state & (WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED |
                          WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN)) != WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED)
        return;
    /* Where the monitor is, only the compositor knows (Wine does not know of
     * the desktop's panels, for one), so leave out the frame Windows puts
     * outside it, but never more than the non-client area on that side. */
    OffsetRect(&client, -window->rect.left, -window->rect.top);
    surface->shown.left = max(0, min((int)window->max_frame.cx, (int)client.left));
    surface->shown.top = max(0, min((int)window->max_frame.cy, (int)client.top));
    surface->shown.right = width - max(0, min((int)window->max_frame.cx, width - (int)client.right));
    surface->shown.bottom = height - max(0, min((int)window->max_frame.cy, height - (int)client.bottom));
    if (IsRectEmpty(&surface->shown)) SetRect(&surface->shown, 0, 0, width, height);
}

/**********************************************************************
 *          wayland_surface_buffer_fits
 *
 * Whether a buffer has the part of the window the surface shows. When a
 * maximized window is restored, the window surface flushes its new, smaller
 * buffer before the window's new rectangle reaches the surface: showing it
 * with the maximized crop stretched the restored window over the screen for
 * a frame. That buffer waits for the new rectangle.
 */
BOOL wayland_surface_buffer_fits(struct wayland_surface *surface, struct wayland_shm_buffer *buffer)
{
    int width = surface->window.rect.right - surface->window.rect.left;
    int height = surface->window.rect.bottom - surface->window.rect.top;
    RECT shown;

    wayland_surface_update_shown(surface);
    wayland_surface_get_shown(surface, &shown);
    if (!shown.left && !shown.top && shown.right == width && shown.bottom == height) return TRUE;
    return buffer->width >= shown.left + wayland_surface_device_size(surface, shown.right - shown.left) &&
           buffer->height >= shown.top + wayland_surface_device_size(surface, shown.bottom - shown.top);
}

/**********************************************************************
 *          wayland_surface_get_shown
 *
 * The part of the window the surface shows, in window coordinates.
 */
void wayland_surface_get_shown(struct wayland_surface *surface, RECT *rect)
{
    if (!IsRectEmpty(&surface->shown)) *rect = surface->shown;
    else SetRect(rect, 0, 0, surface->window.rect.right - surface->window.rect.left,
                 surface->window.rect.bottom - surface->window.rect.top);
}

/**********************************************************************
 *          wayland_surface_reconfigure_geometry
 *
 * Sets the xdg_surface geometry
 */
static void wayland_surface_reconfigure_geometry(struct wayland_surface *surface,
                                                 int width, int height)
{
    RECT rect;

    /* If the window size is bigger than the current state accepts, use the
     * largest visible (from Windows' perspective) subregion of the window. */
    if ((surface->current.state & (WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED |
                                   WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN)) &&
        (width > surface->current.width || height > surface->current.height))
    {
        wayland_surface_get_rect_in_monitor(surface, &rect);

        wayland_surface_coords_from_window(surface, rect.left, rect.top,
                                           (int *)&rect.left, (int *)&rect.top);
        wayland_surface_coords_from_window(surface, rect.right, rect.bottom,
                                           (int *)&rect.right, (int *)&rect.bottom);

        /* If the window rect in the monitor is smaller than required,
         * fall back to an appropriately sized rect at the top-left. */
        if ((surface->current.state & WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED) &&
            (rect.right - rect.left < surface->current.width ||
             rect.bottom - rect.top < surface->current.height))
        {
            SetRect(&rect, 0, 0, surface->current.width, surface->current.height);
        }
        else
        {
            rect.right = min(rect.right, rect.left + surface->current.width);
            rect.bottom = min(rect.bottom, rect.top + surface->current.height);
        }
        TRACE("Window is too large for Wayland state, using subregion\n");
    }
    else
    {
        SetRect(&rect, 0, 0, width, height);
    }

    TRACE("hwnd=%p geometry=%s\n", surface->hwnd, wine_dbgstr_rect(&rect));

    if (!IsRectEmpty(&rect))
    {
        xdg_surface_set_window_geometry(surface->xdg_surface,
                                        rect.left, rect.top,
                                        rect.right - rect.left,
                                        rect.bottom - rect.top);
    }
}

/**********************************************************************
 *          wayland_surface_reconfigure_size
 *
 * Sets the surface size with viewporter
 */
static void wayland_surface_reconfigure_size(struct wayland_surface *surface,
                                             int width, int height)
{
    TRACE("hwnd=%p size=%dx%d\n", surface->hwnd, width, height);

    if (width != 0 && height != 0)
        wp_viewport_set_destination(surface->wp_viewport, width, height);
    else
        wp_viewport_set_destination(surface->wp_viewport, -1, -1);
}

/* The surface coordinate of the near edge of a subsurface (in window pixels),
 * as the compositor shows it: at the device pixel nearest to the surface
 * coordinate times the scale. */
static int surface_edge_from_window(struct wayland_surface *surface, int window)
{
    double scale = surface->window.scale;
    int base = floor(window / scale), candidate;

    for (candidate = base - 1; candidate <= base + 2; candidate++)
        if ((int)round(candidate * scale) == window) return candidate;
    /* Not reachable: cover the window pixel rather than leave it out. */
    for (candidate = base + 1; ; candidate--)
        if ((int)round(candidate * scale) < window) return candidate;
}

/* The surface size that takes a subsurface placed at surface coordinate pos
 * to the window edge far. The compositor rounds the position and the size of
 * a subsurface to device pixels each on their own (KWin does), so the far
 * edge is not where pos + size would land: Office's ribbon, 222 pixels tall
 * at 125%, showed a pixel short and its last row white, as did a column at
 * the end of Publisher's scroll bar. Where no size reaches the edge exactly
 * (one in five at 125%), cover the pixel rather than leave it out. */
static int surface_extent_from_window(struct wayland_surface *surface, int pos, int far)
{
    double scale = surface->window.scale;
    int start = round(pos * scale), size = max(1, (int)floor((far - start) / scale) - 1);

    while (size > 1 && start + (int)round((size - 1) * scale) >= far) size--;
    while (start + (int)round(size * scale) < far) size++;
    return size;
}

/**********************************************************************
 *          wayland_surface_reconfigure_client
 *
 * Reconfigures the subsurface covering the client area.
 */
/* Returns whether the subsurface moved. */
static BOOL wayland_surface_reconfigure_client(struct wayland_surface *surface,
                                               struct wayland_client_surface *client,
                                               const RECT *client_rect)
{
    struct wayland_window_config *window = &surface->window;
    int client_x, client_y, x, y;
    int client_width, client_height, width, height;
    int visible_left, visible_top, visible_right, visible_bottom;
    int src_x = 0, src_y = 0, src_width = 0, src_height = 0;
    RECT shown;
    UINT buffer_width = client->present_width, buffer_height = client->present_height;
    BOOL crop, moved = FALSE;

    /* The offset of the client area origin relatively to the window origin. */
    client_x = client_rect->left + window->client_rect.left - window->rect.left;
    client_y = client_rect->top + window->client_rect.top - window->rect.top;

    client_width = client_rect->right - client_rect->left;
    client_height = client_rect->bottom - client_rect->top;

    /* Windows clips child windows to their parent; Wayland subsurfaces are
     * not clipped. Office grows its document view before moving it when the
     * ribbon collapses, so the view would cover the desktop below the window
     * for several frames. Show only the part inside the window's client
     * area, to which Windows clips children: Office's document view reaches
     * past the frame on the right and at the bottom, and covered the
     * one-pixel border Office draws around its window there. */
    wayland_surface_get_shown(surface, &shown);
    visible_left = max(client_x, (int)shown.left);
    visible_top = max(client_y, (int)shown.top);
    visible_right = min(client_x + client_width, (int)shown.right);
    visible_bottom = min(client_y + client_height, (int)shown.bottom);
    if (!IsRectEmpty(&window->client_rect))
    {
        visible_left = max(visible_left, (int)(window->client_rect.left - window->rect.left));
        visible_top = max(visible_top, (int)(window->client_rect.top - window->rect.top));
        visible_right = min(visible_right, (int)(window->client_rect.right - window->rect.left));
        visible_bottom = min(visible_bottom, (int)(window->client_rect.bottom - window->rect.top));
    }
    /* Children are clipped to the toplevel's window region as well. */
    if (window->region_clipped)
    {
        visible_left = max(visible_left, (int)window->region_clip.left);
        visible_top = max(visible_top, (int)window->region_clip.top);
        visible_right = min(visible_right, (int)window->region_clip.right);
        visible_bottom = min(visible_bottom, (int)window->region_clip.bottom);
    }
    crop = client->wl_subsurface && client_width > 0 && client_height > 0 &&
           (visible_left != client_x || visible_top != client_y ||
            visible_right != client_x + client_width || visible_bottom != client_y + client_height);
    if (crop && (visible_right <= visible_left || visible_bottom <= visible_top))
    {
        /* Entirely outside: a subsurface can't be hidden without taking the
         * buffer away from Vulkan, show a single pixel inside the window. */
        visible_left = max((int)shown.left, min(client_x, (int)shown.right - 1));
        visible_top = max((int)shown.top, min(client_y, (int)shown.bottom - 1));
        visible_right = visible_left + 1;
        visible_bottom = visible_top + 1;
        if (buffer_width && buffer_height) src_width = src_height = 1;
    }
    else if (crop && buffer_width && buffer_height)
    {
        src_x = (INT64)(visible_left - client_x) * buffer_width / client_width;
        src_y = (INT64)(visible_top - client_y) * buffer_height / client_height;
        src_width = (INT64)(visible_right - client_x) * buffer_width / client_width - src_x;
        src_height = (INT64)(visible_bottom - client_y) * buffer_height / client_height - src_y;
    }
    if (!crop || src_width <= 0 || src_height <= 0)
    {
        crop = FALSE;
        visible_left = client_x;
        visible_top = client_y;
        visible_right = client_x + client_width;
        visible_bottom = client_y + client_height;
    }
    /* Subsurfaces are placed and sized in whole surface pixels, which the
     * compositor rounds to device pixels each on their own. Under a fractional
     * scale, sizes taken from the window size showed most GPU children a pixel
     * or two larger than their image, resampling all of it (blurry text), or a
     * pixel short of their window (a white line along Word's task panes and
     * below Office's ribbon). Pick the position that lands on the device pixel
     * of the near edge and the size that reaches the far one, and where none
     * does (one in five at 125%), the next one outwards. */
    x = surface_edge_from_window(surface, visible_left - shown.left);
    y = surface_edge_from_window(surface, visible_top - shown.top);
    width = surface_extent_from_window(surface, x, visible_right - shown.left);
    height = surface_extent_from_window(surface, y, visible_bottom - shown.top);

    TRACE("hwnd=%p subsurface=%d,%d+%dx%d\n", surface->hwnd, x, y, width, height);
    TRACE_(uistack)("GPU hwnd %p in %p at %d,%d size %dx%d (window %s)%s\n", client->client.hwnd,
                    surface->hwnd, x, y, width, height, wine_dbgstr_rect(client_rect),
                    crop ? " cropped" : client->presenting ? "" : " (window change)");

    /* Only position here: placing the subsurface right above its parent and
     * committing would show its siblings in the wrong order for a frame until
     * wayland_restack_client_surfaces() restores the window stacking. */
    if (client->wl_subsurface && (!client->positioned || client->x != x || client->y != y))
    {
        wl_subsurface_set_position(client->wl_subsurface, x, y);
        client->positioned = TRUE;
        client->x = x;
        client->y = y;
        moved = TRUE;
    }

    /* Size and crop are surface state that only a present commits. Once
     * presents report their image size, leave them to presents, except when
     * the window now extends past its parent: the current image would show
     * outside the window until the next present, so crop it now. Undo a crop
     * now as well: a window that does not change, as an Office pane after
     * its frame was minimized and restored, may never present again. */
    if (!client->presenting && client->present_width && !crop && !client->cropped) return moved;

    if (crop)
    {
        /* The surface shows the image of the last present or, when its
         * commit is still on the way, the one before. A source outside the
         * buffer is a protocol error, so keep it inside both. */
        if (!client->presenting && client->previous_width)
        {
            src_width = min(src_width, (int)min(client->previous_width, buffer_width) - src_x);
            src_height = min(src_height, (int)min(client->previous_height, buffer_height) - src_y);
            if (src_width <= 0 || src_height <= 0) return moved;
        }
        wp_viewport_set_source(client->wp_viewport, wl_fixed_from_int(src_x), wl_fixed_from_int(src_y),
                               wl_fixed_from_int(src_width), wl_fixed_from_int(src_height));
        client->cropped = TRUE;
    }
    else if (client->cropped)
    {
        wp_viewport_set_source(client->wp_viewport, wl_fixed_from_int(-1), wl_fixed_from_int(-1),
                               wl_fixed_from_int(-1), wl_fixed_from_int(-1));
        client->cropped = FALSE;
    }
    if (width != 0 && height != 0)
        wp_viewport_set_destination(client->wp_viewport, width, height);
    else /* We can't have a 0x0 destination, use 1x1 instead. */
        wp_viewport_set_destination(client->wp_viewport, 1, 1);
    /* The subsurface is desynchronized, this applies the crop right away.
     * A commit in the middle of a present would come between the graphics
     * driver attaching its buffer and setting its release point, which with
     * explicit sync is a protocol error that ends the process (KWin, while
     * PowerPoint maximized); that present's own commit applies the crop. */
    if (!client->presenting && client->present_width && !client->in_present)
        wl_surface_commit(client->wl_surface);
    return moved;
}

/**********************************************************************
 *          wayland_surface_reconfigure_xdg
 *
 * Reconfigures the xdg surface as needed to match the latest requested
 * state.
 */
static BOOL wayland_surface_reconfigure_xdg(struct wayland_surface *surface,
                                            int width, int height)
{
    struct wayland_window_config *window = &surface->window;

    /* Acknowledge any compatible processed config. */
    if (surface->processing.serial && surface->processing.processed &&
        wayland_surface_config_is_compatible(&surface->processing,
                                             width, height,
                                             window->state))
    {
        surface->current = surface->processing;
        memset(&surface->processing, 0, sizeof(surface->processing));
        if (surface->current.serial != surface->acked_serial)
            xdg_surface_ack_configure(surface->xdg_surface, surface->current.serial);
        surface->acked_serial = surface->current.serial;
    }
    /* If this is the initial configure, and we have a compatible requested
     * config, use that, in order to draw windows that don't go through the
     * message loop (e.g., some splash screens). */
    else if (!surface->current.serial && surface->requested.serial &&
             wayland_surface_config_is_compatible(&surface->requested,
                                                  width, height,
                                                  window->state))
    {
        surface->current = surface->requested;
        memset(&surface->requested, 0, sizeof(surface->requested));
        if (surface->current.serial != surface->acked_serial)
            xdg_surface_ack_configure(surface->xdg_surface, surface->current.serial);
        surface->acked_serial = surface->current.serial;
    }
    else if (!surface->current.serial ||
             !wayland_surface_config_is_compatible(&surface->current,
                                                   width, height,
                                                   window->state))
    {
        return FALSE;
    }

    wayland_surface_reconfigure_geometry(surface, width, height);

    return TRUE;
}

/**********************************************************************
 *          wayland_surface_reconfigure_subsurface
 *
 * Reconfigures the subsurface as needed to match the latest requested
 * state.
 */
static void wayland_surface_reconfigure_subsurface(struct wayland_surface *surface)
{
    struct wayland_win_data *toplevel_data;
    struct wayland_surface *toplevel_surface;
    int local_x, local_y, x, y;

    if (surface->processing.serial && surface->processing.processed &&
        (toplevel_data = wayland_win_data_get_nolock(surface->toplevel_hwnd)) &&
        (toplevel_surface = toplevel_data->wayland_surface))
    {
        RECT shown;

        wayland_surface_get_shown(toplevel_surface, &shown);
        local_x = surface->window.rect.left - toplevel_surface->window.rect.left - shown.left;
        local_y = surface->window.rect.top - toplevel_surface->window.rect.top - shown.top;

        wayland_surface_coords_from_window(surface, local_x, local_y, &x, &y);

        TRACE("hwnd=%p pos=%d,%d\n", surface->hwnd, x, y);

        wl_subsurface_set_position(surface->wl_subsurface, x, y);
        /* popups go above every client surface of their toplevel */
        toplevel_data->restack_pending = TRUE;
        wl_surface_commit(toplevel_surface->wl_surface);

        memset(&surface->processing, 0, sizeof(surface->processing));
    }
}

/**********************************************************************
 *          wayland_surface_reconfigure
 *
 * Reconfigures the wayland surface as needed to match the latest requested
 * state.
 */
BOOL wayland_surface_reconfigure(struct wayland_surface *surface)
{
    struct wayland_window_config *window = &surface->window;
    int win_width, win_height, width, height;

    wayland_surface_update_shown(surface);
    win_width = surface->shown.right - surface->shown.left;
    win_height = surface->shown.bottom - surface->shown.top;

    width = wayland_surface_size_from_window(surface, win_width);
    height = wayland_surface_size_from_window(surface, win_height);

    TRACE("hwnd=%p window=%dx%d,%#x processing=%dx%d,%#x current=%dx%d,%#x\n",
          surface->hwnd, win_width, win_height, window->state,
          surface->processing.width, surface->processing.height,
          surface->processing.state, surface->current.width,
          surface->current.height, surface->current.state);

    switch (surface->role)
    {
    case WAYLAND_SURFACE_ROLE_NONE:
        break;
    case WAYLAND_SURFACE_ROLE_TOPLEVEL:
        if (!surface->xdg_surface) break; /* surface role has been cleared */
        if (!wayland_surface_reconfigure_xdg(surface, width, height)) return FALSE;
        break;
    case WAYLAND_SURFACE_ROLE_SUBSURFACE:
        if (!surface->wl_subsurface) break; /* surface role has been cleared */
        wayland_surface_reconfigure_subsurface(surface);
        break;
    }

    wayland_surface_reconfigure_size(surface, width, height);

    return TRUE;
}

/**********************************************************************
 *          wayland_shm_buffer_ref
 *
 * Increases the reference count of a SHM buffer.
 */
void wayland_shm_buffer_ref(struct wayland_shm_buffer *shm_buffer)
{
    InterlockedIncrement(&shm_buffer->ref);
}

/**********************************************************************
 *          wayland_shm_buffer_unref
 *
 * Decreases the reference count of a SHM buffer (and may destroy it).
 */
void wayland_shm_buffer_unref(struct wayland_shm_buffer *shm_buffer)
{
    if (InterlockedDecrement(&shm_buffer->ref) > 0) return;

    TRACE("destroying %p map=%p\n", shm_buffer, shm_buffer->map_data);

    if (shm_buffer->wl_buffer)
        wl_buffer_destroy(shm_buffer->wl_buffer);
    if (shm_buffer->map_data)
        NtUnmapViewOfSection(GetCurrentProcess(), shm_buffer->map_data);
    if (shm_buffer->damage_region)
        NtGdiDeleteObjectApp(shm_buffer->damage_region);

    free(shm_buffer);
}

/**********************************************************************
 *          wayland_shm_buffer_create
 *
 * Creates a SHM buffer with the specified width, height and format.
 */
struct wayland_shm_buffer *wayland_shm_buffer_create(int width, int height,
                                                     enum wl_shm_format format)
{
    struct wayland_shm_buffer *shm_buffer = NULL;
    HANDLE handle = 0;
    int fd = -1;
    SIZE_T view_size = 0;
    LARGE_INTEGER section_size;
    NTSTATUS status;
    struct wl_shm_pool *pool;
    int stride, size;

    stride = width * WINEWAYLAND_BYTES_PER_PIXEL;
    size = stride * height;
    if (size == 0)
    {
        ERR("Invalid shm_buffer size %dx%d\n", width, height);
        goto err;
    }

    shm_buffer = calloc(1, sizeof(*shm_buffer));
    if (!shm_buffer)
    {
        ERR("Failed to allocate space for SHM buffer\n");
        goto err;
    }

    TRACE("%p %dx%d format=%d size=%d\n", shm_buffer, width, height, format, size);

    shm_buffer->ref = 1;
    shm_buffer->width = width;
    shm_buffer->height = height;
    shm_buffer->format = format;
    shm_buffer->map_size = size;

    shm_buffer->damage_region = NtGdiCreateRectRgn(0, 0, width, height);
    if (!shm_buffer->damage_region)
    {
        ERR("Failed to create buffer damage region\n");
        goto err;
    }

    section_size.QuadPart = size;
    status = NtCreateSection(&handle,
                             GENERIC_READ | SECTION_MAP_READ | SECTION_MAP_WRITE,
                             NULL, &section_size, PAGE_READWRITE, SEC_COMMIT, 0);
    if (status)
    {
        ERR("Failed to create SHM section status=0x%x\n", status);
        goto err;
    }

    status = NtMapViewOfSection(handle, GetCurrentProcess(),
                                (PVOID)&shm_buffer->map_data, 0, 0, NULL,
                                &view_size, ViewUnmap, 0, PAGE_READWRITE);
    if (status)
    {
        shm_buffer->map_data = NULL;
        ERR("Failed to create map SHM handle status=0x%x\n", status);
        goto err;
    }

    status = wine_server_handle_to_fd(handle, FILE_READ_DATA, &fd, NULL);
    if (status)
    {
        ERR("Failed to get fd from SHM handle status=0x%x\n", status);
        goto err;
    }

    pool = wl_shm_create_pool(process_wayland.wl_shm, fd, size);
    if (!pool)
    {
        ERR("Failed to create SHM pool fd=%d size=%d\n", fd, size);
        goto err;
    }
    shm_buffer->wl_buffer = wl_shm_pool_create_buffer(pool, 0, width, height,
                                                      stride, format);
    wl_shm_pool_destroy(pool);
    if (!shm_buffer->wl_buffer)
    {
        ERR("Failed to create SHM buffer %dx%d\n", width, height);
        goto err;
    }

    close(fd);
    NtClose(handle);

    TRACE("=> map=%p\n", shm_buffer->map_data);

    return shm_buffer;

err:
    if (fd >= 0) close(fd);
    if (handle) NtClose(handle);
    if (shm_buffer) wayland_shm_buffer_unref(shm_buffer);
    return NULL;
}

/***********************************************************************
 *           wayland_shm_buffer_from_color_bitmaps
 *
 * Create a wayland_shm_buffer for a color bitmap.
 *
 * Adapted from wineandroid.drv code.
 */
struct wayland_shm_buffer *wayland_shm_buffer_from_color_bitmaps(HDC hdc, HBITMAP color,
                                                                 HBITMAP mask)
{
    struct wayland_shm_buffer *shm_buffer = NULL;
    char buffer[FIELD_OFFSET(BITMAPINFO, bmiColors[256])];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    BITMAP bm;
    unsigned int *ptr, *bits = NULL;
    unsigned char *mask_bits = NULL;
    int i, j;
    BOOL has_alpha = FALSE;

    if (!NtGdiExtGetObjectW(color, sizeof(bm), &bm)) goto failed;

    shm_buffer = wayland_shm_buffer_create(bm.bmWidth, bm.bmHeight,
                                           WL_SHM_FORMAT_ARGB8888);
    if (!shm_buffer) goto failed;
    bits = shm_buffer->map_data;

    info->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info->bmiHeader.biWidth = bm.bmWidth;
    info->bmiHeader.biHeight = -bm.bmHeight;
    info->bmiHeader.biPlanes = 1;
    info->bmiHeader.biBitCount = 32;
    info->bmiHeader.biCompression = BI_RGB;
    info->bmiHeader.biSizeImage = bm.bmWidth * bm.bmHeight * 4;
    info->bmiHeader.biXPelsPerMeter = 0;
    info->bmiHeader.biYPelsPerMeter = 0;
    info->bmiHeader.biClrUsed = 0;
    info->bmiHeader.biClrImportant = 0;

    if (!NtGdiGetDIBitsInternal(hdc, color, 0, bm.bmHeight, bits, info,
                                DIB_RGB_COLORS, 0, 0))
        goto failed;

    for (i = 0; i < bm.bmWidth * bm.bmHeight; i++)
        if ((has_alpha = (bits[i] & 0xff000000) != 0)) break;

    if (!has_alpha)
    {
        unsigned int width_bytes = (bm.bmWidth + 31) / 32 * 4;
        /* generate alpha channel from the mask */
        info->bmiHeader.biBitCount = 1;
        info->bmiHeader.biSizeImage = width_bytes * bm.bmHeight;
        if (!(mask_bits = malloc(info->bmiHeader.biSizeImage))) goto failed;
        if (!NtGdiGetDIBitsInternal(hdc, mask, 0, bm.bmHeight, mask_bits,
                                    info, DIB_RGB_COLORS, 0, 0))
            goto failed;
        ptr = bits;
        for (i = 0; i < bm.bmHeight; i++)
        {
            for (j = 0; j < bm.bmWidth; j++, ptr++)
            {
                if (!((mask_bits[i * width_bytes + j / 8] << (j % 8)) & 0x80))
                    *ptr |= 0xff000000;
            }
        }
        free(mask_bits);
    }

    /* Wayland requires pre-multiplied alpha values */
    for (ptr = bits, i = 0; i < bm.bmWidth * bm.bmHeight; ptr++, i++)
    {
        unsigned char alpha = *ptr >> 24;
        if (alpha == 0)
        {
            *ptr = 0;
        }
        else if (alpha != 255)
        {
            *ptr = (alpha << 24) |
                   (((BYTE)(*ptr >> 16) * alpha / 255) << 16) |
                   (((BYTE)(*ptr >> 8) * alpha / 255) << 8) |
                   (((BYTE)*ptr * alpha / 255));
        }
    }

    return shm_buffer;

failed:
    if (shm_buffer) wayland_shm_buffer_unref(shm_buffer);
    free(mask_bits);
    return NULL;
}

/**********************************************************************
 *          wayland_surface_coords_from_window
 *
 * Converts the window (logical) coordinates to wayland surface-local coordinates.
 */
void wayland_surface_coords_from_window(struct wayland_surface *surface,
                                        int window_x, int window_y,
                                        int *surface_x, int *surface_y)
{
    *surface_x = round(window_x / surface->window.scale);
    *surface_y = round(window_y / surface->window.scale);
}

/**********************************************************************
 *          wayland_surface_size_from_window
 *
 * The surface size for a window size. The compositor shows a surface at the
 * nearest device pixels, so under a fractional scale some window sizes have
 * no surface size that shows them exactly (one in five at 125%). Rounding
 * then showed the window a pixel larger than its image, and the compositor
 * filled that pixel from the buffer past the image (a white line under Word's
 * dialogs) or stretched the image. Take the exact size, or else the next
 * smaller one, which hides the window's last row or column instead.
 */
int wayland_surface_size_from_window(struct wayland_surface *surface, int window)
{
    double scale = surface->window.scale;
    int size = floor(window / scale) + 1;

    if (window <= 0) return 0;
    while (size > 1 && (int)round(size * scale) > window) size--;
    return size;
}

/* The window pixels a surface of the size above shows. */
int wayland_surface_device_size(struct wayland_surface *surface, int window)
{
    if (window <= 0) return window;
    return min(window, (int)round(wayland_surface_size_from_window(surface, window) * surface->window.scale));
}

/**********************************************************************
 *          wayland_surface_coords_to_window
 *
 * Converts the surface-local coordinates to window (logical) coordinates.
 */
void wayland_surface_coords_to_window(struct wayland_surface *surface,
                                      double surface_x, double surface_y,
                                      int *window_x, int *window_y)
{
    *window_x = round(surface_x * surface->window.scale);
    *window_y = round(surface_y * surface->window.scale);
}

static struct wayland_client_surface *impl_from_client_surface(struct client_surface *client)
{
    return CONTAINING_RECORD(client, struct wayland_client_surface, client);
}

static void foreign_activation_frame_done(void *private, struct wl_callback *callback,
                                          uint32_t callback_data)
{
    struct wayland_client_surface *client = private;
    struct wayland_win_data *data;

    if (client->foreign_activation_frame_callback != callback) return;
    wl_callback_destroy(callback);
    client->foreign_activation_frame_callback = NULL;

    if ((data = wayland_win_data_get(client->client.hwnd)))
    {
        if (data->wayland_surface && data->wayland_surface->foreign_activation_pending)
        {
            data->wayland_surface->foreign_activation_pending = FALSE;
            wayland_request_surface_activation(data->wayland_surface);
        }
        wayland_win_data_release(data);
    }
}

static const struct wl_callback_listener foreign_activation_frame_listener =
{
    foreign_activation_frame_done,
};

static void wayland_client_surface_schedule_activation(struct wayland_client_surface *client)
{
    if (client->foreign_activation_frame_callback) return;
    if (!(client->foreign_activation_frame_callback = wl_surface_frame(client->wl_surface))) return;
    wl_callback_add_listener(client->foreign_activation_frame_callback,
                             &foreign_activation_frame_listener, client);
}

static void wayland_client_surface_destroy(struct client_surface *client)
{
    struct wayland_client_surface *surface = impl_from_client_surface(client);

    TRACE("%s\n", debugstr_client_surface(client));

    if (surface->wp_viewport)
        wp_viewport_destroy(surface->wp_viewport);
    if (surface->foreign_activation_frame_callback)
        wl_callback_destroy(surface->foreign_activation_frame_callback);
    if (surface->wl_subsurface)
        wl_subsurface_destroy(surface->wl_subsurface);
    if (surface->wl_surface)
        wl_surface_destroy(surface->wl_surface);
}

static void wayland_client_surface_detach(struct client_surface *client)
{
    struct wayland_client_surface *surface = impl_from_client_surface(client);
    struct wayland_win_data *data;

    if ((data = wayland_win_data_get(client->hwnd)))
    {
        if (data->client_surface == surface) data->client_surface = NULL;
        wayland_client_surface_attach(surface, NULL);
        wayland_win_data_release(data);
    }
}

static void wayland_client_surface_attach_rect(struct wayland_client_surface *client, HWND toplevel,
                                               const RECT *rect);

static void wayland_client_surface_update(struct client_surface *client)
{
    struct wayland_client_surface *surface = impl_from_client_surface(client);
    HWND hwnd = client->hwnd, toplevel = NtUserGetAncestor(hwnd, GA_ROOT);
    struct wayland_win_data *data;
    BOOL visible = toplevel && NtUserIsWindowVisible(hwnd);
    RECT client_rect, toplevel_rect;
    UINT width, height;

    /* This runs on every present, possibly while another thread holds the
     * win32u user lock and waits for the win_data lock, so query the window
     * geometry before taking the win_data lock. */
    NtUserGetClientRect(hwnd, &client_rect, NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI));
    toplevel_rect = client_rect;
    if (toplevel)
        NtUserMapWindowPoints(hwnd, toplevel, (POINT *)&toplevel_rect, 2, NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI));

    if (!(data = wayland_win_data_get(hwnd))) return;

    /* A Vulkan present reports the size of the image it is about to commit. */
    surface->presenting = client_surface_get_present_size(client, &width, &height);
    if (surface->presenting)
    {
        surface->in_present = TRUE;
        surface->previous_width = surface->present_width;
        surface->previous_height = surface->present_height;
        surface->present_width = width;
        surface->present_height = height;
    }
    if (visible && data->client_surface == surface)
    {
        wayland_client_surface_attach_rect(surface, toplevel, &toplevel_rect);
        if (!surface->toplevel && data->wayland_surface)
            wayland_client_surface_attach_rect(surface, hwnd, &client_rect);
    }
    else
        wayland_client_surface_attach(surface, NULL);
    surface->presenting = FALSE;

    wayland_win_data_release(data);

    if (toplevel) wayland_restack_client_surfaces(toplevel);
}

static void wayland_client_surface_present(struct client_surface *client, HDC hdc)
{
    struct wayland_client_surface *surface = impl_from_client_surface(client);
    HWND hwnd = client->hwnd, toplevel = NtUserGetAncestor(hwnd, GA_ROOT);
    struct wayland_win_data *data;

    if ((data = wayland_win_data_get(hwnd)))
    {
        surface->in_present = FALSE;
        wayland_win_data_release(data);
    }
    else surface->in_present = FALSE;

    ensure_window_surface_contents(toplevel);
    set_client_surface(hwnd, surface);
    if (hwnd != toplevel) ensure_window_surface_contents(hwnd);
    if (hwnd != toplevel && (data = wayland_win_data_get(hwnd)))
    {
        if (data->wayland_surface)
        {
            wayland_surface_update_foreign_parent(data->wayland_surface);
            if (data->wayland_surface->foreign_activation_pending)
                wayland_client_surface_schedule_activation(surface);
        }
        wayland_win_data_release(data);
    }
}

static const struct client_surface_funcs wayland_client_surface_funcs =
{
    .destroy = wayland_client_surface_destroy,
    .detach = wayland_client_surface_detach,
    .update = wayland_client_surface_update,
    .present = wayland_client_surface_present,
};

struct wayland_client_surface *wayland_client_surface_create(HWND hwnd, int format, BOOL raw)
{
    struct wayland_client_surface *client;
    struct wl_region *empty_region;

    if ((client = (struct wayland_client_surface *)get_unused_client_surface(hwnd, format, raw))) return client;
    if (!(client = reusable_client_surface_create(sizeof(*client), &wayland_client_surface_funcs,
                                                  hwnd, format, raw))) return NULL;
    client->client.host_scaled = TRUE;

    client->wl_surface =
        wl_compositor_create_surface(process_wayland.wl_compositor);
    if (!client->wl_surface)
    {
        ERR("Failed to create client wl_surface\n");
        goto err;
    }
    wl_surface_set_user_data(client->wl_surface, hwnd);

    /* Let parent handle all pointer events. */
    empty_region = wl_compositor_create_region(process_wayland.wl_compositor);
    if (!empty_region)
    {
        ERR("Failed to create wl_region\n");
        goto err;
    }
    wl_surface_set_input_region(client->wl_surface, empty_region);
    wl_region_destroy(empty_region);

    client->wp_viewport =
        wp_viewporter_get_viewport(process_wayland.wp_viewporter,
                                    client->wl_surface);
    if (!client->wp_viewport)
    {
        ERR("Failed to create client wp_viewport\n");
        goto err;
    }

    return client;

err:
    client_surface_release(&client->client);
    return NULL;
}

/* Stack the client subsurfaces of a toplevel in window z-order. Each of them
 * is placed right above the parent surface when reconfigured, so without this
 * the last reconfigured child ends up below its siblings, and an opaque
 * sibling that Windows paints underneath can hide it completely. */
static HWND *build_hwnd_list(HWND parent, BOOL children, ULONG *count)
{
    HWND *list;
    NTSTATUS status;

    *count = 128;
    for (;;)
    {
        if (!(list = malloc(*count * sizeof(*list)))) return NULL;
        status = NtUserBuildHwndList(0, parent, children, children, 0, *count, list, count);
        if (!status) break;
        free(list);
        if (status != STATUS_BUFFER_TOO_SMALL) return NULL;
    }
    /* the list ends with HWND_BOTTOM */
    (*count)--;
    return list;
}

enum frame_strip
{
    FRAME_STRIP_NONE,
    FRAME_STRIP_RIGHT,
    FRAME_STRIP_BOTTOM,
};

/* GDI paints child windows into the window surface of their toplevel, below
 * all the client surfaces, while Windows shows a child above the client
 * surfaces painted before it. An overlay subsurface shows a copy of the
 * window surface pixels of such a child at its place in painting order, or
 * of a strip of the toplevel's frame, see wayland_frame_strip_place(). */
struct wayland_overlay
{
    struct wl_list link;
    HWND hwnd;
    enum frame_strip frame_strip;
    RECT rect; /* in window surface coordinates of the toplevel */
    RECT band; /* for a frame strip, the part of rect that shows the frame */
    struct wl_surface *wl_surface;
    struct wl_subsurface *wl_subsurface;
    struct wp_viewport *wp_viewport;
    struct wayland_shm_buffer *buffers[2];
    BOOL needs_contents;
    BOOL used;
    BOOL hidden;
};

static void overlay_buffer_release(void *data, struct wl_buffer *buffer)
{
    struct wayland_shm_buffer *shm_buffer = data;
    TRACE("shm_buffer=%p\n", shm_buffer);
    shm_buffer->busy = FALSE;
    wayland_shm_buffer_unref(shm_buffer);
}

static const struct wl_buffer_listener overlay_buffer_listener =
{
    overlay_buffer_release
};

static void wayland_overlay_destroy(struct wayland_overlay *overlay)
{
    UINT i;

    TRACE("hwnd=%p\n", overlay->hwnd);

    wl_list_remove(&overlay->link);
    for (i = 0; i < ARRAY_SIZE(overlay->buffers); i++)
        if (overlay->buffers[i]) wayland_shm_buffer_unref(overlay->buffers[i]);
    if (overlay->wp_viewport) wp_viewport_destroy(overlay->wp_viewport);
    if (overlay->wl_subsurface) wl_subsurface_destroy(overlay->wl_subsurface);
    if (overlay->wl_surface) wl_surface_destroy(overlay->wl_surface);
    free(overlay);
}

static struct wayland_overlay *wayland_overlay_create(struct wayland_win_data *toplevel_data, HWND hwnd)
{
    struct wayland_surface *surface = toplevel_data->wayland_surface;
    struct wayland_overlay *overlay;
    struct wl_region *empty_region;

    if (!(overlay = calloc(1, sizeof(*overlay)))) return NULL;
    wl_list_insert(&toplevel_data->overlays, &overlay->link);
    overlay->hwnd = hwnd;

    if (!(overlay->wl_surface = wl_compositor_create_surface(process_wayland.wl_compositor)))
        goto err;
    wl_surface_set_user_data(overlay->wl_surface, hwnd);

    /* Let the toplevel handle all pointer events. */
    if (!(empty_region = wl_compositor_create_region(process_wayland.wl_compositor)))
        goto err;
    wl_surface_set_input_region(overlay->wl_surface, empty_region);
    wl_region_destroy(empty_region);

    if (!(overlay->wp_viewport = wp_viewporter_get_viewport(process_wayland.wp_viewporter,
                                                            overlay->wl_surface)))
        goto err;
    if (!(overlay->wl_subsurface = wl_subcompositor_get_subsurface(process_wayland.wl_subcompositor,
                                                                   overlay->wl_surface,
                                                                   surface->wl_surface)))
        goto err;

    TRACE("hwnd=%p\n", hwnd);
    return overlay;

err:
    ERR("Failed to create overlay for hwnd=%p\n", hwnd);
    wayland_overlay_destroy(overlay);
    return NULL;
}

static void wayland_overlay_set_rect(struct wayland_overlay *overlay, struct wayland_surface *surface,
                                     const RECT *rect)
{
    int x, y, width, height;
    RECT shown;

    if (memcmp(&overlay->rect, rect, sizeof(*rect)))
    {
        overlay->rect = *rect;
        overlay->needs_contents = TRUE;
    }

    /* placed like the client surfaces it covers */
    wayland_surface_get_shown(surface, &shown);
    x = surface_edge_from_window(surface, rect->left - shown.left);
    y = surface_edge_from_window(surface, rect->top - shown.top);
    width = surface_extent_from_window(surface, x, rect->right - shown.left);
    height = surface_extent_from_window(surface, y, rect->bottom - shown.top);

    TRACE("hwnd=%p rect=%s subsurface=%d,%d+%dx%d\n", overlay->hwnd, wine_dbgstr_rect(rect),
          x, y, width, height);

    wl_subsurface_set_position(overlay->wl_subsurface, x, y);
    wp_viewport_set_destination(overlay->wp_viewport, max(1, width), max(1, height));
}

static void wayland_overlay_update(struct wayland_overlay *overlay, struct wayland_shm_buffer *contents)
{
    static const int bpp = WINEWAYLAND_BYTES_PER_PIXEL;
    int width = overlay->rect.right - overlay->rect.left;
    int height = overlay->rect.bottom - overlay->rect.top;
    RECT contents_rect = {0, 0, contents->width, contents->height}, rect;
    /* a frame strip is transparent outside the frame */
    enum wl_shm_format format = overlay->frame_strip ? WL_SHM_FORMAT_ARGB8888 : contents->format;
    struct wayland_shm_buffer *buffer = NULL;
    UINT i;
    int x, y;

    for (i = 0; i < ARRAY_SIZE(overlay->buffers); i++)
    {
        if (!(buffer = overlay->buffers[i])) continue;
        if (!buffer->busy && buffer->width == width && buffer->height == height &&
            buffer->format == format)
            break;
    }
    if (i == ARRAY_SIZE(overlay->buffers))
    {
        /* replace a free buffer of the wrong size, or the first one if both
         * are busy, the compositor keeps a reference until it releases it */
        for (i = 0; i < ARRAY_SIZE(overlay->buffers); i++)
            if (!overlay->buffers[i] || !overlay->buffers[i]->busy) break;
        if (i == ARRAY_SIZE(overlay->buffers)) i = 0;
        if (overlay->buffers[i]) wayland_shm_buffer_unref(overlay->buffers[i]);
        if (!(buffer = overlay->buffers[i] = wayland_shm_buffer_create(width, height, format)))
            return;
        wl_buffer_add_listener(buffer->wl_buffer, &overlay_buffer_listener, buffer);
    }

    if (overlay->frame_strip)
    {
        memset(buffer->map_data, 0, width * height * bpp);
        if (intersect_rect(&rect, &overlay->band, &contents_rect))
        {
            for (y = rect.top; y < rect.bottom; y++)
            {
                const UINT32 *src = (const UINT32 *)contents->map_data + y * contents->width;
                UINT32 *dst = (UINT32 *)buffer->map_data + (y - overlay->rect.top) * width - overlay->rect.left;

                for (x = rect.left; x < rect.right; x++) dst[x] = src[x] | 0xff000000;
            }
        }
    }
    else if (intersect_rect(&rect, &overlay->rect, &contents_rect))
    {
        for (y = rect.top; y < rect.bottom; y++)
        {
            memcpy((char *)buffer->map_data + ((y - overlay->rect.top) * width + rect.left - overlay->rect.left) * bpp,
                   (const char *)contents->map_data + (y * contents->width + rect.left) * bpp,
                   (rect.right - rect.left) * bpp);
        }
    }

    buffer->busy = TRUE;
    wayland_shm_buffer_ref(buffer);
    wl_surface_attach(overlay->wl_surface, buffer->wl_buffer, 0, 0);
    wl_surface_damage_buffer(overlay->wl_surface, 0, 0, width, height);
    wl_surface_commit(overlay->wl_surface);
    overlay->needs_contents = FALSE;
    overlay->hidden = FALSE;
}

/**********************************************************************
 *          wayland_frame_strip_place
 *
 * A client surface is placed and sized in whole surface pixels, which reach
 * the edge of the client area exactly only for some sizes: at 125%, a size
 * that leaves 2 device pixels over a multiple of 5 does not exist. The
 * surface then covers a device pixel more (see surface_extent_from_window()),
 * which on the right and at the bottom of the client area is the window's
 * frame: Office's one-pixel border showed the document view or the status
 * bar instead at one window width or height in five. Windows clips children
 * to the client area; show the frame there above the client surfaces, with
 * the frame's own pixels.
 */
static void wayland_frame_strip_place(struct wayland_overlay *overlay, struct wayland_surface *surface)
{
    struct wayland_window_config *window = &surface->window;
    double scale = window->scale;
    int x, y, width, height;
    RECT shown, band, rect;

    /* the part of the window the toplevel shows */
    wayland_surface_get_shown(surface, &shown);
    shown.right = shown.left + wayland_surface_device_size(surface, shown.right - shown.left);
    shown.bottom = shown.top + wayland_surface_device_size(surface, shown.bottom - shown.top);
    /* A client surface covers at most the pixel a step of the scale skips.
     * The strip is no wider either: while a window is maximized, its new
     * rectangle may come before its new client area. */
    band = shown;
    if (IsRectEmpty(&window->client_rect)) SetRectEmpty(&band);
    else if (overlay->frame_strip == FRAME_STRIP_RIGHT)
    {
        band.left = max(band.left, (int)(window->client_rect.right - window->rect.left));
        band.right = min(band.right, band.left + (int)ceil(scale));
    }
    else
    {
        band.top = max(band.top, (int)(window->client_rect.bottom - window->rect.top));
        band.bottom = min(band.bottom, band.top + (int)ceil(scale));
    }

    if (band.left >= band.right || band.top >= band.bottom)
    {
        SetRectEmpty(&overlay->rect);
        SetRectEmpty(&overlay->band);
        if (!overlay->hidden)
        {
            wl_surface_attach(overlay->wl_surface, NULL, 0, 0);
            wl_surface_commit(overlay->wl_surface);
            overlay->hidden = TRUE;
        }
        return;
    }

    /* Where the frame is no position the compositor shows exactly (one in
     * five at 125%), the strip starts a pixel or two before and ends past
     * it, and is transparent there. */
    x = surface_edge_from_window(surface, band.left - shown.left);
    y = surface_edge_from_window(surface, band.top - shown.top);
    width = surface_extent_from_window(surface, x, band.right - shown.left);
    height = surface_extent_from_window(surface, y, band.bottom - shown.top);
    rect.left = shown.left + (int)round(x * scale);
    rect.top = shown.top + (int)round(y * scale);
    rect.right = rect.left + (int)round(width * scale);
    rect.bottom = rect.top + (int)round(height * scale);
    if (EqualRect(&overlay->rect, &rect) && EqualRect(&overlay->band, &band)) return;

    TRACE("strip %u band %s rect %s subsurface=%d,%d+%dx%d\n", overlay->frame_strip,
          wine_dbgstr_rect(&band), wine_dbgstr_rect(&rect), x, y, width, height);
    overlay->rect = rect;
    overlay->band = band;
    overlay->needs_contents = TRUE;
    wl_subsurface_set_position(overlay->wl_subsurface, x, y);
    wp_viewport_set_destination(overlay->wp_viewport, max(1, width), max(1, height));
}

/**********************************************************************
 *          wayland_update_overlays
 *
 * Copies the new window surface contents of a toplevel into the overlays
 * that need them. Must be called before committing the toplevel surface.
 */
void wayland_update_overlays(struct wayland_win_data *data, struct wayland_shm_buffer *contents,
                             HRGN damage_region)
{
    struct wayland_overlay *overlay;

    wl_list_for_each(overlay, &data->overlays, link)
    {
        /* the frame moves with the window's size, which this commit applies */
        if (overlay->frame_strip && data->wayland_surface)
            wayland_frame_strip_place(overlay, data->wayland_surface);
        if (IsRectEmpty(&overlay->rect)) continue;
        if (overlay->needs_contents || (damage_region && NtGdiRectInRegion(damage_region, &overlay->rect)))
            wayland_overlay_update(overlay, contents);
    }
}

/* A popup owned by a window of another process, such as the pane or a
 * dropdown of a web view hosted in an Office window, cannot be a subsurface
 * of its owner's surface in its own process: that surface belongs to another
 * Wayland client. The popup's process shares its pixels with the owner's
 * process instead, which shows them in a subsurface of the toplevel. */
struct wayland_foreign_popup
{
    struct wl_list link;
    HWND hwnd;
    HANDLE section;
    struct wayland_foreign_popup_shared *shared;
    LONG serial;
    RECT rect;   /* in window surface coordinates of the toplevel */
    RECT screen; /* the popup's window rectangle */
    struct wl_surface *wl_surface;
    struct wl_subsurface *wl_subsurface;
    struct wp_viewport *wp_viewport;
    struct wayland_shm_buffer *buffers[2];
};

static void wayland_foreign_popup_destroy(struct wayland_foreign_popup *popup)
{
    UINT i;

    TRACE("hwnd=%p\n", popup->hwnd);

    wl_list_remove(&popup->link);
    for (i = 0; i < ARRAY_SIZE(popup->buffers); i++)
        if (popup->buffers[i]) wayland_shm_buffer_unref(popup->buffers[i]);
    if (popup->wp_viewport) wp_viewport_destroy(popup->wp_viewport);
    if (popup->wl_subsurface) wl_subsurface_destroy(popup->wl_subsurface);
    if (popup->wl_surface) wl_surface_destroy(popup->wl_surface);
    if (popup->shared) NtUnmapViewOfSection(GetCurrentProcess(), popup->shared);
    if (popup->section) NtClose(popup->section);
    free(popup);
}

static struct wayland_foreign_popup *wayland_foreign_popup_create(struct wayland_win_data *toplevel_data, HWND hwnd)
{
    struct wayland_surface *surface = toplevel_data->wayland_surface;
    struct wayland_foreign_popup *popup;

    if (!(popup = calloc(1, sizeof(*popup)))) return NULL;
    wl_list_insert(&toplevel_data->foreign_popups, &popup->link);
    popup->hwnd = hwnd;

    /* Pointer input on it goes to the popup, found by its position. */
    if (!(popup->wl_surface = wl_compositor_create_surface(process_wayland.wl_compositor)))
        goto err;
    wl_surface_set_user_data(popup->wl_surface, hwnd);
    if (!(popup->wp_viewport = wp_viewporter_get_viewport(process_wayland.wp_viewporter, popup->wl_surface)))
        goto err;
    if (!(popup->wl_subsurface = wl_subcompositor_get_subsurface(process_wayland.wl_subcompositor,
                                                                 popup->wl_surface, surface->wl_surface)))
        goto err;
    /* new frames show without waiting for a commit of the toplevel */
    wl_subsurface_set_desync(popup->wl_subsurface);

    TRACE("hwnd=%p\n", hwnd);
    return popup;

err:
    ERR("Failed to create foreign popup surface for hwnd=%p\n", hwnd);
    wayland_foreign_popup_destroy(popup);
    return NULL;
}

static struct wayland_foreign_popup *wayland_find_foreign_popup(struct wayland_win_data *data, HWND hwnd)
{
    struct wayland_foreign_popup *popup;

    wl_list_for_each(popup, &data->foreign_popups, link)
        if (popup->hwnd == hwnd) return popup;
    return NULL;
}

static void foreign_popup_buffer_release(void *data, struct wl_buffer *buffer)
{
    struct wayland_shm_buffer *shm_buffer = data;
    shm_buffer->busy = FALSE;
    wayland_shm_buffer_unref(shm_buffer);
}

static const struct wl_buffer_listener foreign_popup_buffer_listener =
{
    foreign_popup_buffer_release
};

static void wayland_foreign_popup_attach(struct wayland_foreign_popup *popup)
{
    static const int bpp = WINEWAYLAND_BYTES_PER_PIXEL;
    const struct wayland_foreign_popup_shared *shared = popup->shared;
    int width = shared->width, height = shared->height;
    struct wayland_shm_buffer *buffer = NULL;
    UINT i;

    for (i = 0; i < ARRAY_SIZE(popup->buffers); i++)
    {
        if (!(buffer = popup->buffers[i])) continue;
        if (!buffer->busy && buffer->width == width && buffer->height == height &&
            buffer->format == shared->format)
            break;
    }
    if (i == ARRAY_SIZE(popup->buffers))
    {
        for (i = 0; i < ARRAY_SIZE(popup->buffers); i++)
            if (!popup->buffers[i] || !popup->buffers[i]->busy) break;
        if (i == ARRAY_SIZE(popup->buffers)) i = 0;
        if (popup->buffers[i]) wayland_shm_buffer_unref(popup->buffers[i]);
        if (!(buffer = popup->buffers[i] = wayland_shm_buffer_create(width, height, shared->format)))
            return;
        wl_buffer_add_listener(buffer->wl_buffer, &foreign_popup_buffer_listener, buffer);
    }

    memcpy(buffer->map_data, (const char *)shared + WAYLAND_FOREIGN_POPUP_PIXELS, width * height * bpp);
    buffer->busy = TRUE;
    wayland_shm_buffer_ref(buffer);
    wl_surface_attach(popup->wl_surface, buffer->wl_buffer, 0, 0);
    wl_surface_damage_buffer(popup->wl_surface, 0, 0, width, height);
    wl_surface_commit(popup->wl_surface);
}

/**********************************************************************
 *          wayland_foreign_popup_update
 *
 * Shows the latest pixels and position of a popup of another process that
 * this toplevel owns, or hides it when section is 0.
 */
void wayland_foreign_popup_update(HWND toplevel, HWND popup_hwnd, HANDLE section)
{
    UINT dpi = NtUserGetWinMonitorDpi(toplevel, MDT_RAW_DPI);
    struct wayland_foreign_popup *popup;
    struct wayland_win_data *data;
    RECT screen, toplevel_rect, rect, shown;
    BOOL visible, moved = FALSE;
    SIZE_T view_size = 0;
    int x, y, width, height;

    /* query the window geometry before taking the win_data lock */
    visible = section && NtUserIsWindowVisible(popup_hwnd) &&
              NtUserGetWindowRect(popup_hwnd, &screen, dpi) &&
              NtUserGetWindowRect(toplevel, &toplevel_rect, dpi);

    if (!(data = wayland_win_data_get(toplevel)))
    {
        if (section) NtClose(section);
        return;
    }
    popup = wayland_find_foreign_popup(data, popup_hwnd);
    if (popup && section != popup->section && popup->section)
    {
        NtUnmapViewOfSection(GetCurrentProcess(), popup->shared);
        NtClose(popup->section);
        popup->shared = NULL;
        popup->section = 0;
    }
    if (!visible || !data->wayland_surface)
    {
        if (popup) wayland_foreign_popup_destroy(popup);
        else if (section) NtClose(section);
        wayland_win_data_release(data);
        return;
    }
    if (!popup && !(popup = wayland_foreign_popup_create(data, popup_hwnd)))
    {
        NtClose(section);
        wayland_win_data_release(data);
        return;
    }
    if (!popup->section)
    {
        popup->section = section;
        if (NtMapViewOfSection(section, GetCurrentProcess(), (void **)&popup->shared, 0, 0, NULL, &view_size,
                               ViewShare, 0, PAGE_READONLY) ||
            popup->shared->magic != WAYLAND_FOREIGN_POPUP_MAGIC ||
            view_size < WAYLAND_FOREIGN_POPUP_PIXELS + (SIZE_T)popup->shared->width * popup->shared->height *
                        WINEWAYLAND_BYTES_PER_PIXEL)
        {
            WARN("invalid section %p for popup %p\n", section, popup_hwnd);
            wayland_foreign_popup_destroy(popup);
            wayland_win_data_release(data);
            return;
        }
        popup->serial = popup->shared->serial - 1;
    }

    rect = screen;
    OffsetRect(&rect, -toplevel_rect.left, -toplevel_rect.top);
    if (memcmp(&popup->rect, &rect, sizeof(rect)) || !popup->wl_subsurface)
    {
        moved = TRUE;
        popup->rect = rect;
        wayland_surface_get_shown(data->wayland_surface, &shown);
        wayland_surface_coords_from_window(data->wayland_surface, rect.left - shown.left, rect.top - shown.top,
                                           &x, &y);
        wayland_surface_coords_from_window(data->wayland_surface, rect.right - rect.left, rect.bottom - rect.top,
                                           &width, &height);
        wl_subsurface_set_position(popup->wl_subsurface, x, y);
        wp_viewport_set_destination(popup->wp_viewport, max(1, width), max(1, height));
    }
    popup->screen = screen;

    if (popup->serial != popup->shared->serial)
    {
        /* the window surface's buffer may be larger than the window */
        width = min(rect.right - rect.left, popup->shared->width);
        height = min(rect.bottom - rect.top, popup->shared->height);
        wp_viewport_set_source(popup->wp_viewport, 0, 0, wl_fixed_from_int(max(1, width)),
                               wl_fixed_from_int(max(1, height)));
        popup->serial = popup->shared->serial;
        wayland_foreign_popup_attach(popup);
        wl_display_flush(process_wayland.wl_display);
    }
    TRACE("popup %p rect %s moved %d\n", popup_hwnd, wine_dbgstr_rect(&rect), moved);

    if (moved) data->restack_pending = TRUE;
    wayland_win_data_release(data);
    /* a position applies with the next commit of the toplevel */
    if (moved) wayland_restack_client_surfaces(toplevel);
}

/**********************************************************************
 *          wayland_foreign_popup_to_screen
 *
 * Maps a position on the surface of a foreign popup to the screen.
 */
BOOL wayland_foreign_popup_to_screen(HWND hwnd, double sx, double sy, POINT *point)
{
    HWND toplevel = NtUserGetWindowRelative(hwnd, GW_OWNER);
    struct wayland_foreign_popup *popup;
    struct wayland_win_data *data;
    BOOL ret = FALSE;
    int x, y;

    if (!toplevel || !(toplevel = NtUserGetAncestor(toplevel, GA_ROOT))) return FALSE;
    if (!(data = wayland_win_data_get(toplevel))) return FALSE;
    if (data->wayland_surface && (popup = wayland_find_foreign_popup(data, hwnd)))
    {
        wayland_surface_coords_to_window(data->wayland_surface, sx, sy, &x, &y);
        point->x = min(popup->screen.left + x, popup->screen.right - 1);
        point->y = min(popup->screen.top + y, popup->screen.bottom - 1);
        ret = TRUE;
    }
    wayland_win_data_release(data);
    return ret;
}

/**********************************************************************
 *          wayland_destroy_overlays
 */
void wayland_destroy_overlays(struct wayland_win_data *data)
{
    struct wayland_foreign_popup *popup, *next_popup;
    struct wayland_overlay *overlay, *next;

    wl_list_for_each_safe(overlay, next, &data->overlays, link)
        wayland_overlay_destroy(overlay);
    /* they are subsurfaces of the toplevel's surface as well */
    wl_list_for_each_safe(popup, next_popup, &data->foreign_popups, link)
        wayland_foreign_popup_destroy(popup);
}

static struct wayland_overlay *wayland_find_overlay(struct wayland_win_data *data, HWND hwnd)
{
    struct wayland_overlay *overlay;

    wl_list_for_each(overlay, &data->overlays, link)
        if (overlay->hwnd == hwnd && !overlay->frame_strip) return overlay;
    return NULL;
}

static struct wayland_overlay *wayland_find_frame_strip(struct wayland_win_data *data, enum frame_strip strip)
{
    struct wayland_overlay *overlay;

    wl_list_for_each(overlay, &data->overlays, link)
        if (overlay->frame_strip == strip) return overlay;
    return NULL;
}

struct restack_rects
{
    RECT window; /* visible part of the window, in toplevel client coordinates */
    RECT client; /* visible part of its client area */
    BOOL opaque; /* the window is visible and hides what is painted before it */
};

static void get_restack_rects(HWND hwnd, HWND toplevel, UINT dpi, struct restack_rects *rects)
{
    BOOL transparent = FALSE;
    HWND parent = hwnd;
    RECT rect;

    memset(rects, 0, sizeof(*rects));
    if (!NtUserIsWindowVisible(hwnd)) return;

    NtUserGetWindowRect(hwnd, &rects->window, dpi);
    NtUserMapWindowPoints(0, toplevel, (POINT *)&rects->window, 2, dpi);
    while (parent != toplevel)
    {
        /* a transparent window and its children are not clipped out of
         * their parent, which paints over them */
        if (NtUserGetWindowLongW(parent, GWL_EXSTYLE) & WS_EX_TRANSPARENT) transparent = TRUE;
        if (!(parent = NtUserGetAncestor(parent, GA_PARENT))) break;
        NtUserGetClientRect(parent, &rect, dpi);
        NtUserMapWindowPoints(parent, toplevel, (POINT *)&rect, 2, dpi);
        if (!intersect_rect(&rects->window, &rects->window, &rect)) return;
    }

    NtUserGetClientRect(hwnd, &rect, dpi);
    NtUserMapWindowPoints(hwnd, toplevel, (POINT *)&rect, 2, dpi);
    intersect_rect(&rects->client, &rect, &rects->window);
    rects->opaque = !transparent;
}

static BOOL rect_contains(const RECT *outer, const RECT *inner)
{
    return inner->left >= outer->left && inner->top >= outer->top &&
           inner->right <= outer->right && inner->bottom <= outer->bottom;
}

/**********************************************************************
 *          wayland_restack_client_surfaces
 *
 * Stacks the client surfaces of a toplevel in painting order, with overlays
 * for the child windows painted above them and its owned popups on top.
 * Walking the window tree takes the win32u user lock, which may be held
 * while waiting for the win_data lock, so this must be called without
 * holding the win_data lock.
 */
void wayland_restack_client_surfaces(HWND toplevel)
{
    HWND *list, *popups = NULL, *stack = NULL, *order;
    struct wayland_client_surface *client;
    struct wayland_win_data *toplevel_data, *data;
    struct wayland_surface *surface, *popup, *child;
    struct wayland_overlay *overlay, *next;
    struct wayland_foreign_popup *foreign;
    struct restack_rects *rects = NULL;
    RECT *covered = NULL, toplevel_client, bounds, overlaid, rect;
    struct wl_surface *below;
    ULONG count, popup_count;
    UINT i, j, depth = 0, done = 0, covered_count = 0, dpi;

    if (!(toplevel_data = wayland_win_data_get(toplevel))) return;
    if (!toplevel_data->restack_pending)
    {
        wayland_win_data_release(toplevel_data);
        return;
    }
    wayland_win_data_release(toplevel_data);

    if (!(list = build_hwnd_list(toplevel, TRUE, &count))) return;

    /* The list is in pre-order with siblings from the top. Reversing its
     * post-order gives the painting order. */
    if (!(stack = malloc(2 * (count + 1) * sizeof(*stack)))) goto done;
    order = stack + count + 1;
    for (i = 0; i < count; i++)
    {
        HWND parent = NtUserGetAncestor(list[i], GA_PARENT);

        while (depth && stack[depth - 1] != parent) order[done++] = stack[--depth];
        stack[depth++] = list[i];
    }
    while (depth) order[done++] = stack[--depth];

    if (!(rects = malloc((done + 1) * sizeof(*rects)))) goto done;
    if (!(covered = malloc((done + 1) * sizeof(*covered)))) goto done;
    dpi = NtUserGetWinMonitorDpi(toplevel, MDT_RAW_DPI);
    for (i = 0; i < done; i++) get_restack_rects(order[i], toplevel, dpi, &rects[i]);
    NtUserGetClientRect(toplevel, &toplevel_client, dpi);

    /* top level windows are listed from the top */
    if (!(popups = build_hwnd_list(0, FALSE, &popup_count))) goto done;

    if (!(toplevel_data = wayland_win_data_get(toplevel))) goto done;
    toplevel_data->restack_pending = FALSE;
    if (!(surface = toplevel_data->wayland_surface))
    {
        wayland_destroy_overlays(toplevel_data);
        wayland_win_data_release(toplevel_data);
        goto done;
    }

    wl_list_for_each(overlay, &toplevel_data->overlays, link) overlay->used = FALSE;
    SetRect(&bounds, 0, 0, surface->window.rect.right - surface->window.rect.left,
            surface->window.rect.bottom - surface->window.rect.top);
    SetRect(&overlaid, 0, 0, 0, 0);

    below = surface->wl_surface;
    if ((client = toplevel_data->client_surface) && client->toplevel == toplevel && client->wl_subsurface)
    {
        below = client->wl_surface;
        covered[covered_count++] = toplevel_client;
    }

    for (i = done; i--;)
    {
        if (!(data = wayland_win_data_get_nolock(order[i]))) continue;
        TRACE("restack %p parent %p client %d surface %d opaque %d window %s\n", order[i],
              NtUserGetAncestor(order[i], GA_PARENT), data->client_surface != NULL,
              data->wayland_surface != NULL, rects[i].opaque, wine_dbgstr_rect(&rects[i].window));
        if ((client = data->client_surface))
        {
            if (client->toplevel != toplevel || !client->wl_subsurface) continue;
            wl_subsurface_place_above(client->wl_subsurface, below);
            below = client->wl_surface;
            covered[covered_count++] = rects[i].client;
            SetRect(&overlaid, 0, 0, 0, 0);
            continue;
        }
        /* A child with a surface of its own, such as the layered strip
         * Office draws the shadow below its ribbon with, takes its place in
         * the painting order as well. Left where it was created, on top, it
         * covered the dialogs and callouts of its window. */
        if ((child = data->wayland_surface) && child != surface &&
            child->role == WAYLAND_SURFACE_ROLE_SUBSURFACE && child->wl_subsurface &&
            child->toplevel_hwnd == toplevel)
        {
            wl_subsurface_place_above(child->wl_subsurface, below);
            below = child->wl_surface;
            SetRect(&overlaid, 0, 0, 0, 0);
            continue;
        }

        /* only GDI windows painted over a client surface need an overlay */
        if (!rects[i].opaque || data->wayland_surface) continue;
        for (j = 0; j < covered_count; j++)
            if (intersect_rect(&rect, &rects[i].window, &covered[j])) break;
        if (j == covered_count) continue;
        /* the overlay of an enclosing window already shows it */
        if (rect_contains(&overlaid, &rects[i].window)) continue;

        rect = rects[i].window;
        rect.left += surface->window.client_rect.left - surface->window.rect.left;
        rect.right += surface->window.client_rect.left - surface->window.rect.left;
        rect.top += surface->window.client_rect.top - surface->window.rect.top;
        rect.bottom += surface->window.client_rect.top - surface->window.rect.top;
        if (!intersect_rect(&rect, &rect, &bounds)) continue;

        if (!(overlay = wayland_find_overlay(toplevel_data, order[i])) &&
            !(overlay = wayland_overlay_create(toplevel_data, order[i])))
            continue;
        wayland_overlay_set_rect(overlay, surface, &rect);
        overlay->used = TRUE;
        TRACE_(uistack)("overlay hwnd %p above GPU root %p rect %s\n", order[i], toplevel,
                       wine_dbgstr_rect(&rect));
        wl_subsurface_place_above(overlay->wl_subsurface, below);
        below = overlay->wl_surface;
        overlaid = rects[i].window;
    }

    /* the frame above the client surfaces, see wayland_frame_strip_place() */
    for (i = FRAME_STRIP_RIGHT; covered_count && i <= FRAME_STRIP_BOTTOM; i++)
    {
        if (!(overlay = wayland_find_frame_strip(toplevel_data, i)))
        {
            if (!(overlay = wayland_overlay_create(toplevel_data, toplevel))) continue;
            overlay->frame_strip = i;
            overlay->hidden = TRUE;
        }
        overlay->used = TRUE;
        wayland_frame_strip_place(overlay, surface);
        wl_subsurface_place_above(overlay->wl_subsurface, below);
        below = overlay->wl_surface;
    }

    wl_list_for_each_safe(overlay, next, &toplevel_data->overlays, link)
        if (!overlay->used) wayland_overlay_destroy(overlay);
    if (toplevel_data->window_contents)
        wayland_update_overlays(toplevel_data, toplevel_data->window_contents, NULL);

    /* owned popups are subsurfaces of the toplevel as well and must stay
     * above all of its client surfaces */
    for (i = popup_count; i--;)
    {
        if (!(data = wayland_win_data_get_nolock(popups[i])) || !(popup = data->wayland_surface)) continue;
        if (popup == surface || popup->role != WAYLAND_SURFACE_ROLE_SUBSURFACE) continue;
        if (popup->toplevel_hwnd != toplevel || !popup->wl_subsurface) continue;
        wl_subsurface_place_above(popup->wl_subsurface, below);
        below = popup->wl_surface;
    }
    /* popups of other processes too, which only this process can show */
    wl_list_for_each(foreign, &toplevel_data->foreign_popups, link)
    {
        wl_subsurface_place_above(foreign->wl_subsurface, below);
        below = foreign->wl_surface;
    }

    wl_surface_commit(surface->wl_surface);
    wayland_win_data_release(toplevel_data);

done:
    free(popups);
    free(covered);
    free(rects);
    free(stack);
    free(list);
}

static void wayland_client_surface_attach_rect(struct wayland_client_surface *client, HWND toplevel,
                                               const RECT *rect)
{
    struct wayland_win_data *toplevel_data;
    struct wayland_surface *surface;
    HWND hwnd = client->client.hwnd;
    BOOL attached = FALSE;
    RECT client_rect;

    if (!toplevel)
    {
        if (client->wl_subsurface)
        {
            TRACE_(uistack)("detach GPU hwnd %p from host %p\n", hwnd, client->toplevel);
            wl_subsurface_destroy(client->wl_subsurface);
            client->wl_subsurface = NULL;
        }

        client->toplevel = 0;
        client->positioned = FALSE;
        return;
    }

    if (!(toplevel_data = wayland_win_data_get_nolock(toplevel)) || !(surface = toplevel_data->wayland_surface))
    {
        wayland_client_surface_attach(client, NULL);
        return;
    }

    if (client->toplevel != toplevel)
    {
        TRACE_(uistack)("attach GPU hwnd %p from host %p to host %p\n", hwnd, client->toplevel, toplevel);
        wayland_client_surface_attach(client, NULL);

        client->wl_subsurface =
            wl_subcompositor_get_subsurface(process_wayland.wl_subcompositor,
                                            client->wl_surface,
                                            surface->wl_surface);
        if (!client->wl_subsurface)
        {
            ERR("Failed to create client wl_subsurface\n");
            return;
        }
        /* Present contents independently of the parent surface. */
        wl_subsurface_set_desync(client->wl_subsurface);

        client->toplevel = toplevel;
        client->positioned = FALSE;
        attached = TRUE;
    }

    if (rect) client_rect = *rect;
    else
    {
        NtUserGetClientRect(hwnd, &client_rect, NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI));
        NtUserMapWindowPoints(hwnd, toplevel, (POINT *)&client_rect, 2, NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI));
    }

    /* Every present comes here. Only a new or moved subsurface changes the
     * parent: restacking and committing it on each one rebuilt the window list
     * and copied the overlays at every frame of a blinking caret. */
    if (!wayland_surface_reconfigure_client(surface, client, &client_rect) && !attached) return;
    /* a new client surface starts on top; restack once the lock is released */
    toplevel_data->restack_pending = TRUE;
    /* Commit to apply subsurface positioning. */
    wl_surface_commit(surface->wl_surface);
}

void wayland_client_surface_attach(struct wayland_client_surface *client, HWND toplevel)
{
    wayland_client_surface_attach_rect(client, toplevel, NULL);
}

static void dummy_buffer_release(void *data, struct wl_buffer *buffer)
{
    struct wayland_shm_buffer *shm_buffer = data;
    TRACE("shm_buffer=%p\n", shm_buffer);
    wayland_shm_buffer_unref(shm_buffer);
}

static const struct wl_buffer_listener dummy_buffer_listener =
{
    dummy_buffer_release
};

/**********************************************************************
 *          wayland_surface_ensure_contents
 *
 * Ensure that the wayland surface has up-to-date contents, by committing
 * a dummy buffer if necessary.
 */
void wayland_surface_ensure_contents(struct wayland_surface *surface)
{
    struct wayland_shm_buffer *dummy_shm_buffer;
    HRGN damage;
    int width, height;
    BOOL needs_contents;
    RECT shown;

    /* Compare in the device pixels wayland_surface_attach_shm() records: for a
     * window size with no exact scale they are fewer than the window pixels,
     * and comparing window pixels replaced real contents with a transparent
     * buffer on every client surface present. */
    wayland_surface_get_shown(surface, &shown);
    width = wayland_surface_device_size(surface, shown.right - shown.left);
    height = wayland_surface_device_size(surface, shown.bottom - shown.top);
    needs_contents = surface->window.visible &&
                     (surface->content_width != width ||
                      surface->content_height != height);

    TRACE("surface=%p hwnd=%p needs_contents=%d\n",
          surface, surface->hwnd, needs_contents);

    if (!needs_contents) return;

    /* Create a transparent dummy buffer. */
    dummy_shm_buffer = wayland_shm_buffer_create(shown.left + width, shown.top + height, WL_SHM_FORMAT_ARGB8888);
    if (!dummy_shm_buffer)
    {
        ERR("Failed to create dummy buffer\n");
        return;
    }
    wl_buffer_add_listener(dummy_shm_buffer->wl_buffer, &dummy_buffer_listener,
                           dummy_shm_buffer);

    if (!(damage = NtGdiCreateRectRgn(0, 0, shown.left + width, shown.top + height)))
        WARN("Failed to create damage region for dummy buffer\n");

    if (wayland_surface_reconfigure(surface))
    {
        wayland_surface_attach_shm(surface, dummy_shm_buffer, damage);
        wl_surface_commit(surface->wl_surface);
    }
    else
    {
        wayland_shm_buffer_unref(dummy_shm_buffer);
    }

    if (damage) NtGdiDeleteObjectApp(damage);
}

/**********************************************************************
 *          wayland_surface_set_title
 */
void wayland_surface_set_title(struct wayland_surface *surface, LPCWSTR text)
{
    DWORD text_len;
    DWORD utf8_count;
    char *utf8 = NULL;

    assert(wayland_surface_is_toplevel(surface));

    TRACE("surface=%p hwnd=%p text='%s'\n",
          surface, surface->hwnd, wine_dbgstr_w(text));

    text_len = (lstrlenW(text) + 1) * sizeof(WCHAR);

    if (!RtlUnicodeToUTF8N(NULL, 0, &utf8_count, text, text_len) &&
        (utf8 = malloc(utf8_count)))
    {
        RtlUnicodeToUTF8N(utf8, utf8_count, &utf8_count, text, text_len);
        xdg_toplevel_set_title(surface->xdg_toplevel, utf8);
    }

    free(utf8);
}

/**********************************************************************
 *          wayland_surface_set_icon_buffer
 */
void wayland_surface_set_icon_buffer(struct wayland_surface *surface, UINT type, const ICONINFO *ii)
{
    struct wayland_shm_buffer *icon_buf;
    HDC hDC;

    if (!process_wayland.xdg_toplevel_icon_manager_v1) return;

    assert(ii);

    TRACE("surface=%p type=%x ii=%p\n", surface, type, ii);

    hDC = NtGdiCreateCompatibleDC(0);
    icon_buf = wayland_shm_buffer_from_color_bitmaps(hDC, ii->hbmColor, ii->hbmMask);
    NtGdiDeleteObjectApp(hDC);

    if (surface->big_icon_buffer && type == ICON_BIG)
    {
        wayland_shm_buffer_unref(surface->big_icon_buffer);
        surface->big_icon_buffer = NULL;
    }
    else if (surface->small_icon_buffer && type != ICON_BIG)
    {
        wayland_shm_buffer_unref(surface->small_icon_buffer);
        surface->small_icon_buffer = NULL;
    }

    if (icon_buf)
    {
        if (type == ICON_BIG) surface->big_icon_buffer = icon_buf;
        else surface->small_icon_buffer = icon_buf;
    }
}

/**********************************************************************
 *          wayland_surface_assign_icon
 */
void wayland_surface_assign_icon(struct wayland_surface *surface)
{
    if (!process_wayland.xdg_toplevel_icon_manager_v1) return;

    assert(wayland_surface_is_toplevel(surface));

    TRACE("surface=%p\n", surface);

    if (surface->xdg_toplevel_icon)
    {
        xdg_toplevel_icon_manager_v1_set_icon(process_wayland.xdg_toplevel_icon_manager_v1,
                                              surface->xdg_toplevel, NULL);
        xdg_toplevel_icon_v1_destroy(surface->xdg_toplevel_icon);
        surface->xdg_toplevel_icon = NULL;
    }

    if (surface->big_icon_buffer)
    {
        surface->xdg_toplevel_icon =
            xdg_toplevel_icon_manager_v1_create_icon(process_wayland.xdg_toplevel_icon_manager_v1);

        /* FIXME: what to do with scale ? */
        xdg_toplevel_icon_v1_add_buffer(surface->xdg_toplevel_icon,
                                        surface->big_icon_buffer->wl_buffer, 1);
        if (surface->small_icon_buffer)
        {
            xdg_toplevel_icon_v1_add_buffer(surface->xdg_toplevel_icon,
                                            surface->small_icon_buffer->wl_buffer, 1);
        }

        xdg_toplevel_icon_v1_set_name(surface->xdg_toplevel_icon, "");

        xdg_toplevel_icon_manager_v1_set_icon(process_wayland.xdg_toplevel_icon_manager_v1,
                                              surface->xdg_toplevel, surface->xdg_toplevel_icon);
    }
}
