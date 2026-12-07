/*
 * Wayland driver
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

#ifndef __WINE_WAYLANDDRV_H
#define __WINE_WAYLANDDRV_H

#ifndef __WINE_CONFIG_H
# error You must include config.h to use this header
#endif

#include <pthread.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbregistry.h>
#include "cursor-shape-v1-client-protocol.h"
#include "ext-data-control-v1-client-protocol.h"
#include "pointer-constraints-unstable-v1-client-protocol.h"
#include "relative-pointer-unstable-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-foreign-unstable-v2-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#include "wlr-data-control-unstable-v1-client-protocol.h"
#include "xdg-toplevel-icon-v1-client-protocol.h"

#include "windef.h"
#include "winbase.h"
#include "ntgdi.h"
#include "wine/gdi_driver.h"
#include "wine/list.h"
#include "wine/rbtree.h"

#include "unixlib.h"

/* We only use 4 byte formats. */
#define WINEWAYLAND_BYTES_PER_PIXEL 4

/**********************************************************************
 *          Globals
 */

extern char *process_name;
extern struct wayland process_wayland;

/**********************************************************************
 *          Definitions for wayland types
 */

enum wayland_window_message
{
    WM_WAYLAND_INIT_DISPLAY_DEVICES = WM_WINE_FIRST_DRIVER_MSG,
    WM_WAYLAND_CONFIGURE,
    WM_WAYLAND_SET_FOREGROUND,
    WM_WAYLAND_KEYBOARD_LEAVE,
    WM_WAYLAND_ACTIVATE_FOREIGN,
    WM_WAYLAND_FOREIGN_PARENT_CHANGED,
    WM_WAYLAND_FOREIGN_POPUP,
    WM_WAYLAND_FOREIGN_CURSOR,
    WM_WAYLAND_RESTORE_REFUSED,
    WM_WAYLAND_OUTPUT_CHANGED,
    WM_WAYLAND_POINTER_ENTER,
};

enum wayland_surface_config_state
{
    WAYLAND_SURFACE_CONFIG_STATE_MAXIMIZED = (1 << 0),
    WAYLAND_SURFACE_CONFIG_STATE_RESIZING = (1 << 1),
    WAYLAND_SURFACE_CONFIG_STATE_TILED = (1 << 2),
    WAYLAND_SURFACE_CONFIG_STATE_FULLSCREEN = (1 << 3)
};

enum wayland_surface_role
{
    WAYLAND_SURFACE_ROLE_NONE,
    WAYLAND_SURFACE_ROLE_TOPLEVEL,
    WAYLAND_SURFACE_ROLE_SUBSURFACE,
};

struct wayland_keyboard
{
    struct wl_keyboard *wl_keyboard;
    struct xkb_context *xkb_context;
    struct xkb_state *xkb_state;
    HWND focused_hwnd;
    pthread_mutex_t mutex;
};

struct wayland_cursor
{
    struct wayland_shm_buffer *shm_buffer;
    struct wl_surface *wl_surface;
    struct wp_viewport *wp_viewport;
    int hotspot_x, hotspot_y;
};

struct wayland_pointer
{
    struct wl_pointer *wl_pointer;
    struct zwp_confined_pointer_v1 *zwp_confined_pointer_v1;
    struct zwp_locked_pointer_v1 *zwp_locked_pointer_v1;
    struct zwp_relative_pointer_v1 *zwp_relative_pointer_v1;
    struct wp_cursor_shape_device_v1 *wp_cursor_shape_device_v1;
    HWND focused_hwnd;
    HWND constraint_hwnd;
    BOOL pending_warp;
    uint32_t enter_serial;
    uint32_t button_serial;
    struct wayland_cursor cursor;
    double accum_x;
    double accum_y;
    pthread_mutex_t mutex;
};

struct wayland_text_input
{
    struct zwp_text_input_v3 *zwp_text_input_v3;
    struct
    {
        WCHAR *string;
        DWORD cursor_pos;
    } preedit, current_preedit;
    WCHAR *commit_string;
    HWND focused_hwnd;
    pthread_mutex_t mutex;
};

struct wayland_seat
{
    struct wl_seat *wl_seat;
    uint32_t global_id;
    pthread_mutex_t mutex;
};

