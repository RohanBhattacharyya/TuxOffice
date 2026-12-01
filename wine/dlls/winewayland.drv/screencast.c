/*
 * Wayland driver screen capture
 *
 * Copyright 2026 TuxOffice contributors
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

/* Wayland gives clients no access to the pixels of other surfaces, so a read
 * from the screen DC (BitBlt from GetDC(0) or CreateDC("DISPLAY"), as screen
 * recorders and screenshot tools do) has nothing to read. Ask the desktop
 * through the xdg-desktop-portal ScreenCast interface instead: the user picks
 * the screens once (the portal can remember the choice), and the compositor
 * streams them over PipeWire. The latest frame of each stream is held, not
 * copied, and reads copy just the area they ask for. The session ends when
 * nothing has read the screen for a while. */

#if 0
#pragma makedep unix
#endif

#include "config.h"

#if defined(SONAME_LIBDBUS_1) && defined(SONAME_LIBPIPEWIRE_0_3)
# define WAYLAND_SCREENCAST
# include <dbus/dbus.h>
# pragma GCC diagnostic push
# pragma GCC diagnostic ignored "-Wdeclaration-after-statement"
# include <pipewire/pipewire.h>
# include <spa/param/video/format-utils.h>
# include <spa/param/buffers.h>
# include <spa/buffer/meta.h>
# pragma GCC diagnostic pop
#endif

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "waylanddrv.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(screencast);

#ifdef WAYLAND_SCREENCAST

/* How long the user has to answer the portal's screen chooser. */
#define CHOOSER_TIMEOUT_MS (5 * 60 * 1000)
/* How long another read waits while one thread starts the session. */
#define START_WAIT_MS (CHOOSER_TIMEOUT_MS + 60000)
/* How long a read waits for a stream's first frame. */
#define FIRST_FRAME_WAIT_MS 3000
/* Stop capturing after this long without a read. */
#define IDLE_STOP_MS 30000
#define MAX_STREAMS 8
#define CURSOR_META_SIZE(w, h) ((int)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + (w) * (h) * 4))

#define DBUS_FUNCS \
    DO_FUNC(dbus_bus_add_match); \
    DO_FUNC(dbus_bus_get_private); \
    DO_FUNC(dbus_bus_get_unique_name); \
    DO_FUNC(dbus_bus_remove_match); \
    DO_FUNC(dbus_connection_close); \
    DO_FUNC(dbus_connection_pop_message); \
    DO_FUNC(dbus_connection_read_write); \
    DO_FUNC(dbus_connection_send_with_reply_and_block); \
    DO_FUNC(dbus_connection_set_exit_on_disconnect); \
    DO_FUNC(dbus_connection_unref); \
    DO_FUNC(dbus_error_free); \
    DO_FUNC(dbus_error_init); \
    DO_FUNC(dbus_error_is_set); \
    DO_FUNC(dbus_message_get_args); \
    DO_FUNC(dbus_message_get_path); \
    DO_FUNC(dbus_message_is_signal); \
    DO_FUNC(dbus_message_iter_append_basic); \
    DO_FUNC(dbus_message_iter_close_container); \
    DO_FUNC(dbus_message_iter_get_arg_type); \
    DO_FUNC(dbus_message_iter_get_basic); \
    DO_FUNC(dbus_message_iter_init); \
    DO_FUNC(dbus_message_iter_init_append); \
    DO_FUNC(dbus_message_iter_next); \
    DO_FUNC(dbus_message_iter_open_container); \
    DO_FUNC(dbus_message_iter_recurse); \
    DO_FUNC(dbus_message_new_method_call); \
    DO_FUNC(dbus_message_unref)

#define PW_FUNCS \
    DO_FUNC(pw_context_connect_fd); \
    DO_FUNC(pw_context_destroy); \
    DO_FUNC(pw_context_new); \
    DO_FUNC(pw_core_disconnect); \
    DO_FUNC(pw_init); \
    DO_FUNC(pw_properties_new); \
    DO_FUNC(pw_stream_add_listener); \
    DO_FUNC(pw_stream_connect); \
    DO_FUNC(pw_stream_dequeue_buffer); \
    DO_FUNC(pw_stream_destroy); \
    DO_FUNC(pw_stream_disconnect); \
    DO_FUNC(pw_stream_new); \
    DO_FUNC(pw_stream_queue_buffer); \
    DO_FUNC(pw_stream_update_params); \
    DO_FUNC(pw_thread_loop_destroy); \
    DO_FUNC(pw_thread_loop_get_loop); \
    DO_FUNC(pw_thread_loop_lock); \
    DO_FUNC(pw_thread_loop_new); \
    DO_FUNC(pw_thread_loop_start); \
    DO_FUNC(pw_thread_loop_stop); \
    DO_FUNC(pw_thread_loop_unlock)

#define DO_FUNC(f) static typeof(f) *p_##f
DBUS_FUNCS;
PW_FUNCS;
#undef DO_FUNC

enum capture_state
{
    CAPTURE_IDLE,
    CAPTURE_STARTING,
    CAPTURE_RUNNING,
    CAPTURE_STOPPING,
    CAPTURE_FAILED,
};

struct capture_stream
{
    uint32_t node_id;
    RECT rect;                      /* screen area, in physical pixels */
    struct pw_stream *stream;
    struct spa_hook listener;
    struct spa_video_info_raw format;
    BOOL have_format;
    struct pw_buffer *held;         /* latest frame, kept from the compositor */
};

static pthread_mutex_t capture_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t capture_cond;
static enum capture_state capture_state;
static struct timespec capture_last_read;
static struct capture_stream capture_streams[MAX_STREAMS];
static unsigned int capture_stream_count;
/* Where the compositor last said the pointer is, in screen coordinates. */
static POINT capture_cursor;
static BOOL capture_cursor_valid;

