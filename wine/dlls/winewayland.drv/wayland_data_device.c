/*
 * Wayland clipboard
 *
 * Copyright 2025 Alexandros Frantzis for Collabora Ltd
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

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <unistd.h>

#include "waylanddrv.h"
#include "shlobj.h"
#include "wine/unixlib.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(clipboard);

/* A special MIME type we mark our data offers with, so we can detect that
 * they are coming from us. */
#define WINEWAYLAND_TAG_MIME_TYPE "application/x.winewayland.tag"

struct data_device_format
{
    const char *mime_type;
    UINT clipboard_format;
    const WCHAR *register_name;
    void *(*export)(void *data, size_t size, size_t *ret_size);
    void *(*import)(void *data, size_t size, size_t *ret_size);
};

enum data_offer_kind { DATA_OFFER_CORE, DATA_OFFER_EXT, DATA_OFFER_WLR };

struct wayland_data_offer
{
    enum data_offer_kind kind;
    union
    {
        struct ext_data_control_offer_v1 *ext_data_control_offer_v1;
        struct zwlr_data_control_offer_v1 *zwlr_data_control_offer_v1;
        struct wl_data_offer *wl_data_offer;
    };
    struct wl_array types;
};

static HWND clipboard_hwnd;
static const WCHAR rich_text_formatW[] = {'R','i','c','h',' ','T','e','x','t',' ','F','o','r','m','a','t',0};
static const WCHAR pngW[] = {'P','N','G',0};
static const WCHAR jfifW[] = {'J','F','I','F',0};
static const WCHAR gifW[] = {'G','I','F',0};
static const WCHAR image_svg_xmlW[] = {'i','m','a','g','e','/','s','v','g','+','x','m','l',0};
static const WCHAR html_formatW[] = {'H','T','M','L',' ','F','o','r','m','a','t',0};

/* Normalize the MIME type string by skipping inconsequential characters,
 * such as spaces and double quotes, and convert to lower case. */
static char *normalize_mime_type(const char *mime_type)
{
    char *new_mime_type;
    const char *cur_read;
    char *cur_write;
    size_t new_mime_len = 0;

    for (cur_read = mime_type; *cur_read != '\0'; ++cur_read)
    {
        if (*cur_read != ' ' && *cur_read != '"')
            new_mime_len++;
    }

    new_mime_type = malloc(new_mime_len + 1);
    if (!new_mime_type) return NULL;

    for (cur_read = mime_type, cur_write = new_mime_type; *cur_read != '\0'; ++cur_read)
    {
        if (*cur_read != ' ' && *cur_read != '"')
            *cur_write++ = tolower(*cur_read);
    }

    *cur_write = '\0';

    return new_mime_type;
}

static void write_all(int fd, const void *buf, size_t count)
{
    size_t nwritten = 0;
    ssize_t ret;

    while (nwritten < count)
    {
        ret = write(fd, (const char*)buf + nwritten, count - nwritten);
        if (ret == -1 && errno != EINTR) break;
        else if (ret > 0) nwritten += ret;
    }

    if (nwritten < count)
    {
        WARN("Failed to write all clipboard data, had %zu bytes, wrote %zu bytes\n",
             count, nwritten);
    }
}

static void *read_all(int fd, size_t *size_out)
{
    size_t buffer_size = 4096;
    int total = 0;
    unsigned char *buffer;
    int nread;

    if (!(buffer = malloc(buffer_size)))
    {
        ERR("failed to allocate read buffer\n");
        goto out;
    }

    do
    {
        nread = read(fd, buffer + total, buffer_size - total);
        if (nread == -1 && errno != EINTR)
        {
            TRACE("failed to read from fd (errno: %d)\n", errno);
            total = 0;
            goto out;
        }
        else if (nread > 0)
        {
            total += nread;
            if (total == buffer_size)
            {
                unsigned char *new_buffer;
                buffer_size *= 2;
                new_buffer = realloc(buffer, buffer_size);
                if (!new_buffer)
                {
                    ERR("failed to reallocate read buffer\n");
                    total = 0;
                    goto out;
                }
                buffer = new_buffer;
            }
        }
    } while (nread > 0);

    TRACE("read %d bytes\n", total);

out:
    if (total == 0 && buffer != NULL)
    {
        free(buffer);
        buffer = NULL;
    }
    *size_out = total;
    return buffer;
}

static void *export_unicode_text(void *data, size_t size, size_t *ret_size)
{
    const WCHAR *text = data;
    DWORD byte_count;
    size_t len = 0;
    char *bytes;

    /* Wayland apps expect strings to not be zero-terminated. The text ends
     * at its first null character: clipboard memory is often larger than the
     * string (Word's is), and the rest would reach the other application. */
    while (len < size / sizeof(WCHAR) && text[len]) len++;
    size = len * sizeof(WCHAR);

    RtlUnicodeToUTF8N(NULL, 0, &byte_count, data, size);
    if (!(bytes = malloc(byte_count))) return NULL;
    RtlUnicodeToUTF8N(bytes, byte_count, &byte_count, data, size);

    *ret_size = byte_count;
    return bytes;
}

/* Windows' "HTML Format" is UTF-8 HTML after a header of byte offsets. Export
 * the whole document when the header has it: Office keeps its styles in the
 * head, so the fragment alone loses most formatting in Linux applications. */