struct wayland_data_device
{
    struct wl_data_device *wl_data_device;
    struct wl_data_source *wl_data_source;
    /* The control device and source use either ext-data-control or wlr-data-control. */
    void *control_device;
    void *control_source;
    struct wayland_data_offer *clipboard_offer;
    BOOL initialized;
    pthread_mutex_t mutex;
};

struct wayland
{
    BOOL initialized;
    struct wl_display *wl_display;
    struct wl_event_queue *wl_event_queue;
    struct wl_registry *wl_registry;
    struct zxdg_output_manager_v1 *zxdg_output_manager_v1;
    struct wl_compositor *wl_compositor;
    struct xdg_wm_base *xdg_wm_base;
    struct xdg_activation_v1 *xdg_activation_v1;
    struct zxdg_exporter_v2 *zxdg_exporter_v2;
    struct zxdg_importer_v2 *zxdg_importer_v2;
    struct wl_shm *wl_shm;
    struct wp_viewporter *wp_viewporter;
    struct wl_subcompositor *wl_subcompositor;
    struct zwp_pointer_constraints_v1 *zwp_pointer_constraints_v1;
    struct zwp_relative_pointer_manager_v1 *zwp_relative_pointer_manager_v1;
    struct zwp_text_input_manager_v3 *zwp_text_input_manager_v3;
    struct ext_data_control_manager_v1 *ext_data_control_manager_v1;
    struct zwlr_data_control_manager_v1 *zwlr_data_control_manager_v1;
    struct wl_data_device_manager *wl_data_device_manager;
    struct xdg_toplevel_icon_manager_v1 *xdg_toplevel_icon_manager_v1;
    struct wp_cursor_shape_manager_v1 *wp_cursor_shape_manager_v1;
    struct wayland_seat seat;
    struct wayland_keyboard keyboard;
    struct wayland_pointer pointer;
    struct wayland_text_input text_input;
    struct wayland_data_device data_device;
    struct wl_list output_list;
    /* Protects the output_list and the wayland_output.current states. */
    pthread_mutex_t output_mutex;
    LONG input_serial;
};

static inline BOOL wayland_has_data_control(void)
{
    return process_wayland.ext_data_control_manager_v1 || process_wayland.zwlr_data_control_manager_v1;
}

struct wayland_output_mode
{
    struct rb_entry entry;
    int32_t width;
    int32_t height;
    int32_t refresh;
};

struct wayland_output_state
{
    int modes_count;
    struct rb_tree modes;
    struct wayland_output_mode *current_mode;
    char *name;
    int logical_x, logical_y;
    int logical_w, logical_h;
};

struct wayland_output
{
    struct wl_list link;
    struct wl_output *wl_output;
    struct zxdg_output_v1 *zxdg_output_v1;
    uint32_t global_id;
    unsigned int pending_flags;
    struct wayland_output_state pending;
    struct wayland_output_state current;
};

BOOL wayland_output_rect_from_logical(const RECT *logical, RECT *rect);
BOOL wayland_output_get_rect(const struct wl_array *ids, SIZE logical_size, RECT *rect, UINT *dpi);
BOOL wayland_screencast_cursor_pos(POINT *pos);

struct wayland_surface_config
{
    int32_t width, height;
    enum wayland_surface_config_state state;
    uint32_t serial;
    BOOL processed;
};

struct wayland_window_config
{
    RECT rect;
    RECT client_rect;
    /* largest rectangle of the window region, relative to the window */
    RECT region_clip;
    BOOL region_clipped;
    enum wayland_surface_config_state state;
    /* The scale (i.e., normalized dpi) the window is rendering at. */
    double scale;
    BOOL visible;
    BOOL managed;
    /* The window is minimized; rect and state keep what it had before. */
    BOOL minimized;
    /* the frame Windows puts outside the monitor when the window is maximized */
    SIZE max_frame;
};

struct wayland_client_surface
{
    struct client_surface client;
    HWND toplevel;
    struct wl_surface *wl_surface;
    struct wl_subsurface *wl_subsurface;
    struct wp_viewport *wp_viewport;
    struct wl_callback *foreign_activation_frame_callback;
    /* size of the last image a Vulkan present reported, 0 if none has */
    UINT present_width, present_height;
    /* size of the image before it; the surface shows one of the two */
    UINT previous_width, previous_height;
    BOOL presenting; /* a present is updating the surface */
    /* between a present's update and its end: the graphics driver is
     * attaching and committing a buffer, under no lock of ours */
    BOOL in_present;
    BOOL cropped; /* showing only the part inside its window */
    BOOL positioned; /* the subsurface was placed at x, y */
    int x, y;
};