static DBusConnection *portal_bus;
static char *portal_session;
static unsigned int portal_token_counter;

/* PipeWire's thread and the idle watchdog are not Wine threads: Wine's debug
 * output and NT calls need a TEB. Log from them only through this. */
static BOOL thread_trace;
#define THREAD_TRACE(...) do { if (thread_trace) fprintf(stderr, "screencast: " __VA_ARGS__); } while (0)

static const char portal_name[] = "org.freedesktop.portal.Desktop";
static const char portal_path[] = "/org/freedesktop/portal/desktop";
static const char screencast_iface[] = "org.freedesktop.portal.ScreenCast";

static UINT64 monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (UINT64)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void deadline_after(struct timespec *ts, unsigned int ms)
{
    clock_gettime(CLOCK_MONOTONIC, ts);
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (ms % 1000) * 1000000;
    if (ts->tv_nsec >= 1000000000)
    {
        ts->tv_sec++;
        ts->tv_nsec -= 1000000000;
    }
}

static BOOL load_libraries(void)
{
    void *dbus, *pw;

    if (!(dbus = dlopen(SONAME_LIBDBUS_1, RTLD_NOW)))
    {
        WARN("screen capture unavailable: cannot load %s\n", SONAME_LIBDBUS_1);
        return FALSE;
    }
    if (!(pw = dlopen(SONAME_LIBPIPEWIRE_0_3, RTLD_NOW)))
    {
        WARN("screen capture unavailable: cannot load %s\n", SONAME_LIBPIPEWIRE_0_3);
        return FALSE;
    }
#define DO_FUNC(f) if (!(p_##f = dlsym(dbus, #f))) { ERR("missing %s\n", #f); return FALSE; }
    DBUS_FUNCS;
#undef DO_FUNC
#define DO_FUNC(f) if (!(p_##f = dlsym(pw, #f))) { ERR("missing %s\n", #f); return FALSE; }
    PW_FUNCS;
#undef DO_FUNC

    p_pw_init(NULL, NULL);
    return TRUE;
}

/**********************************************************************
 *          Restore token
 *
 * The portal hands out a token with each started session that lets the next
 * session reuse the user's choice without asking. Keep it in the prefix, one
 * for each program: a token is only good for the application it was given to.
 */

static HKEY open_driver_key(void)
{
    static const WCHAR subkeyW[] = {'\\','S','o','f','t','w','a','r','e','\\','W','i','n','e',
                                    '\\','W','a','y','l','a','n','d',' ','D','r','i','v','e','r',0};
    static const WCHAR screencastW[] = {'S','c','r','e','e','n','C','a','s','t'};
    DWORD_PTR sid_data[(sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE) / sizeof(DWORD_PTR)];
    WCHAR pathW[256];
    char path[128];
    UNICODE_STRING nameW;
    OBJECT_ATTRIBUTES attr;
    DWORD len = sizeof(sid_data), i;
    HANDLE key, parent;
    SID *sid;

    if (NtQueryInformationToken(GetCurrentThreadEffectiveToken(), TokenUser, sid_data, len, &len))
        return 0;
    sid = ((TOKEN_USER *)sid_data)->User.Sid;
    len = snprintf(path, sizeof(path), "\\Registry\\User\\S-%u-%u", sid->Revision,
                   (unsigned int)MAKELONG(MAKEWORD(sid->IdentifierAuthority.Value[5], sid->IdentifierAuthority.Value[4]),
                                          MAKEWORD(sid->IdentifierAuthority.Value[3], sid->IdentifierAuthority.Value[2])));
    for (i = 0; i < sid->SubAuthorityCount && len < sizeof(path); i++)
        len += snprintf(path + len, sizeof(path) - len, "-%u", (unsigned int)sid->SubAuthority[i]);
    if (len >= sizeof(path)) return 0;
    for (i = 0; i < len; i++) pathW[i] = (unsigned char)path[i];
    memcpy(pathW + len, subkeyW, sizeof(subkeyW));

    nameW.Buffer = pathW;
    nameW.Length = nameW.MaximumLength = (len + ARRAY_SIZE(subkeyW) - 1) * sizeof(WCHAR);
    InitializeObjectAttributes(&attr, &nameW, OBJ_CASE_INSENSITIVE, 0, NULL);
    if (NtCreateKey(&parent, KEY_ALL_ACCESS, &attr, 0, NULL, 0, NULL)) return 0;
    nameW.Buffer = (WCHAR *)screencastW;
    nameW.Length = nameW.MaximumLength = sizeof(screencastW);
    InitializeObjectAttributes(&attr, &nameW, OBJ_CASE_INSENSITIVE, parent, NULL);
    if (NtCreateKey(&key, KEY_ALL_ACCESS, &attr, 0, NULL, 0, NULL)) key = 0;
    NtClose(parent);
    return key;
}

/* The value is named after the program. */
static BOOL token_value_name(WCHAR *name, size_t size, UNICODE_STRING *nameW)
{
    size_t i, len = process_name ? strlen(process_name) : 0;

    if (!len || len >= size) return FALSE;
    for (i = 0; i <= len; i++) name[i] = (unsigned char)process_name[i];
    nameW->Buffer = name;
    nameW->Length = nameW->MaximumLength = len * sizeof(WCHAR);
    return TRUE;
}