static void *export_html(void *data, size_t size, size_t *ret_size)
{
    size_t start_html = 0, end_html = 0, start = 0, end = 0;
    const char *p = data, *data_end = (const char *)data + size;
    char *ret;

    while (p < data_end && *p && *p != '<')
    {
        if (data_end - p > 10 && !strncmp(p, "StartHTML:", 10)) start_html = strtoul(p + 10, NULL, 10);
        else if (data_end - p > 8 && !strncmp(p, "EndHTML:", 8)) end_html = strtoul(p + 8, NULL, 10);
        else if (data_end - p > 14 && !strncmp(p, "StartFragment:", 14)) start = strtoul(p + 14, NULL, 10);
        else if (data_end - p > 12 && !strncmp(p, "EndFragment:", 12)) end = strtoul(p + 12, NULL, 10);
        while (p < data_end && *p && *p != '\r' && *p != '\n') p++;
        while (p < data_end && (*p == '\r' || *p == '\n')) p++;
    }
    if (start_html && start_html < end_html && end_html <= size)
    {
        start = start_html;
        end = end_html;
    }
    if (!start || start >= end || end > size) return NULL;
    if (!(ret = malloc(end - start))) return NULL;
    memcpy(ret, (char *)data + start, end - start);
    *ret_size = end - start;
    return ret;
}