struct wayland_shm_buffer
{
    struct wl_list link;
    struct wl_buffer *wl_buffer;
    int width, height;
    uint32_t format;
    void *map_data;
    size_t map_size;
    BOOL busy;
    LONG ref;
    HRGN damage_region;
};

struct wayland_surface
{
    HWND hwnd;

    struct wl_surface *wl_surface;
    struct wp_viewport *wp_viewport;
    struct wl_array output_ids;
    struct wayland_shm_buffer *small_icon_buffer;
    struct wayland_shm_buffer *big_icon_buffer;
    struct zxdg_exported_v2 *zxdg_exported_v2;
    struct zxdg_imported_v2 *zxdg_imported_v2;
    RTL_ATOM exported_handle_atom;
    RTL_ATOM imported_handle_atom;
    HWND foreign_parent_hwnd;
    BOOL foreign_activation_pending;
    BOOL minimized; /* the compositor was asked to minimize the toplevel */
    BOOL restore_requested; /* restored by the application, activation requested */
    BOOL restore_refused; /* the compositor would not activate it: show it again */
    struct xdg_toplevel *parent_toplevel; /* the owner's, set with xdg_toplevel_set_parent */

    enum wayland_surface_role role;
    union
    {
        struct
        {
            struct xdg_surface *xdg_surface;
            struct xdg_toplevel *xdg_toplevel;
            struct xdg_toplevel_icon_v1 *xdg_toplevel_icon;
        };
        struct
        {
            struct wl_subsurface *wl_subsurface;
            HWND toplevel_hwnd;
        };
    };

    struct wayland_surface_config pending, requested, processing, current;
    uint32_t acked_serial; /* the last configure acknowledged, never acknowledged twice */
    /* The part of the window the surface shows, in window coordinates: all
     * of it, except for a maximized window, whose frame lies outside the
     * monitor as on Windows. Surface coordinates start at its top left. */
    RECT shown;
    BOOL resizing;
    struct wayland_window_config window;
    int content_width, content_height;
    HCURSOR hcursor;
};

/**********************************************************************
 *          Wayland initialization
 */

BOOL wayland_process_init(void);

/**********************************************************************
 *          Wayland output
 */

BOOL wayland_output_create(uint32_t id, uint32_t version);
void wayland_output_destroy(struct wayland_output *output);
void wayland_output_use_xdg_extension(struct wayland_output *output);

/**********************************************************************
 *          Wayland surface
 */

struct wayland_surface *wayland_surface_create(HWND hwnd);
void wayland_surface_destroy(struct wayland_surface *surface);
void wayland_surface_make_toplevel(struct wayland_surface *surface);
void wayland_surface_set_parent(struct wayland_surface *surface, struct wayland_surface *parent);
void wayland_surface_update_foreign_parent(struct wayland_surface *surface);
void wayland_activate_foreign_child(HWND hwnd, uint32_t serial);
void wayland_forget_foreign_child(HWND hwnd);
void wayland_surface_activate_from_token(HWND hwnd);
void wayland_surface_request_restore(struct wayland_surface *surface);
void wayland_surface_make_subsurface(struct wayland_surface *surface,
                                     struct wayland_surface *parent);
void wayland_surface_clear_role(struct wayland_surface *surface);
void wayland_surface_attach_shm(struct wayland_surface *surface,
                                struct wayland_shm_buffer *shm_buffer,
                                HRGN surface_damage_region);
BOOL wayland_surface_reconfigure(struct wayland_surface *surface);
BOOL wayland_surface_config_is_compatible(struct wayland_surface_config *conf,
                                          int width, int height,
                                          enum wayland_surface_config_state state);
void wayland_surface_coords_from_window(struct wayland_surface *surface,
                                        int window_x, int window_y,
                                        int *surface_x, int *surface_y);
int wayland_surface_size_from_window(struct wayland_surface *surface, int window);
void wayland_surface_get_shown(struct wayland_surface *surface, RECT *rect);
BOOL wayland_surface_buffer_fits(struct wayland_surface *surface, struct wayland_shm_buffer *buffer);
int wayland_surface_device_size(struct wayland_surface *surface, int window);
void wayland_surface_coords_to_window(struct wayland_surface *surface,
                                      double surface_x, double surface_y,
                                      int *window_x, int *window_y);