static char *load_restore_token(void)
{
    char buffer[offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data[256 * sizeof(WCHAR)])];
    KEY_VALUE_PARTIAL_INFORMATION *info = (void *)buffer;
    const WCHAR *data = (const WCHAR *)info->Data;
    UNICODE_STRING nameW;
    WCHAR name[MAX_PATH];
    char *token = NULL;
    HKEY key;
    ULONG size, i, count;

    if (!token_value_name(name, ARRAY_SIZE(name), &nameW) || !(key = open_driver_key())) return NULL;
    if (!NtQueryValueKey(key, &nameW, KeyValuePartialInformation, info, sizeof(buffer), &size) &&
        info->Type == REG_SZ && (count = info->DataLength / sizeof(WCHAR)) &&
        (token = malloc(count + 1)))
    {
        /* The token is ASCII; anything else is not one. */
        for (i = 0; i < count && data[i]; i++) token[i] = data[i] < 0x80 ? data[i] : '?';
        token[i] = 0;
        if (!i || strchr(token, '?'))
        {
            free(token);
            token = NULL;
        }
    }
    NtClose(key);
    return token;
}

static void save_restore_token(const char *token)
{
    WCHAR dataW[256], name[MAX_PATH];
    size_t i, len = strlen(token);
    UNICODE_STRING nameW;
    HKEY key;

    if (len >= ARRAY_SIZE(dataW) || !token_value_name(name, ARRAY_SIZE(name), &nameW) ||
        !(key = open_driver_key())) return;
    for (i = 0; i <= len; i++) dataW[i] = (unsigned char)token[i];
    NtSetValueKey(key, &nameW, 0, REG_SZ, dataW, (len + 1) * sizeof(WCHAR));
    NtClose(key);
}

/**********************************************************************
 *          Portal requests
 */

static void dict_add(DBusMessageIter *dict, const char *key, int type, const char *signature, const void *value)
{
    DBusMessageIter entry, variant;

    p_dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    p_dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    p_dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, signature, &variant);
    p_dbus_message_iter_append_basic(&variant, type, value);
    p_dbus_message_iter_close_container(&entry, &variant);
    p_dbus_message_iter_close_container(dict, &entry);
}

/* Find a key in a{sv} results and step into its variant. */
static BOOL dict_find(DBusMessageIter *array, const char *name, DBusMessageIter *value)
{
    DBusMessageIter dict = *array, entry;
    const char *key;

    if (p_dbus_message_iter_get_arg_type(&dict) != DBUS_TYPE_ARRAY) return FALSE;
    p_dbus_message_iter_recurse(&dict, &entry);
    for (; p_dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_DICT_ENTRY; p_dbus_message_iter_next(&entry))
    {
        DBusMessageIter pair;

        p_dbus_message_iter_recurse(&entry, &pair);
        p_dbus_message_iter_get_basic(&pair, &key);
        if (strcmp(key, name)) continue;
        p_dbus_message_iter_next(&pair);
        p_dbus_message_iter_recurse(&pair, value);
        return TRUE;
    }
    return FALSE;
}

typedef void (*append_args_func)(DBusMessageIter *args, DBusMessageIter *options, void *context);

/* Call a portal method that answers through a Request object, and wait for
 * the Response signal. Returns the signal, positioned at its results. */
static DBusMessage *portal_request(const char *method, append_args_func append_args, void *context,
                                   unsigned int timeout_ms, DBusMessageIter *results)
{
    char token[64], sender[128], path[256], match[512];
    DBusMessage *call, *reply, *response = NULL;
    DBusMessageIter args, options;
    const char *token_ptr = token, *handle = NULL, *p;
    DBusError error;
    UINT64 deadline;
    UINT32 code;
    size_t i;

    snprintf(token, sizeof(token), "wine%u_%u", (unsigned int)getpid(), ++portal_token_counter);
    p = p_dbus_bus_get_unique_name(portal_bus);
    for (i = 0; p[i + 1] && i < sizeof(sender) - 1; i++) sender[i] = p[i + 1] == '.' ? '_' : p[i + 1];
    sender[i] = 0;
    snprintf(path, sizeof(path), "%s/request/%s/%s", portal_path, sender, token);
    snprintf(match, sizeof(match), "type='signal',interface='org.freedesktop.portal.Request',"
             "member='Response',path='%s'", path);

    p_dbus_error_init(&error);
    /* Subscribe first: the portal may answer before the call returns. */
    p_dbus_bus_add_match(portal_bus, match, &error);
    if (p_dbus_error_is_set(&error))
    {
        WARN("%s: cannot watch the request: %s\n", method, error.message);
        p_dbus_error_free(&error);
        return NULL;
    }

    call = p_dbus_message_new_method_call(portal_name, portal_path, screencast_iface, method);
    p_dbus_message_iter_init_append(call, &args);
    append_args(&args, NULL, context);
    p_dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &options);
    dict_add(&options, "handle_token", DBUS_TYPE_STRING, "s", &token_ptr);
    append_args(&args, &options, context);
    p_dbus_message_iter_close_container(&args, &options);

    reply = p_dbus_connection_send_with_reply_and_block(portal_bus, call, 30000, &error);
    p_dbus_message_unref(call);
    if (!reply)
    {
        WARN("%s failed: %s\n", method, error.message);
        p_dbus_error_free(&error);
        goto done;
    }
    p_dbus_message_get_args(reply, NULL, DBUS_TYPE_OBJECT_PATH, &handle, DBUS_TYPE_INVALID);
    if (handle && strcmp(handle, path))
    {
        /* Portals older than version 0.9 pick the path themselves. */
        p_dbus_bus_remove_match(portal_bus, match, NULL);
        snprintf(path, sizeof(path), "%s", handle);
        snprintf(match, sizeof(match), "type='signal',interface='org.freedesktop.portal.Request',"
                 "member='Response',path='%s'", path);
        p_dbus_bus_add_match(portal_bus, match, NULL);
    }
    p_dbus_message_unref(reply);

    deadline = monotonic_ms() + timeout_ms;
    while (!response && monotonic_ms() < deadline)
    {
        DBusMessage *message;

        if (!p_dbus_connection_read_write(portal_bus, 500)) break;
        while (!response && (message = p_dbus_connection_pop_message(portal_bus)))
        {
            if (p_dbus_message_is_signal(message, "org.freedesktop.portal.Request", "Response") &&
                !strcmp(p_dbus_message_get_path(message), path))
                response = message;
            else
                p_dbus_message_unref(message);
        }
    }
    if (!response)
    {
        WARN("%s: no response from the portal\n", method);
        goto done;
    }

    p_dbus_message_iter_init(response, results);
    p_dbus_message_iter_get_basic(results, &code);
    p_dbus_message_iter_next(results);
    if (code)
    {
        /* 1: the user cancelled, 2: something else ended it. */
        WARN("%s: request ended with %u\n", method, code);
        p_dbus_message_unref(response);
        response = NULL;
    }