static void *import_html(void *data, size_t size, size_t *ret_size)
{
    static const char header[] =
        "Version:0.9\n"
        "StartHTML:0000000100\n"
        "EndHTML:%010lu\n"
        "StartFragment:%010lu\n"
        "EndFragment:%010lu\n"
        "<!--StartFragment-->";
    static const char trailer[] = "\n<!--EndFragment-->";
    size_t len = strlen(header) + 12, total; /* 3 * 4 more characters for %010lu */
    char *text = NULL, *ret, *p;

    /* Firefox uses UTF-16LE with a byte order mark; convert to UTF-8 without it. */
    if (size >= sizeof(WCHAR) && ((const WCHAR *)data)[0] == 0xfeff)
    {
        DWORD utf8_size;

        RtlUnicodeToUTF8N(NULL, 0, &utf8_size, (const WCHAR *)data + 1, size - sizeof(WCHAR));
        if (!(text = malloc(utf8_size))) return NULL;
        RtlUnicodeToUTF8N(text, utf8_size, &utf8_size, (const WCHAR *)data + 1, size - sizeof(WCHAR));
        data = text;
        size = utf8_size;
    }

    total = len + size + sizeof(trailer);
    if ((ret = malloc(total)))
    {
        p = ret + sprintf(ret, header, (unsigned long)(total - 1), (unsigned long)len,
                          (unsigned long)(len + size + 1) /* include the final \n in the data */);
        memcpy(p, data, size);
        strcpy(p + size, trailer);
        *ret_size = total;
    }
    free(text);
    return ret;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* file:///home/user/My%20File.docx (or file://localhost/...) -> Z:\home\user\My File.docx */
static WCHAR *dos_path_from_uri(const char *uri, size_t len)
{
    char *path, *dst;
    const char *src = uri, *end = uri + len;
    WCHAR *ret = NULL;

    if (len < 7 || strncmp(uri, "file://", 7)) return NULL;
    src += 7;
    if (src < end && *src != '/')  /* host name */
    {
        while (src < end && *src != '/') src++;
    }
    if (!(path = malloc(end - src + 1))) return NULL;
    for (dst = path; src < end; src++)
    {
        if (*src == '%' && end - src > 2 && hex_value(src[1]) >= 0 && hex_value(src[2]) >= 0)
        {
            *dst++ = hex_value(src[1]) * 16 + hex_value(src[2]);
            src += 2;
        }
        else *dst++ = *src;
    }
    *dst = 0;
    if (ntdll_get_dos_file_name(path, &ret, FILE_OPEN)) ret = NULL;
    free(path);
    return ret;
}

/* text/uri-list (one URI per line, "#" comments) -> CF_HDROP */
static void *import_uri_list(void *data, size_t size, size_t *ret_size)
{
    const char *line = data, *end = (const char *)data + size, *eol;
    size_t total = 0, capacity = 1024, len;
    WCHAR *paths, *path, *grown;
    DROPFILES *drop = NULL;

    if (!(paths = malloc(capacity * sizeof(WCHAR)))) return NULL;
    for (; line < end; line = eol + 1)
    {
        if (!(eol = memchr(line, '\n', end - line))) eol = end;
        len = eol - line;
        if (len && line[len - 1] == '\r') len--;
        if (!len || line[0] == '#') continue;
        if (!(path = dos_path_from_uri(line, len))) continue;
        len = wcslen(path) + 1;
        if (total + len + 1 > capacity)
        {
            capacity = 2 * (total + len + 1);
            if (!(grown = realloc(paths, capacity * sizeof(WCHAR))))
            {
                free(path);
                break;
            }
            paths = grown;
        }
        memcpy(paths + total, path, len * sizeof(WCHAR));
        total += len;
        free(path);
    }
    if (total)
    {
        paths[total++] = 0;
        *ret_size = sizeof(*drop) + total * sizeof(WCHAR);
        if ((drop = calloc(1, *ret_size)))
        {
            drop->pFiles = sizeof(*drop);
            drop->fWide = TRUE;
            memcpy(drop + 1, paths, total * sizeof(WCHAR));
        }
    }
    free(paths);
    return drop;
}

/* CF_HDROP -> text/uri-list */
static void *export_uri_list(void *data, size_t size, size_t *ret_size)
{
    static const char hex[] = "0123456789ABCDEF";
    const DROPFILES *drop = data;
    const WCHAR *path;
    size_t total = 0, capacity = 1024, needed;
    char *ret, *grown, *unix_name, *p;

    if (size < sizeof(*drop) || drop->pFiles >= size || !drop->fWide) return NULL;
    if (!(ret = malloc(capacity))) return NULL;
    for (path = (const WCHAR *)((const char *)data + drop->pFiles);
         (const char *)path < (const char *)data + size && *path; path += wcslen(path) + 1)
    {
        if (ntdll_get_unix_file_name(path, &unix_name, FILE_OPEN)) continue;
        needed = total + 7 + 3 * strlen(unix_name) + 3;
        if (needed > capacity)
        {
            capacity = 2 * needed;
            if (!(grown = realloc(ret, capacity)))
            {
                free(unix_name);
                break;
            }
            ret = grown;
        }
        memcpy(ret + total, "file://", 7);
        total += 7;
        for (p = unix_name; *p; p++)
        {
            unsigned char c = *p;
            if (c <= ' ' || c >= 0x7f || strchr("%#?\"<>[]^`{|}", c))
            {
                ret[total++] = '%';
                ret[total++] = hex[c >> 4];
                ret[total++] = hex[c & 15];
            }
            else ret[total++] = c;
        }
        memcpy(ret + total, "\r\n", 2);
        total += 2;
        free(unix_name);
    }
    if (!total)
    {
        free(ret);
        return NULL;
    }
    *ret_size = total;
    return ret;
}

static void *export_data(void *data, size_t size, size_t *ret_size)
{
    *ret_size = size;
    return data;
}

static void *import_unicode_text(void *data, size_t size, size_t *ret_size)
{
    DWORD wsize;
    WCHAR *ret;

    RtlUTF8ToUnicodeN(NULL, 0, &wsize, data, size);
    if (!(ret = malloc(wsize + sizeof(WCHAR)))) return NULL;
    RtlUTF8ToUnicodeN(ret, wsize, &wsize, data, size);
    ret[wsize / sizeof(WCHAR)] = 0;

    *ret_size = wsize + sizeof(WCHAR);

    return ret;
}

static void *import_data(void *data, size_t size, size_t *ret_size)
{
    *ret_size = size;
    return data;
}

/* Order is important. When selecting a mime-type for a clipboard format we
 * will choose the first entry that matches the specified clipboard format. */
static struct data_device_format supported_formats[] =
{
    {"text/plain;charset=utf-8", CF_UNICODETEXT, NULL, export_unicode_text, import_unicode_text},
    /* Some applications offer or request only text/plain, which is UTF-8 on Wayland. */
    {"text/plain", CF_UNICODETEXT, NULL, export_unicode_text, import_unicode_text},
    {"text/html", 0, html_formatW, export_html, import_html},
    {"text/uri-list", CF_HDROP, NULL, export_uri_list, import_uri_list},
    {"text/rtf", 0, rich_text_formatW, export_data, import_data},
    {"image/tiff", CF_TIFF, NULL, export_data, import_data},
    {"image/png", 0, pngW, export_data, import_data},
    {"image/jpeg", 0, jfifW, export_data, import_data},
    {"image/gif", 0, gifW, export_data, import_data},
    {"image/svg+xml", 0, image_svg_xmlW, export_data, import_data},
    {"application/x-riff", CF_RIFF, NULL, export_data, import_data},
    {"audio/wav", CF_WAVE, NULL, export_data, import_data},
    {"audio/x-wav", CF_WAVE, NULL, export_data, import_data},
    {NULL, 0, NULL},
};

static BOOL string_array_contains(struct wl_array *array, const char *str)
{
    char **p;

    wl_array_for_each(p, array)
        if (!strcmp(*p, str)) return TRUE;

    return FALSE;
}

static struct data_device_format *data_device_format_for_clipboard_format(UINT clipboard_format,
                                                                          struct wl_array *types)
{
    struct data_device_format *format;

    for (format = supported_formats; format->mime_type; ++format)
    {
        if (format->clipboard_format == clipboard_format &&
            (!types || string_array_contains(types, format->mime_type)))
        {
            return format;
        }
    }

    return NULL;
}

static struct data_device_format *data_device_format_for_mime_type(const char *mime)
{
    struct data_device_format *format;

    for (format = supported_formats; format->mime_type; ++format)
    {
        if (!strcmp(mime, format->mime_type)) return format;
    }

    return NULL;
}

static ATOM register_clipboard_format(const WCHAR *name)
{
    UNICODE_STRING name_str;
    RtlInitUnicodeString(&name_str, name);
    return NtUserRegisterWindowMessage(&name_str);
}

/**********************************************************************
 *          zwlr_data_control_source_v1 handling
 */

static void wayland_data_source_export(struct data_device_format *format, int fd)
{
    struct get_clipboard_params params = { .data_only = TRUE, .size = 1024 };
    void *exported = NULL;
    size_t exported_size;

    TRACE("format=%u => mime=%s\n", format->clipboard_format, format->mime_type);

    if (!NtUserOpenClipboard(clipboard_hwnd, 0))
    {
        TRACE("failed to open clipboard for export\n");
        return;
    }

    for (;;)
    {
        if (!(params.data = malloc(params.size))) break;
        if (NtUserGetClipboardData(format->clipboard_format, &params))
        {
            exported = format->export(params.data, params.size, &exported_size);
            break;
        }
        if (!params.data_size) break;
        free(params.data);
        params.size = params.data_size;
        params.data_size = 0;
    }

    NtUserCloseClipboard();
    if (exported) write_all(fd, exported, exported_size);

    if (exported != params.data) free(exported);
    free(params.data);
}

static void send_clipboard_data(const char *mime_type, int32_t fd)
{
    struct data_device_format *format;
    char *normalized;

    if ((normalized = normalize_mime_type(mime_type)))
    {
        if ((format = data_device_format_for_mime_type(normalized))) wayland_data_source_export(format, fd);
        free(normalized);
    }
    close(fd);
}

static void data_control_source_send(void *data, struct zwlr_data_control_source_v1 *source,
                                     const char *mime_type, int32_t fd)
{
    send_clipboard_data(mime_type, fd);
}

static void data_control_source_cancelled(void *data,
                                          struct zwlr_data_control_source_v1 *source)
{
    struct wayland_data_device *data_device = data;

    pthread_mutex_lock(&data_device->mutex);
    zwlr_data_control_source_v1_destroy(source);
    if (source == data_device->control_source) data_device->control_source = NULL;
    pthread_mutex_unlock(&data_device->mutex);
}

static const struct zwlr_data_control_source_v1_listener data_control_source_listener =
{
    data_control_source_send,
    data_control_source_cancelled,
};

static void ext_source_send(void *data, struct ext_data_control_source_v1 *source,
                            const char *mime_type, int32_t fd)
{
    send_clipboard_data(mime_type, fd);
}

static void ext_source_cancelled(void *data, struct ext_data_control_source_v1 *source)
{
    struct wayland_data_device *data_device = data;

    pthread_mutex_lock(&data_device->mutex);
    ext_data_control_source_v1_destroy(source);
    if (source == data_device->control_source) data_device->control_source = NULL;
    pthread_mutex_unlock(&data_device->mutex);
}

static const struct ext_data_control_source_v1_listener ext_source_listener =
{
    ext_source_send,
    ext_source_cancelled,
};

/**********************************************************************
 *          zwlr_data_control_offer_v1 handling
 */

static void add_offer_mime(struct wayland_data_offer *data_offer, const char *type)
{
    char *normalized;
    const char **p;

    if (!(normalized = normalize_mime_type(type))) return;
    if ((p = wl_array_add(&data_offer->types, sizeof(*p)))) *p = normalized;
    else free(normalized);
}

static void data_control_offer_offer(void *data, struct zwlr_data_control_offer_v1 *offer, const char *type)
{
    add_offer_mime(data, type);
}

static const struct zwlr_data_control_offer_v1_listener data_control_offer_listener =
{
    data_control_offer_offer,
};

static void data_offer_offer(void *data, struct wl_data_offer *wl_data_offer, const char *type)
{
    add_offer_mime(data, type);
}

static const struct wl_data_offer_listener data_offer_listener =
{
    data_offer_offer,
};

static void ext_offer_offer(void *data, struct ext_data_control_offer_v1 *offer, const char *type)
{
    add_offer_mime(data, type);
}

static const struct ext_data_control_offer_v1_listener ext_offer_listener = {ext_offer_offer};

static void wayland_data_offer_create(enum data_offer_kind kind, void *offer_proxy)
{
    struct wayland_data_offer *data_offer;

    if (!(data_offer = calloc(1, sizeof(*data_offer))))
    {
        ERR("Failed to allocate memory for data offer\n");
        return;
    }

    wl_array_init(&data_offer->types);
    data_offer->kind = kind;
    if (kind == DATA_OFFER_EXT)
    {
        data_offer->ext_data_control_offer_v1 = offer_proxy;
        ext_data_control_offer_v1_add_listener(offer_proxy, &ext_offer_listener, data_offer);
    }
    else if (kind == DATA_OFFER_WLR)
    {
        data_offer->zwlr_data_control_offer_v1 = offer_proxy;
        zwlr_data_control_offer_v1_add_listener(data_offer->zwlr_data_control_offer_v1,
                                                &data_control_offer_listener, data_offer);
    }
    else
    {
        data_offer->wl_data_offer = offer_proxy;
        wl_data_offer_add_listener(data_offer->wl_data_offer, &data_offer_listener,
                                   data_offer);

    }
}

static void wayland_data_offer_destroy(struct wayland_data_offer *data_offer)
{
    char **p;

    if (data_offer->kind == DATA_OFFER_EXT)
        ext_data_control_offer_v1_destroy(data_offer->ext_data_control_offer_v1);
    else if (data_offer->kind == DATA_OFFER_WLR)
        zwlr_data_control_offer_v1_destroy(data_offer->zwlr_data_control_offer_v1);
    else
        wl_data_offer_destroy(data_offer->wl_data_offer);
    wl_array_for_each(p, &data_offer->types)
        free(*p);
    wl_array_release(&data_offer->types);
    free(data_offer);
}

static int wayland_data_offer_get_import_fd(struct wayland_data_offer *data_offer,
                                            const char *mime_type)
{
    int data_pipe[2];

#if HAVE_PIPE2
    if (pipe2(data_pipe, O_CLOEXEC) == -1)
#endif
    {
        if (pipe(data_pipe) == -1)
        {
            ERR("failed to create clipboard data pipe\n");
            return -1;
        }
        fcntl(data_pipe[0], F_SETFD, FD_CLOEXEC);
        fcntl(data_pipe[1], F_SETFD, FD_CLOEXEC);
    }

    if (data_offer->kind == DATA_OFFER_EXT)
    {
        ext_data_control_offer_v1_receive(data_offer->ext_data_control_offer_v1, mime_type, data_pipe[1]);
    }
    else if (data_offer->kind == DATA_OFFER_WLR)
    {
        zwlr_data_control_offer_v1_receive(data_offer->zwlr_data_control_offer_v1,
                                           mime_type, data_pipe[1]);
    }
    else
    {
        wl_data_offer_receive(data_offer->wl_data_offer, mime_type, data_pipe[1]);
    }
    close(data_pipe[1]);

    /* Flush to ensure our receive request reaches the server. */
    wl_display_flush(process_wayland.wl_display);

    return data_pipe[0];
}

static void *import_format(int fd, struct data_device_format *format, size_t *ret_size)
{
    size_t size;
    void *data, *ret;

    if (!(data = read_all(fd, &size))) return NULL;
    ret = format->import(data, size, ret_size);
    if (ret != data) free(data);
    return ret;
}

static void wayland_data_device_destroy_clipboard_data_offer(struct wayland_data_device *data_device)
{
    if (data_device->clipboard_offer) wayland_data_offer_destroy(data_device->clipboard_offer);
    data_device->clipboard_offer = NULL;
}

/**********************************************************************
 *          zwlr_data_control_device_v1 handling
 */

static void data_control_device_data_offer(
    void *data,
    struct zwlr_data_control_device_v1 *zwlr_data_control_device_v1,
    struct zwlr_data_control_offer_v1 *zwlr_data_control_offer_v1)
{
    wayland_data_offer_create(DATA_OFFER_WLR, zwlr_data_control_offer_v1);
}

static void handle_selection(struct wayland_data_device *data_device,
                             struct wayland_data_offer *data_offer)
{
    char **p;

    if (!data_offer)
    {
        TRACE("empty offer, clearing clipboard\n");
        if (NtUserOpenClipboard(clipboard_hwnd, 0))
        {
            NtUserEmptyClipboard();
            NtUserCloseClipboard();
        }
        goto done;
    }

    TRACE("updating clipboard from wayland offer\n");

    /* If this offer contains the special winewayland tag mime-type, it was sent
     * by a winewayland process to notify external wayland clients about a Wine
     * clipboard update. */
    wl_array_for_each(p, &data_offer->types)
    {
        if (!strcmp(*p, WINEWAYLAND_TAG_MIME_TYPE))
        {
            TRACE("offer sent by winewayland, ignoring\n");
            wayland_data_offer_destroy(data_offer);
            data_offer = NULL;
            goto done;
        }
    }

    if (!NtUserOpenClipboard(clipboard_hwnd, 0))
    {
        TRACE("failed to open clipboard for selection\n");
        wayland_data_offer_destroy(data_offer);
        data_offer = NULL;
        goto done;
    }

    NtUserEmptyClipboard();

    /* For each mime type, mark that we have available clipboard data. */
    wl_array_for_each(p, &data_offer->types)
    {
        struct data_device_format *format = data_device_format_for_mime_type(*p);
        if (format)
        {
            struct set_clipboard_params params = {0};
            TRACE("available clipboard format for %s => %u\n",
                  *p, format->clipboard_format);
            NtUserSetClipboardData(format->clipboard_format, 0, &params);
        }
    }

    NtUserCloseClipboard();

done:
    pthread_mutex_lock(&data_device->mutex);
    wayland_data_device_destroy_clipboard_data_offer(data_device);
    data_device->clipboard_offer = data_offer;
    pthread_mutex_unlock(&data_device->mutex);

}

static void data_control_device_selection(
    void *data,
    struct zwlr_data_control_device_v1 *zwlr_data_control_device_v1,
    struct zwlr_data_control_offer_v1 *zwlr_data_control_offer_v1)
{
    handle_selection(data,
                     zwlr_data_control_offer_v1 ?
                         zwlr_data_control_offer_v1_get_user_data(zwlr_data_control_offer_v1) :
                         NULL);
}

static void data_control_device_finished(
    void *data, struct zwlr_data_control_device_v1 *device)
{
    struct wayland_data_device *data_device = data;

    pthread_mutex_lock(&data_device->mutex);
    zwlr_data_control_device_v1_destroy(device);
    if (data_device->control_device == device) data_device->control_device = NULL;
    pthread_mutex_unlock(&data_device->mutex);
}

static const struct zwlr_data_control_device_v1_listener data_control_device_listener =
{
    data_control_device_data_offer,
    data_control_device_selection,
    data_control_device_finished,
};

static void ext_device_data_offer(void *data, struct ext_data_control_device_v1 *device,
                                  struct ext_data_control_offer_v1 *offer)
{
    wayland_data_offer_create(DATA_OFFER_EXT, offer);
}

static void ext_device_selection(void *data, struct ext_data_control_device_v1 *device,
                                 struct ext_data_control_offer_v1 *offer)
{
    handle_selection(data, offer ? ext_data_control_offer_v1_get_user_data(offer) : NULL);
}

static void ext_device_finished(void *data, struct ext_data_control_device_v1 *device)
{
    struct wayland_data_device *data_device = data;

    pthread_mutex_lock(&data_device->mutex);
    ext_data_control_device_v1_destroy(device);
    if (data_device->control_device == device) data_device->control_device = NULL;
    pthread_mutex_unlock(&data_device->mutex);
}

static void ext_device_primary_selection(void *data, struct ext_data_control_device_v1 *device,
                                         struct ext_data_control_offer_v1 *offer)
{
    struct wayland_data_offer *data_offer;

    if (!offer) return;
    if ((data_offer = ext_data_control_offer_v1_get_user_data(offer))) wayland_data_offer_destroy(data_offer);
    else ext_data_control_offer_v1_destroy(offer);
}

static const struct ext_data_control_device_v1_listener ext_device_listener =
{
    ext_device_data_offer,
    ext_device_selection,
    ext_device_finished,
    ext_device_primary_selection,
};

/**********************************************************************
 *          wl_data_source handling
 */

static void data_source_target(void *data, struct wl_data_source *source,
                               const char *mime_type)
{
}

static void data_source_send(void *data, struct wl_data_source *source,
                             const char *mime_type, int32_t fd)
{
    send_clipboard_data(mime_type, fd);
}

static void data_source_cancelled(void *data, struct wl_data_source *source)
{
    struct wayland_data_device *data_device = data;

    pthread_mutex_lock(&data_device->mutex);
    wl_data_source_destroy(source);
    if (source == data_device->wl_data_source)
        data_device->wl_data_source = NULL;
    pthread_mutex_unlock(&data_device->mutex);
}

static void data_source_dnd_drop_performed(void *data,
                                           struct wl_data_source *source)
{
}

static void data_source_dnd_finished(void *data, struct wl_data_source *source)
{
}

static void data_source_action(void *data, struct wl_data_source *source,
                               uint32_t dnd_action)
{
}

static const struct wl_data_source_listener data_source_listener =
{
    data_source_target,
    data_source_send,
    data_source_cancelled,
    data_source_dnd_drop_performed,
    data_source_dnd_finished,
    data_source_action,
};

/**********************************************************************
 *          Drag and drop into Wine windows
 *
 * The data is read when the drag enters a window, as Windows drop targets
 * expect it in DragEnter; user32 finds the target under the pointer and
 * talks OLE to it. Without wl_data_device_manager version 3 the drop is a
 * copy, which is what Office does with dropped files.
 */

static struct wayland_data_offer *dnd_offer;
static const char *dnd_mime_type; /* the type the drop accepts */
static HWND dnd_hwnd;
static uint32_t dnd_serial;

/* Like read_all, but gives up on a drag source that does not send its data. */
static void *read_all_timeout(int fd, size_t *size_out)
{
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    size_t size = 0, capacity = 4096;
    char *buffer, *grown;
    ssize_t count;

    if (!(buffer = malloc(capacity))) return NULL;
    for (;;)
    {
        if (poll(&pfd, 1, 2000) <= 0)
        {
            if (errno == EINTR) continue;
            WARN("drag source sent no data\n");
            free(buffer);
            return NULL;
        }
        if ((count = read(fd, buffer + size, capacity - size)) < 0)
        {
            if (errno == EINTR) continue;
            free(buffer);
            return NULL;
        }
        if (!count) break;
        if ((size += count) == capacity)
        {
            if (!(grown = realloc(buffer, capacity *= 2)))
            {
                free(buffer);
                return NULL;
            }
            buffer = grown;
        }
    }
    *size_out = size;
    return buffer;
}

/* The offered data in the form user32 builds its IDataObject from. */
static struct format_entry *dnd_import_formats(struct wayland_data_offer *offer, size_t *ret_size)
{
    struct format_entry *entries = NULL, *entry, *grown;
    size_t size, capacity = 0, entry_size, imported_size;
    struct data_device_format *format;
    void *data, *imported;
    BOOL have_hdrop = FALSE;
    UINT done[32], done_count = 0, i;
    char **p;
    int fd;

    *ret_size = 0;
    wl_array_for_each(p, &offer->types)
        if ((format = data_device_format_for_mime_type(*p)) && format->clipboard_format == CF_HDROP)
            have_hdrop = TRUE;

    wl_array_for_each(p, &offer->types)
    {
        if (!(format = data_device_format_for_mime_type(*p)) || !format->clipboard_format) continue;
        /* Files are dropped as files: their names as text would only confuse targets. */
        if (have_hdrop && format->clipboard_format != CF_HDROP && format->clipboard_format < CF_MAX) continue;
        for (i = 0; i < done_count; i++) if (done[i] == format->clipboard_format) break;
        if (i < done_count || done_count == ARRAY_SIZE(done)) continue;

        if ((fd = wayland_data_offer_get_import_fd(offer, *p)) < 0) continue;
        data = read_all_timeout(fd, &size);
        close(fd);
        if (!data) continue;
        imported = format->import(data, size, &imported_size);
        if (imported != data) free(data);
        if (!imported) continue;

        done[done_count++] = format->clipboard_format;
        if (!dnd_mime_type) dnd_mime_type = *p;
        entry_size = (FIELD_OFFSET(struct format_entry, data[imported_size]) + 7) & ~7;
        if (*ret_size + entry_size > capacity)
        {
            capacity = 2 * (*ret_size + entry_size);
            if (!(grown = realloc(entries, capacity)))
            {
                free(imported);
                break;
            }
            entries = grown;
        }
        entry = (struct format_entry *)((char *)entries + *ret_size);
        entry->format = format->clipboard_format;
        entry->size = imported_size;
        memcpy(entry->data, imported, imported_size);
        *ret_size += entry_size;
        free(imported);
    }
    return entries;
}

static void dnd_release(void)
{
    if (dnd_offer) wayland_data_offer_destroy(dnd_offer);
    dnd_offer = NULL;
    dnd_mime_type = NULL;
    dnd_hwnd = 0;
}

static void dnd_update_position(wl_fixed_t x, wl_fixed_t y)
{
    struct wayland_win_data *data;
    POINT point;
    RECT shown;
    DWORD effect;

    if (!(data = wayland_win_data_get(dnd_hwnd))) return;
    if (!data->wayland_surface)
    {
        wayland_win_data_release(data);
        return;
    }
    wayland_surface_coords_to_window(data->wayland_surface, wl_fixed_to_double(x), wl_fixed_to_double(y),
                                     (int *)&point.x, (int *)&point.y);
    wayland_surface_get_shown(data->wayland_surface, &shown);
    point.x += data->wayland_surface->window.rect.left + shown.left;
    point.y += data->wayland_surface->window.rect.top + shown.top;
    wayland_win_data_release(data);

    effect = NtUserMessageCall(dnd_hwnd, WINE_DRAG_DROP_DRAG_POINT, 0,
                               DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &point,
                               NtUserDragDropCall, FALSE);
    TRACE("hwnd %p at %s effect %#x\n", dnd_hwnd, wine_dbgstr_point(&point), (UINT)effect);
    wl_data_offer_accept(dnd_offer->wl_data_offer, dnd_serial, effect ? dnd_mime_type : NULL);
}

/**********************************************************************
 *          wl_data_device handling
 */

static void data_device_data_offer(void *data, struct wl_data_device *wl_data_device,
                                   struct wl_data_offer *wl_data_offer)
{
    wayland_data_offer_create(DATA_OFFER_CORE, wl_data_offer);
}

static void data_device_enter(void *data, struct wl_data_device *wl_data_device,
                              uint32_t serial, struct wl_surface *wl_surface,
                              wl_fixed_t x_w, wl_fixed_t y_w,
                              struct wl_data_offer *wl_data_offer)
{
    struct format_entry *entries;
    size_t size;
    HWND hwnd;

    dnd_release();
    if (!wl_data_offer) return;
    dnd_offer = wl_data_offer_get_user_data(wl_data_offer);
    if (!wl_surface || !(hwnd = wl_surface_get_user_data(wl_surface)))
    {
        dnd_release();
        return;
    }
    dnd_hwnd = hwnd;
    dnd_serial = serial;

    TRACE("drag entered hwnd %p\n", hwnd);
    if (!(entries = dnd_import_formats(dnd_offer, &size)))
    {
        wl_data_offer_accept(dnd_offer->wl_data_offer, serial, NULL);
        return;
    }
    NtUserMessageCall(0, WINE_DRAG_DROP_ENTER, size, (LPARAM)entries, NULL, NtUserDragDropCall, FALSE);
    free(entries);
    dnd_update_position(x_w, y_w);
}

static void data_device_leave(void *data, struct wl_data_device *wl_data_device)
{
    if (!dnd_offer) return;
    TRACE("drag left hwnd %p\n", dnd_hwnd);
    if (dnd_mime_type) NtUserMessageCall(0, WINE_DRAG_DROP_LEAVE, 0, 0, NULL, NtUserDragDropCall, FALSE);
    dnd_release();
}

static void data_device_motion(void *data, struct wl_data_device *wl_data_device,
                               uint32_t time, wl_fixed_t x_w, wl_fixed_t y_w)
{
    if (dnd_offer && dnd_hwnd && dnd_mime_type) dnd_update_position(x_w, y_w);
}

static void data_device_drop(void *data, struct wl_data_device *wl_data_device)
{
    DWORD effect;

    if (!dnd_offer || !dnd_hwnd || !dnd_mime_type) return;
    effect = NtUserMessageCall(dnd_hwnd, WINE_DRAG_DROP_DROP, 0, 0, NULL, NtUserDragDropCall, FALSE);
    TRACE("dropped on hwnd %p, effect %#x\n", dnd_hwnd, (UINT)effect);
    /* The data was read at enter; a following leave must not cancel the drop. */
    dnd_release();
}

static void data_device_selection(void *data, struct wl_data_device *wl_data_device,
                                  struct wl_data_offer *wl_data_offer)
{
    struct wayland_data_offer *offer = wl_data_offer ? wl_data_offer_get_user_data(wl_data_offer) : NULL;

    if (wayland_has_data_control())
    {
        /* Core data offers are still used for drag and drop. Clipboard changes
         * come from the desktop process's data-control device. */
        if (offer) wayland_data_offer_destroy(offer);
        return;
    }
    handle_selection(data, offer);
}

static const struct wl_data_device_listener data_device_listener =
{
    data_device_data_offer,
    data_device_enter,
    data_device_leave,
    data_device_motion,
    data_device_drop,
    data_device_selection,
};

void wayland_data_device_init(void)
{
    struct wayland_data_device *data_device = &process_wayland.data_device;
    struct data_device_format *format = supported_formats;
    struct wl_seat *seat = process_wayland.seat.wl_seat;

    TRACE("\n");

    data_device->initialized = TRUE;
    if (!seat) return;

    for (; format->mime_type; ++format)
    {
        if (!format->clipboard_format)
            format->clipboard_format = register_clipboard_format(format->register_name);
    }

    pthread_mutex_lock(&data_device->mutex);
    if (clipboard_hwnd && process_wayland.ext_data_control_manager_v1)
    {
        if (data_device->control_device) ext_data_control_device_v1_destroy(data_device->control_device);
        data_device->control_device = ext_data_control_manager_v1_get_data_device(
            process_wayland.ext_data_control_manager_v1, seat);
        if (data_device->control_device)
            ext_data_control_device_v1_add_listener(data_device->control_device, &ext_device_listener, data_device);
    }
    else if (clipboard_hwnd && process_wayland.zwlr_data_control_manager_v1)
    {
        if (data_device->control_device) zwlr_data_control_device_v1_destroy(data_device->control_device);
        data_device->control_device = zwlr_data_control_manager_v1_get_data_device(
            process_wayland.zwlr_data_control_manager_v1, seat);
        if (data_device->control_device)
            zwlr_data_control_device_v1_add_listener(data_device->control_device, &data_control_device_listener, data_device);
    }
    if (process_wayland.wl_data_device_manager)
    {
        if (data_device->wl_data_device)
        {
            if (wl_data_device_get_version(data_device->wl_data_device) >= WL_DATA_DEVICE_RELEASE_SINCE_VERSION)
                wl_data_device_release(data_device->wl_data_device);
            else wl_data_device_destroy(data_device->wl_data_device);
        }
        data_device->wl_data_device = wl_data_device_manager_get_data_device(process_wayland.wl_data_device_manager, seat);
        if (data_device->wl_data_device)
            wl_data_device_add_listener(data_device->wl_data_device, &data_device_listener, data_device);
    }
    pthread_mutex_unlock(&data_device->mutex);
}

static void offer_clipboard_mime(enum data_offer_kind kind, void *source, const char *mime_type)
{
    if (kind == DATA_OFFER_EXT) ext_data_control_source_v1_offer(source, mime_type);
    else if (kind == DATA_OFFER_WLR) zwlr_data_control_source_v1_offer(source, mime_type);
    else wl_data_source_offer(source, mime_type);
}

static void destroy_source(enum data_offer_kind kind, void *source)
{
    if (kind == DATA_OFFER_EXT) ext_data_control_source_v1_destroy(source);
    else if (kind == DATA_OFFER_WLR) zwlr_data_control_source_v1_destroy(source);
    else wl_data_source_destroy(source);
}

static void clipboard_update(void)
{
    struct wayland_data_device *data_device = &process_wayland.data_device;
    enum data_offer_kind kind = DATA_OFFER_CORE;
    UINT *formats, formats_size = 256, i;
    uint32_t serial = 0;
    void *source;

    if (process_wayland.ext_data_control_manager_v1)
    {
        kind = DATA_OFFER_EXT;
        source = ext_data_control_manager_v1_create_data_source(process_wayland.ext_data_control_manager_v1);
    }
    else if (process_wayland.zwlr_data_control_manager_v1)
    {
        kind = DATA_OFFER_WLR;
        source = zwlr_data_control_manager_v1_create_data_source(process_wayland.zwlr_data_control_manager_v1);
    }
    else
    {
        serial = InterlockedCompareExchange(&process_wayland.input_serial, 0, 0);
        pthread_mutex_lock(&process_wayland.keyboard.mutex);
        if (!process_wayland.keyboard.focused_hwnd) serial = 0;
        pthread_mutex_unlock(&process_wayland.keyboard.mutex);
        if (!process_wayland.wl_data_device_manager || !serial) return;
        source = wl_data_device_manager_create_data_source(process_wayland.wl_data_device_manager);
    }

    TRACE("\n");
    if (!source)
    {
        ERR("failed to create data source\n");
        return;
    }

    for (;;)
    {
        if (!(formats = malloc(formats_size * sizeof(*formats)))) break;
        if (NtUserGetUpdatedClipboardFormats(formats, formats_size, &formats_size)) break;
        free(formats);
        formats = NULL;
        if (RtlGetLastWin32Error() != ERROR_INSUFFICIENT_BUFFER) break;
    }

    if (!formats && formats_size)
    {
        ERR("failed to get clipboard formats\n");
        destroy_source(kind, source);
        return;
    }

    for (i = 0; i < formats_size; ++i)
    {
        struct data_device_format *format = data_device_format_for_clipboard_format(formats[i], NULL);
        if (format)
        {
            TRACE("offering mime=%s for format=%u\n", format->mime_type, formats[i]);
            offer_clipboard_mime(kind, source, format->mime_type);
        }
    }
    free(formats);
    offer_clipboard_mime(kind, source, WINEWAYLAND_TAG_MIME_TYPE);

    pthread_mutex_lock(&data_device->mutex);
    /* Destroy the old source after setting the new one, to avoid spurious selection events. */
    if (kind == DATA_OFFER_CORE && data_device->wl_data_device)
    {
        wl_data_source_add_listener(source, &data_source_listener, data_device);
        wl_data_device_set_selection(data_device->wl_data_device, source, serial);
        if (data_device->wl_data_source) wl_data_source_destroy(data_device->wl_data_source);
        data_device->wl_data_source = source;
    }
    else if (kind != DATA_OFFER_CORE && data_device->control_device)
    {
        if (kind == DATA_OFFER_EXT)
        {
            ext_data_control_source_v1_add_listener(source, &ext_source_listener, data_device);
            ext_data_control_device_v1_set_selection(data_device->control_device, source);
        }
        else
        {
            zwlr_data_control_source_v1_add_listener(source, &data_control_source_listener, data_device);
            zwlr_data_control_device_v1_set_selection(data_device->control_device, source);
        }
        if (data_device->control_source) destroy_source(kind, data_device->control_source);
        data_device->control_source = source;
    }
    else destroy_source(kind, source);
    pthread_mutex_unlock(&data_device->mutex);

    wl_display_flush(process_wayland.wl_display);
}

static void render_format(UINT clipboard_format)
{
    struct wayland_data_device *data_device = &process_wayland.data_device;
    struct wayland_data_offer *data_offer = NULL;
    struct data_device_format *format;
    int import_fd = -1;

    TRACE("clipboard_format=%u\n", clipboard_format);

    pthread_mutex_lock(&data_device->mutex);
    data_offer = data_device->clipboard_offer;
    if (data_offer &&
        (format = data_device_format_for_clipboard_format(clipboard_format,
                                                          &data_offer->types)))
    {
        import_fd = wayland_data_offer_get_import_fd(data_offer, format->mime_type);
    }
    pthread_mutex_unlock(&data_device->mutex);

    if (import_fd >= 0)
    {
        struct set_clipboard_params params = {0};
        if ((params.data = import_format(import_fd, format, &params.size)))
        {
            NtUserSetClipboardData(format->clipboard_format, 0, &params);
            free(params.data);
        }
        close(import_fd);
    }
}

static void destroy_clipboard(void)
{
    struct wayland_data_device *data_device = &process_wayland.data_device;

    TRACE("\n");

    pthread_mutex_lock(&data_device->mutex);
    wayland_data_device_destroy_clipboard_data_offer(data_device);
    pthread_mutex_unlock(&data_device->mutex);
}

static BOOL is_winewayland_clipboard_hwnd(HWND hwnd)
{
    static const WCHAR clipboard_classnameW[] = {
        '_','_','w','i','n','e','w','a','y','l','a','n','d','_',
        'c','l','i','p','b','o','a','r','d','_','m','a','n','a','g','e','r'};
    WCHAR buffer[64];
    UNICODE_STRING name = {.Buffer = buffer, .MaximumLength = sizeof(buffer)};

    if (!NtUserGetClassName(hwnd, FALSE, &name)) return FALSE;
    return !wcscmp(buffer, clipboard_classnameW);
}

LRESULT WAYLAND_ClipboardWindowProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg)
    {
    case WM_NCCREATE:
        if (!wayland_has_data_control() && process_wayland.wl_data_device_manager &&
            !is_winewayland_clipboard_hwnd(hwnd))
            return FALSE;

        NtUserAddClipboardFormatListener(hwnd);
        pthread_mutex_lock(&process_wayland.seat.mutex);
        clipboard_hwnd = hwnd;
        wayland_data_device_init();
        pthread_mutex_unlock(&process_wayland.seat.mutex);
        return TRUE;
    case WM_CLIPBOARDUPDATE:
        if (NtUserGetClipboardOwner() == clipboard_hwnd) break;
        clipboard_update();
        break;
    case WM_RENDERFORMAT:
        render_format(wparam);
        break;
    case WM_DESTROYCLIPBOARD:
        destroy_clipboard();
        break;
    }

    return NtUserMessageCall(hwnd, msg, wparam, lparam, NULL, NtUserDefWindowProc, FALSE);
}