struct wayland_client_surface *wayland_client_surface_create(HWND hwnd, int format, BOOL raw);
void wayland_client_surface_attach(struct wayland_client_surface *client, HWND toplevel);
void wayland_restack_client_surfaces(HWND toplevel);
void wayland_surface_ensure_contents(struct wayland_surface *surface);
void wayland_surface_set_title(struct wayland_surface *surface, LPCWSTR title);
void wayland_surface_assign_icon(struct wayland_surface *surface);
void wayland_surface_set_icon_buffer(struct wayland_surface *surface, UINT type, const ICONINFO *ii);

static inline BOOL wayland_surface_is_toplevel(struct wayland_surface *surface)
{
    return surface->role == WAYLAND_SURFACE_ROLE_TOPLEVEL && surface->xdg_toplevel;
}

/**********************************************************************
 *          Wayland SHM buffer
 */

struct wayland_shm_buffer *wayland_shm_buffer_create(int width, int height,
                                                     enum wl_shm_format format);
struct wayland_shm_buffer *wayland_shm_buffer_from_color_bitmaps(HDC hdc, HBITMAP color,
                                                                 HBITMAP mask);
void wayland_shm_buffer_ref(struct wayland_shm_buffer *shm_buffer);
void wayland_shm_buffer_unref(struct wayland_shm_buffer *shm_buffer);

/**********************************************************************
 *          Wayland Window
 */

/* private window data */
struct wayland_win_data
{
    struct rb_entry entry;
    /* hwnd that this private data belongs to */
    HWND hwnd;
    /* last buffer that was set as window contents */
    struct wayland_shm_buffer *window_contents;
    /* wayland surface (if any) for this window */
    struct wayland_surface *wayland_surface;
    /* wayland client surface (if any) for this window */
    struct wayland_client_surface *client_surface;
    /* window rects, relative to parent client area */
    struct window_rects rects;
    HWND root_hwnd;
    POINT root_client_offset;
    BOOL is_fullscreen;
    BOOL managed;
    BOOL mso_border_effect;
    /* largest rectangle of the window region, relative to the window */
    RECT region_clip;
    BOOL region_clipped;
    BOOL layered_attribs_set;
    /* the client surfaces and popups of this toplevel need restacking */
    BOOL restack_pending;
    /* surfaces showing child windows above the client surfaces of this toplevel */
    struct wl_list overlays;
    /* surfaces showing popups of other processes that this toplevel owns */
    struct wl_list foreign_popups;
    /* this popup is owned by a window of another process, which shows it */
    HWND foreign_root;
    DWORD foreign_pid;
    HANDLE foreign_section;
    HANDLE foreign_remote; /* the section in the root's process */
    struct wayland_foreign_popup_shared *foreign_shared;
};

/* The pixels of a popup owned by a window of another process, shared with
 * that process, which shows them in a subsurface of the owner's surface. */
#define WAYLAND_FOREIGN_POPUP_MAGIC  0x50465757
#define WAYLAND_FOREIGN_POPUP_PIXELS 0x1000
struct wayland_foreign_popup_shared
{
    UINT magic;
    UINT width;
    UINT height;
    UINT format;
    LONG serial;
};

struct wayland_win_data *wayland_win_data_get(HWND hwnd);
struct wayland_win_data *wayland_win_data_get_nolock(HWND hwnd);
void wayland_win_data_release(struct wayland_win_data *data);
void wayland_destroy_overlays(struct wayland_win_data *data);
void wayland_foreign_popup_update(HWND toplevel, HWND popup, HANDLE section);
BOOL wayland_foreign_popup_to_screen(HWND popup, double sx, double sy, POINT *screen);
void wayland_set_foreign_cursor(LPARAM shape);
void wayland_update_overlays(struct wayland_win_data *data, struct wayland_shm_buffer *contents,
                             HRGN damage_region);

struct wayland_client_surface *get_client_surface(HWND hwnd);
void set_client_surface(HWND hwnd, struct wayland_client_surface *client);
BOOL set_window_surface_contents(HWND hwnd, struct wayland_shm_buffer *shm_buffer, HRGN damage_region);
struct wayland_shm_buffer *get_window_surface_contents(HWND hwnd);
void ensure_window_surface_contents(HWND hwnd);

/**********************************************************************
 *          Wayland Keyboard
 */