done:
    p_dbus_bus_remove_match(portal_bus, match, NULL);
    return response;
}

static void create_session_args(DBusMessageIter *args, DBusMessageIter *options, void *context)
{
    const char *token = context;
    if (options) dict_add(options, "session_handle_token", DBUS_TYPE_STRING, "s", &token);
}

static UINT32 portal_cursor_modes;

static void select_sources_args(DBusMessageIter *args, DBusMessageIter *options, void *context)
{
    const char *restore_token = context;
    UINT32 monitors = 1, persist = 2, cursor = 4 /* metadata */;
    dbus_bool_t multiple = TRUE;

    if (!options)
    {
        p_dbus_message_iter_append_basic(args, DBUS_TYPE_OBJECT_PATH, &portal_session);
        return;
    }
    dict_add(options, "types", DBUS_TYPE_UINT32, "u", &monitors);
    dict_add(options, "multiple", DBUS_TYPE_BOOLEAN, "b", &multiple);
    /* Not in the pixels: applications draw it themselves if they want it.
     * As metadata it tells where the pointer is when it is not over a
     * window of this process, which Wayland does not otherwise say. */
    if (portal_cursor_modes & cursor)
        dict_add(options, "cursor_mode", DBUS_TYPE_UINT32, "u", &cursor);
    /* Remember the choice until the user revokes it. */
    dict_add(options, "persist_mode", DBUS_TYPE_UINT32, "u", &persist);
    if (restore_token) dict_add(options, "restore_token", DBUS_TYPE_STRING, "s", &restore_token);
}

static void start_args(DBusMessageIter *args, DBusMessageIter *options, void *context)
{
    const char *parent = "";

    if (options) return;
    p_dbus_message_iter_append_basic(args, DBUS_TYPE_OBJECT_PATH, &portal_session);
    p_dbus_message_iter_append_basic(args, DBUS_TYPE_STRING, &parent);
}

static void parse_streams(DBusMessageIter *results)
{
    DBusMessageIter value, array, stream, props, pos;
    INT32 x, y, width, height;

    if (dict_find(results, "restore_token", &value) &&
        p_dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING)
    {
        const char *token;
        p_dbus_message_iter_get_basic(&value, &token);
        save_restore_token(token);
    }

    if (!dict_find(results, "streams", &value) || p_dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_ARRAY)
        return;
    p_dbus_message_iter_recurse(&value, &array);
    for (; p_dbus_message_iter_get_arg_type(&array) == DBUS_TYPE_STRUCT; p_dbus_message_iter_next(&array))
    {
        struct capture_stream *s = &capture_streams[capture_stream_count];
        RECT logical, *area = NULL;
        UINT32 node;

        if (capture_stream_count == MAX_STREAMS) break;
        p_dbus_message_iter_recurse(&array, &stream);
        p_dbus_message_iter_get_basic(&stream, &node);
        p_dbus_message_iter_next(&stream);

        if (dict_find(&stream, "position", &props) && dict_find(&stream, "size", &value))
        {
            p_dbus_message_iter_recurse(&props, &pos);
            p_dbus_message_iter_get_basic(&pos, &x);
            p_dbus_message_iter_next(&pos);
            p_dbus_message_iter_get_basic(&pos, &y);
            p_dbus_message_iter_recurse(&value, &pos);
            p_dbus_message_iter_get_basic(&pos, &width);
            p_dbus_message_iter_next(&pos);
            p_dbus_message_iter_get_basic(&pos, &height);
            SetRect(&logical, x, y, x + width, y + height);
            area = &logical;
        }
        if (!wayland_output_rect_from_logical(area, &s->rect))
        {
            WARN("stream %u: no display matches %s\n", node, area ? wine_dbgstr_rect(area) : "(none)");
            continue;
        }
        s->node_id = node;
        TRACE("stream %u shows %s\n", node, wine_dbgstr_rect(&s->rect));
        capture_stream_count++;
    }
}

static void close_portal(void)
{
    if (!portal_bus) return;
    if (portal_session)
    {
        DBusMessage *call, *reply;

        call = p_dbus_message_new_method_call(portal_name, portal_session,
                                              "org.freedesktop.portal.Session", "Close");
        if ((reply = p_dbus_connection_send_with_reply_and_block(portal_bus, call, 5000, NULL)))
            p_dbus_message_unref(reply);
        p_dbus_message_unref(call);
        free(portal_session);
        portal_session = NULL;
    }
    p_dbus_connection_close(portal_bus);
    p_dbus_connection_unref(portal_bus);
    portal_bus = NULL;
}

static UINT32 get_portal_property(const char *name)
{
    const char *iface = screencast_iface;
    DBusMessageIter iter, value;
    DBusMessage *call, *reply;
    UINT32 ret = 0;

    call = p_dbus_message_new_method_call(portal_name, portal_path, "org.freedesktop.DBus.Properties", "Get");
    p_dbus_message_iter_init_append(call, &iter);
    p_dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &iface);
    p_dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &name);
    reply = p_dbus_connection_send_with_reply_and_block(portal_bus, call, 5000, NULL);
    p_dbus_message_unref(call);
    if (!reply) return 0;
    if (p_dbus_message_iter_init(reply, &iter) && p_dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_VARIANT)
    {
        p_dbus_message_iter_recurse(&iter, &value);
        if (p_dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_UINT32)
            p_dbus_message_iter_get_basic(&value, &ret);
    }
    p_dbus_message_unref(reply);
    return ret;
}

/* Ask the portal for the screens; returns the PipeWire remote's fd. */
static int open_portal(void)
{
    char session_token[64], *restore_token;
    DBusMessageIter results, value;
    DBusMessage *response, *call, *reply;
    DBusError error;
    int fd = -1;

    p_dbus_error_init(&error);
    /* A private connection: others in the process may share the session bus. */
    if (!(portal_bus = p_dbus_bus_get_private(DBUS_BUS_SESSION, &error)))
    {
        WARN("no session bus: %s\n", error.message);
        p_dbus_error_free(&error);
        return -1;
    }
    p_dbus_connection_set_exit_on_disconnect(portal_bus, FALSE);

    snprintf(session_token, sizeof(session_token), "wine%u_session", (unsigned int)getpid());
    if (!(response = portal_request("CreateSession", create_session_args, session_token, 30000, &results)))
        return -1;
    if (dict_find(&results, "session_handle", &value))
    {
        const char *handle;
        p_dbus_message_iter_get_basic(&value, &handle);
        portal_session = strdup(handle);
    }
    p_dbus_message_unref(response);
    if (!portal_session) return -1;

    portal_cursor_modes = get_portal_property("AvailableCursorModes");
    restore_token = load_restore_token();
    response = portal_request("SelectSources", select_sources_args, restore_token, 30000, &results);
    free(restore_token);
    if (!response) return -1;
    p_dbus_message_unref(response);

    if (!(response = portal_request("Start", start_args, NULL, CHOOSER_TIMEOUT_MS, &results)))
        return -1;
    parse_streams(&results);
    p_dbus_message_unref(response);
    if (!capture_stream_count) return -1;

    call = p_dbus_message_new_method_call(portal_name, portal_path, screencast_iface, "OpenPipeWireRemote");
    p_dbus_message_iter_init_append(call, &results);
    p_dbus_message_iter_append_basic(&results, DBUS_TYPE_OBJECT_PATH, &portal_session);
    p_dbus_message_iter_open_container(&results, DBUS_TYPE_ARRAY, "{sv}", &value);
    p_dbus_message_iter_close_container(&results, &value);
    reply = p_dbus_connection_send_with_reply_and_block(portal_bus, call, 30000, &error);
    p_dbus_message_unref(call);
    if (!reply)
    {
        WARN("OpenPipeWireRemote failed: %s\n", error.message);
        p_dbus_error_free(&error);
        return -1;
    }
    if (!p_dbus_message_get_args(reply, &error, DBUS_TYPE_UNIX_FD, &fd, DBUS_TYPE_INVALID))
    {
        WARN("OpenPipeWireRemote: %s\n", error.message);
        p_dbus_error_free(&error);
        fd = -1;
    }
    p_dbus_message_unref(reply);
    return fd;
}

/**********************************************************************
 *          PipeWire streams
 */

static struct pw_thread_loop *pw_loop;
static struct pw_context *pw_context;
static struct pw_core *pw_core;

static void stream_param_changed(void *data, uint32_t id, const struct spa_pod *param)
{
    struct capture_stream *s = data;
    uint8_t buffer[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    struct spa_video_info_raw format = {0};
    const struct spa_pod *params[2];
    struct pw_buffer *old;

    if (id != SPA_PARAM_Format || !param) return;
    if (spa_format_video_raw_parse(param, &format) < 0) return;
    THREAD_TRACE("stream %u: format %u, %ux%u\n", s->node_id, format.format, format.size.width, format.size.height);

    pthread_mutex_lock(&capture_mutex);
    old = s->held;
    s->held = NULL;
    s->format = format;
    s->have_format = TRUE;
    pthread_mutex_unlock(&capture_mutex);
    if (old) p_pw_stream_queue_buffer(s->stream, old);

    /* Mappable memory: the frames are read by the CPU. Hold one buffer and
     * keep enough for the compositor to render into meanwhile. */
    params[0] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
            SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 3, 16),
            SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd)));
    /* The pointer position; the cursor image is not used. */
    params[1] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
            SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Cursor),
            SPA_PARAM_META_size, SPA_POD_CHOICE_RANGE_Int(CURSOR_META_SIZE(64, 64), CURSOR_META_SIZE(1, 1),
                                                          CURSOR_META_SIZE(1024, 1024)));
    p_pw_stream_update_params(s->stream, params, 2);
}

static void stream_update_cursor(struct capture_stream *s, struct spa_buffer *buffer)
{
    UINT area_w = s->rect.right - s->rect.left, area_h = s->rect.bottom - s->rect.top;
    struct spa_meta_cursor *cursor;

    if (!s->have_format || !s->format.size.width || !s->format.size.height) return;
    if (!(cursor = spa_buffer_find_meta_data(buffer, SPA_META_Cursor, sizeof(*cursor)))) return;
    if (!spa_meta_cursor_is_valid(cursor)) return;  /* not on this stream's screen */

    pthread_mutex_lock(&capture_mutex);
    capture_cursor.x = s->rect.left + (INT64)cursor->position.x * area_w / s->format.size.width;
    capture_cursor.y = s->rect.top + (INT64)cursor->position.y * area_h / s->format.size.height;
    capture_cursor_valid = TRUE;
    pthread_mutex_unlock(&capture_mutex);
}