void wayland_keyboard_init(struct wl_keyboard *wl_keyboard);
void wayland_keyboard_leave_window(HWND hwnd);
void wayland_keyboard_deinit(void);
const KBDTABLES *WAYLAND_KbdLayerDescriptor(HKL hkl);
void WAYLAND_ReleaseKbdTables(const KBDTABLES *);

/**********************************************************************
 *          Wayland pointer
 */

void wayland_pointer_init(struct wl_pointer *wl_pointer);
NTSTATUS wayland_scroll_inertia(void *arg);
void wayland_pointer_deinit(void);
void wayland_pointer_clear_constraint(void);
HWND wayland_pointer_get_focused_hwnd(void);

/**********************************************************************
 *          Wayland text input
 */

void wayland_text_input_init(void);
void wayland_text_input_deinit(void);

/**********************************************************************
 *          Wayland data device
 */

void wayland_data_device_init(void);

/**********************************************************************
 *          Helpers
 */

static inline BOOL intersect_rect(RECT *dst, const RECT *src1, const RECT *src2)
{
    dst->left = max(src1->left, src2->left);
    dst->top = max(src1->top, src2->top);
    dst->right = min(src1->right, src2->right);
    dst->bottom = min(src1->bottom, src2->bottom);
    return !IsRectEmpty(dst);
}

static inline void union_rect(RECT *dst, const RECT *src1, const RECT *src2)
{
    if (IsRectEmpty(src1)) *dst = *src2;
    else if (IsRectEmpty(src2)) *dst = *src1;
    else
    {
        dst->left = min(src1->left, src2->left);
        dst->top = min(src1->top, src2->top);
        dst->right = max(src1->right, src2->right);
        dst->bottom = max(src1->bottom, src2->bottom);
    }
}

static inline LRESULT send_message(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    return NtUserMessageCall(hwnd, msg, wparam, lparam, NULL, NtUserSendMessage, FALSE);
}

RGNDATA *get_region_data(HRGN region);

/**********************************************************************
 *          USER driver functions
 */

LRESULT WAYLAND_ClipboardWindowProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
BOOL WAYLAND_ClipCursor(const RECT *clip, BOOL reset);
LRESULT WAYLAND_DesktopWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
BOOL WAYLAND_GetCursorPos(POINT *pos);
void WAYLAND_DestroyWindow(HWND hwnd);
DWORD WAYLAND_GetImage(PHYSDEV dev, BITMAPINFO *info, struct gdi_image_bits *bits, struct bitblt_coords *src);
BOOL WAYLAND_SetIMECompositionRect(HWND hwnd, RECT rect);
void WAYLAND_SetCursor(HWND hwnd, HCURSOR hcursor);
BOOL WAYLAND_SetCursorPos(INT x, INT y);
void WAYLAND_SetLayeredWindowAttributes(HWND hwnd, COLORREF key, BYTE alpha, DWORD flags);
void WAYLAND_SetWindowIcons(HWND hwnd, HICON icon, const ICONINFO *ii, HICON icon_small, const ICONINFO *ii_small);
void WAYLAND_SetWindowStyle(HWND hwnd, INT offset, STYLESTRUCT *style);
void WAYLAND_SetWindowText(HWND hwnd, LPCWSTR text);
LRESULT WAYLAND_SysCommand(HWND hwnd, WPARAM wparam, LPARAM lparam, const POINT *pos);
UINT WAYLAND_UpdateDisplayDevices(const struct gdi_device_manager *device_manager, void *param);
LRESULT WAYLAND_WindowMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
void WAYLAND_WindowPosChanged(HWND hwnd, HWND insert_after, HWND owner_hint, UINT swp_flags,
                              const struct window_rects *new_rects, struct window_surface *surface);
BOOL WAYLAND_WindowPosChanging(HWND hwnd, UINT swp_flags, BOOL shaped, const struct window_rects *rects);
BOOL WAYLAND_CreateWindowSurface(HWND hwnd, BOOL layered, const RECT *surface_rect, struct window_surface **surface);
UINT WAYLAND_VulkanInit(UINT version, void *vulkan_handle, const struct vulkan_driver_funcs **driver_funcs);
UINT WAYLAND_OpenGLInit(UINT version, const struct opengl_funcs *opengl_funcs, const struct opengl_driver_funcs **driver_funcs);

#endif /* __WINE_WAYLANDDRV_H */