static void stream_process(void *data)
{
    struct capture_stream *s = data;
    struct pw_buffer *buffer = NULL, *next, *old;
    struct spa_data *d;

    /* Only the newest frame matters, but every buffer may move the pointer. */
    while ((next = p_pw_stream_dequeue_buffer(s->stream)))
    {
        stream_update_cursor(s, next->buffer);
        if (buffer) p_pw_stream_queue_buffer(s->stream, buffer);
        buffer = next;
    }
    if (!buffer) return;

    d = &buffer->buffer->datas[0];
    /* Cursor-only updates carry no image. */
    if (!d->data || !d->chunk || !d->chunk->size || (d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED))
    {
        p_pw_stream_queue_buffer(s->stream, buffer);
        return;
    }

    pthread_mutex_lock(&capture_mutex);
    old = s->held;
    s->held = buffer;
    pthread_cond_broadcast(&capture_cond);
    pthread_mutex_unlock(&capture_mutex);
    if (old) p_pw_stream_queue_buffer(s->stream, old);
}

static void stream_state_changed(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
    struct capture_stream *s = data;

    THREAD_TRACE("stream %u: state %d -> %d %s\n", s->node_id, old, state, error ? error : "");
}

static const struct pw_stream_events stream_events =
{
    PW_VERSION_STREAM_EVENTS,
    .state_changed = stream_state_changed,
    .param_changed = stream_param_changed,
    .process = stream_process,
};

static void disconnect_streams(void);

static BOOL connect_streams(int fd)
{
    unsigned int i, connected = 0;

    if (!(pw_loop = p_pw_thread_loop_new("wine-screencast", NULL))) goto failed;
    if (!(pw_context = p_pw_context_new(p_pw_thread_loop_get_loop(pw_loop), NULL, 0))) goto failed;
    if (p_pw_thread_loop_start(pw_loop) < 0) goto failed;

    p_pw_thread_loop_lock(pw_loop);
    if (!(pw_core = p_pw_context_connect_fd(pw_context, fd, NULL, 0)))
    {
        fd = -1;  /* closed by PipeWire */
        p_pw_thread_loop_unlock(pw_loop);
        goto failed;
    }
    fd = -1;

    for (i = 0; i < capture_stream_count; i++)
    {
        struct capture_stream *s = &capture_streams[i];
        uint8_t buffer[1024];
        struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
        const struct spa_pod *params[1];

        s->stream = p_pw_stream_new(pw_core, "Wine screen capture",
                                    p_pw_properties_new(PW_KEY_MEDIA_TYPE, "Video",
                                                        PW_KEY_MEDIA_CATEGORY, "Capture",
                                                        PW_KEY_MEDIA_ROLE, "Screen", NULL));
        if (!s->stream) continue;
        p_pw_stream_add_listener(s->stream, &s->listener, &stream_events, s);

        /* 32-bit formats only, so frames copy straight into a 32-bpp DIB. No
         * modifiers are offered, so the compositor sends shared memory. */
        params[0] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
                SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
                SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
                SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
                                                                SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx,
                                                                SPA_VIDEO_FORMAT_RGBA),
                SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(
                        &SPA_RECTANGLE(s->rect.right - s->rect.left, s->rect.bottom - s->rect.top),
                        &SPA_RECTANGLE(1, 1), &SPA_RECTANGLE(16384, 16384)),
                SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(
                        &SPA_FRACTION(30, 1), &SPA_FRACTION(0, 1), &SPA_FRACTION(120, 1)));

        if (p_pw_stream_connect(s->stream, PW_DIRECTION_INPUT, s->node_id,
                                PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, params, 1) < 0)
        {
            WARN("stream %u: cannot connect\n", s->node_id);
            continue;
        }
        connected++;
    }
    p_pw_thread_loop_unlock(pw_loop);
    if (connected) return TRUE;

failed:
    if (fd != -1) close(fd);
    WARN("cannot connect to the screen streams\n");
    disconnect_streams();
    return FALSE;
}

static void disconnect_streams(void)
{
    unsigned int i;

    if (pw_loop)
    {
        p_pw_thread_loop_lock(pw_loop);
        for (i = 0; i < capture_stream_count; i++)
        {
            struct capture_stream *s = &capture_streams[i];

            if (!s->stream) continue;
            if (s->held) p_pw_stream_queue_buffer(s->stream, s->held);
            s->held = NULL;
            p_pw_stream_disconnect(s->stream);
            p_pw_stream_destroy(s->stream);
        }
        if (pw_core) p_pw_core_disconnect(pw_core);
        p_pw_thread_loop_unlock(pw_loop);
        p_pw_thread_loop_stop(pw_loop);
    }
    if (pw_context) p_pw_context_destroy(pw_context);
    if (pw_loop) p_pw_thread_loop_destroy(pw_loop);
    pw_core = NULL;
    pw_context = NULL;
    pw_loop = NULL;
    memset(capture_streams, 0, sizeof(capture_streams));
    capture_stream_count = 0;
    capture_cursor_valid = FALSE;
}

/**********************************************************************
 *          Capture session
 */

/* End the session once nothing has read the screen for a while, so that the
 * desktop stops showing that the screen is shared. Not a Wine thread. */
static void *watchdog_thread(void *arg)
{
    struct timespec deadline;

    pthread_mutex_lock(&capture_mutex);
    for (;;)
    {
        UINT64 last = (UINT64)capture_last_read.tv_sec * 1000 + capture_last_read.tv_nsec / 1000000;

        if (monotonic_ms() - last >= IDLE_STOP_MS) break;
        deadline_after(&deadline, 1000);
        pthread_cond_timedwait(&capture_cond, &capture_mutex, &deadline);
    }
    capture_state = CAPTURE_STOPPING;
    pthread_mutex_unlock(&capture_mutex);

    /* Not under capture_mutex: the stream callbacks take it. */
    THREAD_TRACE("stopping after %u ms without reads\n", IDLE_STOP_MS);
    disconnect_streams();
    close_portal();

    pthread_mutex_lock(&capture_mutex);
    capture_state = CAPTURE_IDLE;
    pthread_cond_broadcast(&capture_cond);
    pthread_mutex_unlock(&capture_mutex);
    return NULL;
}

/* Runs on the reading thread, a Wine thread: the portal calls block while the
 * user answers the chooser, which is what the read has to wait for anyway. */
static BOOL start_capture(void)
{
    pthread_attr_t attr;
    pthread_t thread;
    int fd;

    TRACE("starting screen capture for %s\n", debugstr_a(process_name));
    if ((fd = open_portal()) == -1 || !connect_streams(fd))
    {
        close_portal();
        memset(capture_streams, 0, sizeof(capture_streams));
        capture_stream_count = 0;
        return FALSE;
    }

    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&thread, &attr, watchdog_thread, NULL))
    {
        pthread_attr_destroy(&attr);
        disconnect_streams();
        close_portal();
        return FALSE;
    }
    pthread_attr_destroy(&attr);
    return TRUE;
}

/* Starting a capture shows the portal's chooser. Allow it for reads that are
 * a screenshot, a recording or a colour pick, not for the other small reads
 * some UI code makes (saving what is under a drag image, for example), where
 * a sudden screen sharing prompt would be wrong. */
static BOOL capture_allowed(const RECT *rect)
{
    RECT output, virtual_rect = NtUserGetVirtualScreenRect(MDT_RAW_DPI);
    HMONITOR monitor;
    MONITORINFO info = {.cbSize = sizeof(info)};

    if (process_name && !strcmp(process_name, "msosrec.exe")) return TRUE;
    /* An eyedropper reads a few pixels under the pointer, over a window of
     * its own. Office reads one pixel in a corner while exporting a PDF,
     * which is no pick. Where the pointer is, is known only over our windows. */
    if ((rect->right - rect->left) * (rect->bottom - rect->top) <= 16)
    {
        UINT context;
        HWND focused;
        BOOL ret;
        POINT pt;

        pthread_mutex_lock(&process_wayland.pointer.mutex);
        focused = process_wayland.pointer.focused_hwnd;
        pthread_mutex_unlock(&process_wayland.pointer.mutex);
        if (!focused) return FALSE;

        context = NtUserSetThreadDpiAwarenessContext(NTUSER_DPI_PER_MONITOR_AWARE);
        ret = NtUserGetCursorPos(&pt) && pt.x >= rect->left - 2 && pt.x < rect->right + 2 &&
              pt.y >= rect->top - 2 && pt.y < rect->bottom + 2;
        NtUserSetThreadDpiAwarenessContext(context);
        return ret;
    }
    /* A read of a whole monitor, or more, is a screenshot. */
    if (!intersect_rect(&output, rect, &virtual_rect)) return FALSE;
    monitor = NtUserMonitorFromRect(&output, MONITOR_DEFAULTTONEAREST);
    if (!NtUserGetMonitorInfo(monitor, &info)) return FALSE;
    return intersect_rect(&output, &output, &info.rcMonitor) && EqualRect(&output, &info.rcMonitor);
}

static void copy_stream(const struct capture_stream *s, const RECT *rect, BYTE *dst, UINT dst_stride)
{
    const struct spa_data *d = &s->held->buffer->datas[0];
    UINT src_w = s->format.size.width, src_h = s->format.size.height;
    UINT area_w = s->rect.right - s->rect.left, area_h = s->rect.bottom - s->rect.top;
    UINT stride = d->chunk->stride ? d->chunk->stride : src_w * 4;
    BOOL swap = s->format.format == SPA_VIDEO_FORMAT_RGBx || s->format.format == SPA_VIDEO_FORMAT_RGBA;
    const BYTE *src = (const BYTE *)d->data + d->chunk->offset;
    RECT part;
    int x, y;

    if (!intersect_rect(&part, rect, &s->rect)) return;
    if (stride < src_w * 4 || d->chunk->offset > d->maxsize ||
        (UINT64)stride * src_h > d->maxsize - d->chunk->offset) return;

    for (y = part.top; y < part.bottom; y++)
    {
        UINT sy = (UINT64)(y - s->rect.top) * src_h / area_h;
        const BYTE *row = src + (size_t)sy * stride;
        BYTE *out = dst + (size_t)(y - rect->top) * dst_stride + (part.left - rect->left) * 4;

        if (src_w == area_w && !swap)
        {
            memcpy(out, row + (part.left - s->rect.left) * 4, (part.right - part.left) * 4);
            continue;
        }
        for (x = part.left; x < part.right; x++, out += 4)
        {
            const BYTE *p = row + (size_t)((UINT64)(x - s->rect.left) * src_w / area_w) * 4;
            out[0] = swap ? p[2] : p[0];
            out[1] = p[1];
            out[2] = swap ? p[0] : p[2];
            out[3] = 0;
        }
    }
}

static BOOL screencast_read(const RECT *rect, BYTE *dst, UINT stride)
{
    struct timespec deadline;
    BOOL covered = FALSE, ret = FALSE, have_frame, allowed;
    unsigned int i;

    /* Not under capture_mutex: it may ask for the cursor position, which can
     * come from the capture. Only needed to start one. */
    allowed = capture_state == CAPTURE_IDLE && capture_allowed(rect);

    pthread_mutex_lock(&capture_mutex);
    clock_gettime(CLOCK_MONOTONIC, &capture_last_read);

    while (capture_state == CAPTURE_STOPPING)
        pthread_cond_wait(&capture_cond, &capture_mutex);

    if (capture_state == CAPTURE_IDLE)
    {
        BOOL ok;

        if (!allowed) goto done;
        capture_state = CAPTURE_STARTING;
        pthread_mutex_unlock(&capture_mutex);
        ok = start_capture();
        pthread_mutex_lock(&capture_mutex);
        /* A refused or failed request is not repeated for every frame. */
        capture_state = ok ? CAPTURE_RUNNING : CAPTURE_FAILED;
        /* The user may have taken a while in the chooser. */
        clock_gettime(CLOCK_MONOTONIC, &capture_last_read);
        pthread_cond_broadcast(&capture_cond);
    }

    deadline_after(&deadline, START_WAIT_MS);
    while (capture_state == CAPTURE_STARTING)
        if (pthread_cond_timedwait(&capture_cond, &capture_mutex, &deadline) == ETIMEDOUT) break;
    if (capture_state != CAPTURE_RUNNING) goto done;

    deadline_after(&deadline, FIRST_FRAME_WAIT_MS);
    for (;;)
    {
        for (i = 0, have_frame = FALSE; i < capture_stream_count; i++)
            if (capture_streams[i].held && capture_streams[i].have_format) have_frame = TRUE;
        if (have_frame || capture_state != CAPTURE_RUNNING) break;
        if (pthread_cond_timedwait(&capture_cond, &capture_mutex, &deadline) == ETIMEDOUT) break;
    }
    if (!have_frame || capture_state != CAPTURE_RUNNING) goto done;

    for (i = 0; i < capture_stream_count; i++)
    {
        RECT part;
        if (intersect_rect(&part, rect, &capture_streams[i].rect) && EqualRect(&part, rect)) covered = TRUE;
    }
    /* Areas no stream shows are black. */
    if (!covered) memset(dst, 0, (size_t)stride * (rect->bottom - rect->top));
    for (i = 0; i < capture_stream_count; i++)
    {
        const struct capture_stream *s = &capture_streams[i];
        if (s->held && s->have_format) copy_stream(s, rect, dst, stride);
    }
    ret = TRUE;

done:
    pthread_mutex_unlock(&capture_mutex);
    return ret;
}

static void init_capture(void)
{
    pthread_condattr_t attr;

    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&capture_cond, &attr);
    pthread_condattr_destroy(&attr);
    thread_trace = TRACE_ON(screencast);
    if (!load_libraries()) capture_state = CAPTURE_FAILED;
}

static void free_capture_bits(struct gdi_image_bits *bits)
{
    free(bits->ptr);
}

#endif /* WAYLAND_SCREENCAST */

/* The pointer position from a running screen capture. */
BOOL wayland_screencast_cursor_pos(POINT *pos)
{
#ifdef WAYLAND_SCREENCAST
    BOOL ret;

    pthread_mutex_lock(&capture_mutex);
    if ((ret = capture_state == CAPTURE_RUNNING && capture_cursor_valid)) *pos = capture_cursor;
    pthread_mutex_unlock(&capture_mutex);
    return ret;
#else
    return FALSE;
#endif
}

/***********************************************************************
 *           WAYLAND_GetImage
 *
 * win32u calls this for reads from a DC of the whole screen, as the driver
 * has no DCs of its own. The source rectangle is in screen coordinates.
 */
DWORD WAYLAND_GetImage(PHYSDEV dev, BITMAPINFO *info, struct gdi_image_bits *bits,
                       struct bitblt_coords *src)
{
#ifdef WAYLAND_SCREENCAST
    static pthread_once_t init_once = PTHREAD_ONCE_INIT;
    RECT rect = src->visrect;
    UINT width = rect.right - rect.left, height = rect.bottom - rect.top, stride = width * 4;
    BYTE *ptr;

    TRACE("%s\n", wine_dbgstr_rect(&rect));
    pthread_once(&init_once, init_capture);
    if (capture_state == CAPTURE_FAILED) return ERROR_NOT_SUPPORTED;

    info->bmiHeader.biSize = sizeof(info->bmiHeader);
    info->bmiHeader.biPlanes = 1;
    info->bmiHeader.biBitCount = 32;
    info->bmiHeader.biCompression = BI_RGB;
    info->bmiHeader.biXPelsPerMeter = 0;
    info->bmiHeader.biYPelsPerMeter = 0;
    info->bmiHeader.biClrUsed = 0;
    info->bmiHeader.biClrImportant = 0;
    if (!bits) return ERROR_SUCCESS;  /* just querying the format */

    if (!width || !height) return ERROR_INVALID_PARAMETER;
    if (!(ptr = malloc((size_t)stride * height))) return ERROR_OUTOFMEMORY;
    if (!screencast_read(&rect, ptr, stride))
    {
        free(ptr);
        return ERROR_NOT_SUPPORTED;
    }

    info->bmiHeader.biWidth = width;
    info->bmiHeader.biHeight = -height;
    info->bmiHeader.biSizeImage = stride * height;
    bits->ptr = ptr;
    bits->is_copy = TRUE;
    bits->free = free_capture_bits;
    /* make the source rectangle relative to the returned bits */
    src->x -= rect.left;
    src->y -= rect.top;
    OffsetRect(&src->visrect, -rect.left, -rect.top);
    return ERROR_SUCCESS;
#else
    return ERROR_NOT_SUPPORTED;
#endif
}
