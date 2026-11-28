/* Microsoft identity device authorization fallback
 *
 * Copyright (C) 2026 Mirko Brombin
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "private.h"

#include <stdio.h>

#include "shellapi.h"
#include "wincrypt.h"
#include "winhttp.h"
#include "unixlib.h"
#include "eagle_identity_trace.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(onlineid);

#define IDENTITY_HOST L"login.microsoftonline.com"
#define MAX_HTTP_RESPONSE (4 * 1024 * 1024)

static LONG trace_counter;

static BOOL form_unreserved( BYTE value )
{
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
           (value >= '0' && value <= '9') || value == '-' || value == '.' || value == '_' || value == '~';
}

static char *form_encode( const char *value )
{
    static const char hex[] = "0123456789ABCDEF";
    SIZE_T length = strlen( value ), i;
    char *encoded, *cursor;

    if (length > (SIZE_MAX - 1) / 3 || !(encoded = malloc( length * 3 + 1 ))) return NULL;
    cursor = encoded;
    for (i = 0; i < length; ++i)
    {
        BYTE ch = value[i];
        if (form_unreserved( ch )) *cursor++ = ch;
        else
        {
            *cursor++ = '%';
            *cursor++ = hex[ch >> 4];
            *cursor++ = hex[ch & 15];
        }
    }
    *cursor = 0;
    return encoded;
}

static HRESULT guid_to_utf8( const GUID *guid, char value[37] )
{
    static const GUID office_caller = {0x2b379600, 0xb42b, 0x4fe9,
                                      {0xa5, 0x9c, 0xa3, 0x12, 0xfb, 0x93, 0x49, 0x35}};
    WCHAR wide[39];
    unsigned int i;

    if (IsEqualGUID( guid, &office_caller ))
    {
        strcpy( value, "d3590ed6-52b3-4102-aeff-aad2292ab01c" );
        return S_OK;
    }
    if (StringFromGUID2( guid, wide, ARRAY_SIZE(wide) ) != 39) return E_INVALIDARG;
    if (!WideCharToMultiByte( CP_UTF8, 0, wide + 1, 36, value, 36, NULL, NULL ))
        return HRESULT_FROM_WIN32( GetLastError() );
    value[36] = 0;
    for (i = 0; i < 36; ++i)
        if (value[i] >= 'A' && value[i] <= 'F') value[i] += 'a' - 'A';
    return S_OK;
}

HRESULT identity_authority_tenant( HSTRING authority, WCHAR tenant[37] )
{
    static const WCHAR * const issuers[] = {L"https://login.microsoftonline.com/",
                                           L"https://login.windows.net/", L"https://login.microsoft.com/"};
    const WCHAR *value = WindowsGetStringRawBuffer( authority, NULL );
    WCHAR guid_string[39];
    GUID tenant_id;
    UINT32 length = WindowsGetStringLen( authority ), i, prefix;

    if (!length)
    {
        wcscpy( tenant, L"common" );
        return S_OK;
    }
    if (wcslen(value) != length) return E_INVALIDARG;
    for (i = 0; i < ARRAY_SIZE(issuers); ++i)
    {
        prefix = wcslen( issuers[i] );
        if (length > prefix && !_wcsnicmp( value, issuers[i], prefix ))
        {
            value += prefix;
            length -= prefix;
            if (value[length - 1] == '/') --length;
            break;
        }
    }
    if (!length || length > 36) return E_INVALIDARG;
    for (i = 0; i < length; ++i)
    {
        WCHAR ch = value[i];
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        tenant[i] = ch;
    }
    tenant[length] = 0;
    if (wcscmp( tenant, L"common" ) && wcscmp( tenant, L"organizations" ) && wcscmp( tenant, L"consumers" ))
    {
        if (length != 36) return E_INVALIDARG;
        guid_string[0] = '{';
        memcpy( guid_string + 1, tenant, length * sizeof(*tenant) );
        guid_string[37] = '}';
        guid_string[38] = 0;
        if (FAILED(CLSIDFromString( guid_string, &tenant_id ))) return E_INVALIDARG;
    }
    return S_OK;
}

static HRESULT build_endpoint( HSTRING authority, const WCHAR *operation, WCHAR path[80] )
{
    WCHAR tenant[37];
    HRESULT hr;

    if (FAILED(hr = identity_authority_tenant( authority, tenant ))) return hr;
    swprintf( path, 80, L"/%s/oauth2/v2.0/%s", tenant, operation );
    return S_OK;
}

static HRESULT hstring_to_utf8( HSTRING string, char **out )
{
    const WCHAR *value;
    UINT32 length;
    int count;

    if (!out) return E_POINTER;
    *out = NULL;
    value = WindowsGetStringRawBuffer( string, &length );
    if (!(count = WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, value, length, NULL, 0, NULL, NULL )) && length)
        return HRESULT_FROM_WIN32( GetLastError() );
    if (!(*out = malloc( count + 1 ))) return E_OUTOFMEMORY;
    if (count) WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, value, length, *out, count, NULL, NULL );
    (*out)[count] = 0;
    return S_OK;
}

static BOOL cancelled( HANDLE cancel )
{
    return cancel && WaitForSingleObject( cancel, 0 ) == WAIT_OBJECT_0;
}

static void CALLBACK cancel_request( TP_CALLBACK_INSTANCE *instance, void *context, TP_WAIT *wait,
                                     TP_WAIT_RESULT result )
{
    HINTERNET request = InterlockedExchangePointer( context, NULL );
    if (request) WinHttpCloseHandle( request );
}

static HRESULT http_post_to( const WCHAR *host, const WCHAR *path, const char *body, HANDLE cancel,
                             char **response, DWORD *status )
{
    static const WCHAR headers[] = L"Content-Type: application/x-www-form-urlencoded\r\n";
    HINTERNET session = NULL, connection = NULL, request = NULL;
    HINTERNET guarded_request = NULL;
    TP_WAIT *wait = NULL;
    DWORD available, read, total = 0, capacity = 4096;
    char *buffer = NULL, *grown;
    HRESULT hr = E_FAIL;

    if (!response || !status) return E_POINTER;
    *response = NULL;
    *status = 0;
    if (cancelled( cancel )) return HRESULT_FROM_WIN32( ERROR_CANCELLED );
    if (!(session = WinHttpOpen( L"Soda Identity/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0 )) ||
        !(connection = WinHttpConnect( session, host, INTERNET_DEFAULT_HTTPS_PORT, 0 )) ||
        !(request = WinHttpOpenRequest( connection, L"POST", path, NULL, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE )))
    {
        hr = HRESULT_FROM_WIN32( GetLastError() );
        goto done;
    }
    WinHttpSetTimeouts( request, 10000, 10000, 30000, 60000 );
    if (cancel)
    {
        guarded_request = request;
        if (!(wait = CreateThreadpoolWait( cancel_request, &guarded_request, NULL )))
        {
            hr = HRESULT_FROM_WIN32( GetLastError() );
            goto done;
        }
        SetThreadpoolWait( wait, cancel, NULL );
    }
    if (!WinHttpSendRequest( request, headers, -1, (void *)body, strlen(body), strlen(body), 0 ) ||
        !WinHttpReceiveResponse( request, NULL ))
    {
        hr = HRESULT_FROM_WIN32( GetLastError() );
        goto done;
    }
    available = sizeof(*status);
    if (!WinHttpQueryHeaders( request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                              WINHTTP_HEADER_NAME_BY_INDEX, status, &available, WINHTTP_NO_HEADER_INDEX ))
    {
        hr = HRESULT_FROM_WIN32( GetLastError() );
        goto done;
    }
    if (!(buffer = malloc( capacity )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    for (;;)
    {
        if (!WinHttpQueryDataAvailable( request, &available ))
        {
            hr = HRESULT_FROM_WIN32( GetLastError() );
            goto done;
        }
        if (!available) break;
        if (available > MAX_HTTP_RESPONSE - total)
        {
            hr = HRESULT_FROM_WIN32( ERROR_FILE_TOO_LARGE );
            goto done;
        }
        if (total + available + 1 > capacity)
        {
            capacity = total + available + 1;
            if (!(grown = realloc( buffer, capacity )))
            {
                hr = E_OUTOFMEMORY;
                goto done;
            }
            buffer = grown;
        }
        if (!WinHttpReadData( request, buffer + total, available, &read ))
        {
            hr = HRESULT_FROM_WIN32( GetLastError() );
            goto done;
        }
        total += read;
    }
    buffer[total] = 0;
    *response = buffer;
    buffer = NULL;
    hr = S_OK;

done:
    free( buffer );
    if (wait)
    {
        SetThreadpoolWait( wait, NULL, NULL );
        WaitForThreadpoolWaitCallbacks( wait, TRUE );
        CloseThreadpoolWait( wait );
        request = InterlockedExchangePointer( (void **)&guarded_request, NULL );
    }
    if (request) WinHttpCloseHandle( request );
    if (connection) WinHttpCloseHandle( connection );
    if (session) WinHttpCloseHandle( session );
    if (cancelled( cancel ))
    {
        free( *response );
        *response = NULL;
        hr = HRESULT_FROM_WIN32( ERROR_CANCELLED );
    }
    return hr;
}

static HRESULT http_post( const WCHAR *path, const char *body, HANDLE cancel, char **response, DWORD *status )
{
    return http_post_to( IDENTITY_HOST, path, body, cancel, response, status );
}

static const char *skip_json_space( const char *cursor )
{
    while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n') ++cursor;
    return cursor;
}

static BOOL json_hex_word( const char **cursor, WCHAR *value )
{
    const char *read = *cursor;
    unsigned int result = 0, digit, i;

    for (i = 0; i < 4; ++i)
    {
        char ch = *read++;
        if (ch >= '0' && ch <= '9') digit = ch - '0';
        else if (ch >= 'a' && ch <= 'f') digit = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') digit = ch - 'A' + 10;
        else return FALSE;
        result = (result << 4) | digit;
    }
    *value = result;
    *cursor = read;
    return TRUE;
}

static HRESULT json_unicode( const char **cursor, char **out )
{
    const char *read = *cursor + 1;
    WCHAR wide[2];
    int length = 1, count;

    if (!json_hex_word( &read, &wide[0] ) || !wide[0]) return E_INVALIDARG;
    if (wide[0] >= 0xd800 && wide[0] <= 0xdbff)
    {
        if (strncmp( read, "\\u", 2 )) return E_INVALIDARG;
        read += 2;
        if (!json_hex_word( &read, &wide[1] ) || wide[1] < 0xdc00 || wide[1] > 0xdfff) return E_INVALIDARG;
        length = 2;
    }
    else if (wide[0] >= 0xdc00 && wide[0] <= 0xdfff) return E_INVALIDARG;
    if (!(count = WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, wide, length, *out, 4, NULL, NULL )))
        return HRESULT_FROM_WIN32( GetLastError() );
    *out += count;
    *cursor = read;
    return S_OK;
}

static HRESULT json_string( const char *json, const char *name, char **out )
{
    SIZE_T name_length = strlen( name ), capacity;
    const char *cursor = json, *start;
    char *value, *write;
    HRESULT hr;

    if (!out) return E_POINTER;
    *out = NULL;
    while ((cursor = strchr( cursor, '"' )))
    {
        ++cursor;
        if (!strncmp( cursor, name, name_length ) && cursor[name_length] == '"')
        {
            cursor = skip_json_space( cursor + name_length + 1 );
            if (*cursor++ != ':') return E_INVALIDARG;
            cursor = skip_json_space( cursor );
            if (*cursor++ != '"') return E_INVALIDARG;
            start = cursor;
            capacity = strlen( start ) + 1;
            if (!(value = malloc( capacity ))) return E_OUTOFMEMORY;
            write = value;
            while (*cursor && *cursor != '"')
            {
                if (*cursor == '\\')
                {
                    ++cursor;
                    if (*cursor == 'n') *write++ = '\n';
                    else if (*cursor == 'r') *write++ = '\r';
                    else if (*cursor == 't') *write++ = '\t';
                    else if (*cursor == 'b') *write++ = '\b';
                    else if (*cursor == 'f') *write++ = '\f';
                    else if (*cursor == 'u')
                    {
                        if (FAILED(hr = json_unicode( &cursor, &write )))
                        {
                            free( value );
                            return hr;
                        }
                        continue;
                    }
                    else if (*cursor == '"' || *cursor == '\\' || *cursor == '/') *write++ = *cursor;
                    else
                    {
                        free( value );
                        return E_INVALIDARG;
                    }
                    if (*cursor) ++cursor;
                }
                else if ((unsigned char)*cursor < 0x20)
                {
                    free( value );
                    return E_INVALIDARG;
                }
                else
                    *write++ = *cursor++;
            }
            if (*cursor != '"')
            {
                free( value );
                return E_INVALIDARG;
            }
            *write = 0;
            *out = value;
            return S_OK;
        }
        cursor += strcspn( cursor, "\"" );
    }
    return HRESULT_FROM_WIN32( ERROR_NOT_FOUND );
}

static HRESULT json_uint( const char *json, const char *name, UINT32 *out )
{
    SIZE_T name_length = strlen( name );
    const char *cursor = json;
    char *end;
    unsigned long value;

    if (!out) return E_POINTER;
    while ((cursor = strchr( cursor, '"' )))
    {
        ++cursor;
        if (!strncmp( cursor, name, name_length ) && cursor[name_length] == '"')
        {
            cursor = skip_json_space( cursor + name_length + 1 );
            if (*cursor++ != ':') return E_INVALIDARG;
            cursor = skip_json_space( cursor );
            if (*cursor < '0' || *cursor > '9') return E_INVALIDARG;
            value = strtoul( cursor, &end, 10 );
            if (end == cursor || value > UINT_MAX ||
                (*skip_json_space(end) != ',' && *skip_json_space(end) != '}')) return E_INVALIDARG;
            *out = value;
            return S_OK;
        }
        cursor += strcspn( cursor, "\"" );
    }
    return HRESULT_FROM_WIN32( ERROR_NOT_FOUND );
}

static HRESULT utf8_to_hstring( const char *value, HSTRING *out )
{
    WCHAR *wide;
    int count;
    HRESULT hr;

    if (!value || !out) return E_POINTER;
    if (!(count = MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, NULL, 0 )))
        return HRESULT_FROM_WIN32( GetLastError() );
    if (!(wide = malloc( count * sizeof(*wide) ))) return E_OUTOFMEMORY;
    MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, wide, count );
    hr = WindowsCreateString( wide, count - 1, out );
    free( wide );
    return hr;
}

/* The sign-in window. It stays up while the request polls for the user's
 * approval: the code is shown large and selectable and put on the clipboard,
 * the browser opens on the page that takes it, and the window closes by itself
 * once the sign-in ends. A message box that had to be dismissed before the
 * browser opened and polling began took the code away just when it was needed. */
#define PROMPT_COPY     100
#define PROMPT_BROWSER  101
#define PROMPT_STATUS   102
#define PROMPT_CODE     103
#define PROMPT_URI      104
#define WM_PROMPT_DONE  (WM_APP + 1)

struct device_prompt
{
    WCHAR code[128];
    WCHAR uri[1024];       /* the page the code is entered on */
    WCHAR open_uri[2048];  /* what the browser opens: with the code filled in when offered */
    HANDLE cancel;         /* the request's; the window closes when it is set */
    HANDLE declined;       /* set when the user cancels in the window */
    HANDLE ready;
    HANDLE thread;
    HWND window, owner;
    HFONT font, code_font;
};

static void prompt_status( struct device_prompt *prompt, const WCHAR *text )
{
    SetDlgItemTextW( prompt->window, PROMPT_STATUS, text );
}

static BOOL prompt_copy_code( struct device_prompt *prompt )
{
    SIZE_T size = (wcslen( prompt->code ) + 1) * sizeof(WCHAR);
    HGLOBAL memory;
    WCHAR *text;
    BOOL copied = FALSE;

    if (!(memory = GlobalAlloc( GMEM_MOVEABLE, size ))) return FALSE;
    text = GlobalLock( memory );
    memcpy( text, prompt->code, size );
    GlobalUnlock( memory );
    if (OpenClipboard( prompt->window ))
    {
        EmptyClipboard();
        copied = SetClipboardData( CF_UNICODETEXT, memory ) != NULL;
        CloseClipboard();
    }
    if (!copied) GlobalFree( memory );
    return copied;
}

static BOOL prompt_open_browser( struct device_prompt *prompt )
{
    return (INT_PTR)ShellExecuteW( NULL, L"open", prompt->open_uri, NULL, NULL, SW_SHOWNORMAL ) > 32;
}

static void prompt_show_ready( struct device_prompt *prompt, BOOL copied, BOOL opened )
{
    if (opened && copied)
        prompt_status( prompt, L"Your browser is opening the page. The code is on the clipboard: paste it there "
                       L"with Ctrl+V. This window closes when you have signed in." );
    else if (opened)
        prompt_status( prompt, L"Your browser is opening the page. Type the code there. "
                       L"This window closes when you have signed in." );
    else if (copied)
        prompt_status( prompt, L"Open the page in your browser and paste the code with Ctrl+V. "
                       L"This window closes when you have signed in." );
    else
        prompt_status( prompt, L"Open the page in your browser and type the code. "
                       L"This window closes when you have signed in." );
}

/* Office may open its own sign-in dialog after the prompt; keep the prompt
 * owned by the window in front so it stays above it. */
static void prompt_follow_front( HWND window )
{
    HWND front = GetForegroundWindow();
    DWORD pid;

    if (front && front != window && GetWindow( window, GW_OWNER ) != front &&
        GetWindowThreadProcessId( front, &pid ) && pid == GetCurrentProcessId() &&
        !(GetWindowLongW( front, GWL_STYLE ) & WS_CHILD))
    {
        SetWindowLongPtrW( window, GWLP_HWNDPARENT, (LONG_PTR)front );
        SetWindowPos( window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE );
    }
}

static LRESULT CALLBACK prompt_proc( HWND window, UINT message, WPARAM wparam, LPARAM lparam )
{
    struct device_prompt *prompt = (struct device_prompt *)GetWindowLongPtrW( window, GWLP_USERDATA );

    switch (message)
    {
    case WM_CREATE:
        prompt = ((CREATESTRUCTW *)lparam)->lpCreateParams;
        SetWindowLongPtrW( window, GWLP_USERDATA, (LONG_PTR)prompt );
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wparam))
        {
        case IDOK:
        case PROMPT_COPY:
            if (prompt_copy_code( prompt ))
                prompt_status( prompt, L"The code is on the clipboard: paste it in your browser with Ctrl+V." );
            else
                prompt_status( prompt, L"The code could not be copied; select it and copy it, or type it." );
            return 0;
        case PROMPT_BROWSER:
            if (!prompt_open_browser( prompt ))
                prompt_status( prompt, L"The browser could not be opened; open the page above yourself." );
            return 0;
        case IDCANCEL:
            SetEvent( prompt->declined );
            DestroyWindow( window );
            return 0;
        }
        break;
    case WM_CLOSE:
        SetEvent( prompt->declined );
        DestroyWindow( window );
        return 0;
    case WM_PROMPT_DONE:
        DestroyWindow( window );
        return 0;
    case WM_TIMER:
        if (prompt->cancel && cancelled( prompt->cancel )) DestroyWindow( window );
        else prompt_follow_front( window );
        return 0;
    case WM_CTLCOLORSTATIC:
        if ((HWND)lparam == GetDlgItem( window, PROMPT_CODE ) || (HWND)lparam == GetDlgItem( window, PROMPT_URI ))
        {
            SetBkColor( (HDC)wparam, GetSysColor( COLOR_WINDOW ) );
            SetTextColor( (HDC)wparam, GetSysColor( COLOR_WINDOWTEXT ) );
            return (LRESULT)GetSysColorBrush( COLOR_WINDOW );
        }
        break;
    case WM_DESTROY:
        KillTimer( window, 1 );
        PostQuitMessage( 0 );
        return 0;
    }
    return DefWindowProcW( window, message, wparam, lparam );
}

static HWND prompt_control( struct device_prompt *prompt, const WCHAR *class, const WCHAR *text, DWORD style,
                            DWORD ex_style, int id, int x, int y, int width, int height, HFONT font )
{
    HWND control = CreateWindowExW( ex_style, class, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height,
                                    prompt->window, (HMENU)(INT_PTR)id, NULL, NULL );
    if (control) SendMessageW( control, WM_SETFONT, (WPARAM)font, FALSE );
    return control;
}

static DWORD WINAPI prompt_thread( void *arg )
{
    static const WCHAR class_name[] = L"Wine.Identity.DeviceSignIn";
    struct device_prompt *prompt = arg;
    NONCLIENTMETRICSW metrics = {sizeof(metrics)};
    WNDCLASSW window_class = {0};
    TEXTMETRICW text;
    LOGFONTW code_font;
    RECT owner_rect, client = {0};
    int line, margin, width, button, gap, y, code_height, x, cx, cy;
    UINT dpi;
    HDC hdc;
    MSG msg;
    BOOL copied, opened;

    window_class.lpfnWndProc = prompt_proc;
    window_class.hCursor = LoadCursorW( NULL, (const WCHAR *)IDC_ARROW );
    window_class.hbrBackground = GetSysColorBrush( COLOR_BTNFACE );
    window_class.lpszClassName = class_name;
    RegisterClassW( &window_class );

    dpi = prompt->owner ? GetDpiForWindow( prompt->owner ) : GetDpiForSystem();
    if (!dpi) dpi = USER_DEFAULT_SCREEN_DPI;
    if (!SystemParametersInfoForDpi( SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi ))
        SystemParametersInfoW( SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0 );
    prompt->font = CreateFontIndirectW( &metrics.lfMessageFont );
    code_font = metrics.lfMessageFont;
    code_font.lfHeight = code_font.lfHeight * 9 / 4;
    code_font.lfWeight = FW_BOLD;
    prompt->code_font = CreateFontIndirectW( &code_font );

    hdc = GetDC( NULL );
    SelectObject( hdc, prompt->font );
    GetTextMetricsW( hdc, &text );
    line = text.tmHeight + text.tmExternalLeading;
    SelectObject( hdc, prompt->code_font );
    GetTextMetricsW( hdc, &text );
    code_height = text.tmHeight * 3 / 2;
    ReleaseDC( NULL, hdc );
    margin = line;
    width = line * 26;
    button = line * 7;
    gap = line / 2;

    prompt->window = CreateWindowExW( WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, class_name,
                                      L"Microsoft 365 sign-in", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                                      CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, prompt->owner, NULL, NULL, prompt );
    if (!prompt->window)
    {
        SetEvent( prompt->ready );
        return 0;
    }
    y = margin;
    prompt_control( prompt, L"STATIC", L"Sign in with your browser. Go to this page:", 0, 0, 0,
                    margin, y, width, line, prompt->font );
    y += line + gap / 2;
    prompt_control( prompt, L"EDIT", prompt->uri, ES_READONLY | ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE,
                    PROMPT_URI, margin, y, width, line + gap, prompt->font );
    y += line + gap * 2;
    prompt_control( prompt, L"STATIC", L"and enter this code:", 0, 0, 0, margin, y, width, line, prompt->font );
    y += line + gap / 2;
    prompt_control( prompt, L"EDIT", prompt->code, ES_READONLY | ES_CENTER | WS_TABSTOP, WS_EX_CLIENTEDGE,
                    PROMPT_CODE, margin, y, width, code_height, prompt->code_font );
    y += code_height + gap * 2;
    prompt_control( prompt, L"STATIC", L"", SS_LEFT, 0, PROMPT_STATUS, margin, y, width, line * 3, prompt->font );
    y += line * 3 + gap * 2;
    x = margin + width - button * 3 - gap * 2;
    prompt_control( prompt, L"BUTTON", L"&Copy code", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, PROMPT_COPY,
                    x, y, button, line * 2, prompt->font );
    prompt_control( prompt, L"BUTTON", L"&Open browser", BS_PUSHBUTTON | WS_TABSTOP, 0, PROMPT_BROWSER,
                    x + button + gap, y, button, line * 2, prompt->font );
    prompt_control( prompt, L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 0, IDCANCEL,
                    x + (button + gap) * 2, y, button, line * 2, prompt->font );
    y += line * 2 + margin;

    client.right = width + margin * 2;
    client.bottom = y;
    AdjustWindowRectExForDpi( &client, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE,
                              WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, dpi );
    cx = client.right - client.left;
    cy = client.bottom - client.top;
    if (!prompt->owner || !GetWindowRect( prompt->owner, &owner_rect ))
        SystemParametersInfoW( SPI_GETWORKAREA, 0, &owner_rect, 0 );
    SetWindowPos( prompt->window, HWND_TOP, owner_rect.left + (owner_rect.right - owner_rect.left - cx) / 2,
                  owner_rect.top + (owner_rect.bottom - owner_rect.top - cy) / 2, cx, cy, 0 );
    ShowWindow( prompt->window, SW_SHOW );
    SetForegroundWindow( prompt->window );
    SetFocus( GetDlgItem( prompt->window, PROMPT_COPY ) );
    SetTimer( prompt->window, 1, 200, NULL );
    SetEvent( prompt->ready );

    copied = prompt_copy_code( prompt );
    opened = prompt_open_browser( prompt );
    prompt_show_ready( prompt, copied, opened );

    while (GetMessageW( &msg, NULL, 0, 0 ) > 0)
    {
        if (IsDialogMessageW( prompt->window, &msg )) continue;
        TranslateMessage( &msg );
        DispatchMessageW( &msg );
    }
    DeleteObject( prompt->font );
    DeleteObject( prompt->code_font );
    return 0;
}

static void prompt_finish( struct device_prompt *prompt )
{
    if (!prompt) return;
    if (prompt->thread)
    {
        if (prompt->window) PostMessageW( prompt->window, WM_PROMPT_DONE, 0, 0 );
        WaitForSingleObject( prompt->thread, INFINITE );
        CloseHandle( prompt->thread );
    }
    if (prompt->ready) CloseHandle( prompt->ready );
    if (prompt->declined) CloseHandle( prompt->declined );
    free( prompt );
}

static HRESULT prompt_start( const char *verification_uri, const char *verification_uri_complete,
                             const char *user_code, HANDLE cancel, struct device_prompt **out )
{
    struct device_prompt *prompt;
    HWND owner;
    DWORD pid;

    *out = NULL;
    if (cancelled( cancel )) return HRESULT_FROM_WIN32( ERROR_CANCELLED );
    if (!(prompt = calloc( 1, sizeof(*prompt) ))) return E_OUTOFMEMORY;
    if (!MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, verification_uri, -1, prompt->uri, ARRAY_SIZE(prompt->uri) ) ||
        !MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, user_code, -1, prompt->code, ARRAY_SIZE(prompt->code) ) ||
        !MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, verification_uri_complete ? verification_uri_complete
                              : verification_uri, -1, prompt->open_uri, ARRAY_SIZE(prompt->open_uri) ))
    {
        free( prompt );
        return HRESULT_FROM_WIN32( GetLastError() );
    }
    prompt->cancel = cancel;
    /* The request runs on a worker thread; without an owner the window can
     * open behind Office's own sign-in dialog, where nobody sees the code. */
    if ((owner = GetForegroundWindow()) && (!GetWindowThreadProcessId( owner, &pid ) || pid != GetCurrentProcessId()))
        owner = NULL;
    /* Office's own sign-in dialog is a popup of the window in front. */
    if (owner) owner = GetLastActivePopup( owner );
    prompt->owner = owner;
    if (!(prompt->declined = CreateEventW( NULL, TRUE, FALSE, NULL )) ||
        !(prompt->ready = CreateEventW( NULL, TRUE, FALSE, NULL )) ||
        !(prompt->thread = CreateThread( NULL, 0, prompt_thread, prompt, 0, NULL )))
    {
        HRESULT hr = HRESULT_FROM_WIN32( GetLastError() );
        prompt_finish( prompt );
        return hr;
    }
    WaitForSingleObject( prompt->ready, INFINITE );
    if (!prompt->window)
    {
        prompt_finish( prompt );
        return E_FAIL;
    }
    *out = prompt;
    return S_OK;
}

/* Waits between polls; TRUE if the request was cancelled or the user cancelled in the window. */
static BOOL prompt_wait( struct device_prompt *prompt, HANDLE cancel, UINT32 seconds, BOOL *declined )
{
    HANDLE handles[2];
    DWORD count = 0, result;

    if (cancel) handles[count++] = cancel;
    handles[count++] = prompt->declined;
    result = WaitForMultipleObjects( count, handles, FALSE, seconds * 1000 );
    if (result == WAIT_TIMEOUT) return FALSE;
    if (result == WAIT_OBJECT_0 + count - 1 && !cancelled( cancel )) *declined = TRUE;
    return TRUE;
}

/* Decodes the claims of a JSON web token; the signature is not checked. */
static HRESULT token_claims( const char *id_token, char **out )
{
    const char *start = strchr( id_token, '.' ), *end;
    char *encoded = NULL, *claims = NULL;
    SIZE_T length, size, i;
    DWORD decoded_size;
    HRESULT hr = E_INVALIDARG;

    *out = NULL;
    if (!start || !(end = strchr( ++start, '.' )) || strchr( end + 1, '.' ) || !end[1]) return hr;
    length = end - start;
    if (!length || length > MAX_HTTP_RESPONSE || length % 4 == 1) return hr;
    size = (length + 3) & ~(SIZE_T)3;
    if (!(encoded = malloc( size + 1 ))) return E_OUTOFMEMORY;
    for (i = 0; i < length; ++i)
    {
        char ch = start[i];
        if (ch == '-') ch = '+';
        else if (ch == '_') ch = '/';
        else if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')))
            goto done;
        encoded[i] = ch;
    }
    while (i < size) encoded[i++] = '=';
    encoded[size] = 0;
    if (!CryptStringToBinaryA( encoded, size, CRYPT_STRING_BASE64, NULL, &decoded_size, NULL, NULL )) goto done;
    if (!(claims = malloc( decoded_size + 1 )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    if (!CryptStringToBinaryA( encoded, size, CRYPT_STRING_BASE64, (BYTE *)claims, &decoded_size, NULL, NULL ) ||
        memchr( claims, 0, decoded_size )) goto done;
    claims[decoded_size] = 0;
    *out = claims;
    claims = NULL;
    hr = S_OK;

done:
    free( encoded );
    free( claims );
    return hr;
}

static HRESULT read_account( const char *id_token, const char *client_id, struct identity_reply *reply )
{
    char *claims = NULL, *audience = NULL, *account = NULL, *username = NULL, *name = NULL, *tenant = NULL;
    HRESULT hr;

    if (FAILED(hr = token_claims( id_token, &claims ))) return hr;
    if (FAILED(hr = json_string( claims, "aud", &audience ))) goto done;
    if (strcmp( audience, client_id ))
    {
        hr = E_ACCESSDENIED;
        goto done;
    }
    hr = json_string( claims, "oid", &account );
    if (hr == HRESULT_FROM_WIN32( ERROR_NOT_FOUND )) hr = json_string( claims, "sub", &account );
    if (FAILED(hr)) goto done;
    hr = json_string( claims, "preferred_username", &username );
    if (hr == HRESULT_FROM_WIN32( ERROR_NOT_FOUND )) hr = json_string( claims, "email", &username );
    if (FAILED(hr)) goto done;
    if (!*account || !*username)
    {
        hr = E_INVALIDARG;
        goto done;
    }
    hr = json_string( claims, "name", &name );
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32( ERROR_NOT_FOUND )) goto done;
    hr = json_string( claims, "tid", &tenant );
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32( ERROR_NOT_FOUND )) goto done;
    if (FAILED(hr = utf8_to_hstring( account, &reply->account_id )) ||
        FAILED(hr = utf8_to_hstring( username, &reply->username )) ||
        FAILED(hr = utf8_to_hstring( name && *name ? name : username, &reply->display_name ))) goto done;
    if (tenant) hr = utf8_to_hstring( tenant, &reply->tenant_id );

done:
    free( claims );
    free( audience );
    free( account );
    free( username );
    free( name );
    free( tenant );
    return hr;
}

/* native_store.c reports a missing keyring item as STATUS_OBJECT_NAME_NOT_FOUND. */
#define TOKENS_NOT_FOUND HRESULT_FROM_NT( 0xc0000034 )

/* Personal Microsoft accounts all live in this tenant. */
static const WCHAR consumer_tenant[] = L"9188040d-6c67-4c5b-b112-36a304b66dad";

/* filter: NULL keeps every record; L"organizations" keeps work/school
 * accounts; a tenant id keeps that tenant's accounts. */
static BOOL account_in_filter( const WCHAR *filter, const struct identity_reply *account )
{
    const WCHAR *tenant;

    if (!filter) return TRUE;
    if (!account->tenant_id) return FALSE;
    tenant = WindowsGetStringRawBuffer( account->tenant_id, NULL );
    if (!wcscmp( filter, L"organizations" )) return _wcsicmp( tenant, consumer_tenant ) != 0;
    return !_wcsicmp( tenant, filter );
}

static HRESULT list_accounts_at( HSTRING client_id, HSTRING authority, const WCHAR *filter, HANDLE cancel,
                                 struct identity_reply *reply )
{
    struct identity_reply account = {0};
    HSTRING ids[128] = {0};
    WCHAR guid_string[39], path[80];
    GUID application_id;
    char client[37] = "", *records = NULL, *cursor, *id, *username = NULL, *account_id = NULL;
    BYTE *data;
    DWORD size = 0, remaining, record_size, count, i, j, id_size, username_size, output_size = sizeof(count);
    UINT32 length, returned = 0;
    INT32 comparison;
    HRESULT hr;
    ULONG trace_id = InterlockedIncrement( &trace_counter );

    eagle_trace_native_identity( trace_id, 5, EAGLE_IDENTITY_BEGIN, E_PENDING, __builtin_return_address(0) );
    if (!reply)
    {
        eagle_trace_native_identity( trace_id, 5, EAGLE_IDENTITY_COMPLETE, E_POINTER, __builtin_return_address(0) );
        return E_POINTER;
    }
    memset( reply, 0, sizeof(*reply) );
    if (cancelled( cancel ))
    {
        hr = reply->error = HRESULT_FROM_WIN32( ERROR_CANCELLED );
        eagle_trace_native_identity( trace_id, 5, EAGLE_IDENTITY_COMPLETE, hr, __builtin_return_address(0) );
        return hr;
    }
    if (FAILED(hr = build_endpoint( authority, L"token", path ))) goto done;
    if (WindowsGetStringLen( client_id ))
    {
        const WCHAR *value = WindowsGetStringRawBuffer( client_id, &length );
        if (length != 36 || wcslen(value) != length)
        {
            hr = E_INVALIDARG;
            goto done;
        }
        swprintf( guid_string, ARRAY_SIZE(guid_string), L"{%s}", value );
        if (FAILED(hr = CLSIDFromString( guid_string, &application_id )) ||
            FAILED(hr = guid_to_utf8( &application_id, client ))) goto done;
    }
    if (!(records = calloc( 1, MAX_HTTP_RESPONSE )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    eagle_trace_native_identity( trace_id, 5, EAGLE_IDENTITY_CACHE, E_PENDING, __builtin_return_address(0) );
    hr = identity_native_credentials( credential_list, client, authority,
                                      records, MAX_HTTP_RESPONSE, &size );
    eagle_trace_native_identity( trace_id, 5, EAGLE_IDENTITY_CACHE, hr, __builtin_return_address(0) );
    if (FAILED(hr)) goto done;
    if (size < sizeof(count) || size > MAX_HTTP_RESPONSE)
    {
        hr = E_INVALIDARG;
        goto done;
    }
    memcpy( &count, records, sizeof(count) );
    cursor = records + sizeof(count);
    remaining = size - sizeof(count);
    if (count > ARRAY_SIZE(ids))
    {
        hr = E_INVALIDARG;
        goto done;
    }
    if (!(reply->accounts = malloc( output_size )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    for (i = 0; i < count; ++i)
    {
        if (cancelled( cancel ))
        {
            hr = HRESULT_FROM_WIN32( ERROR_CANCELLED );
            goto done;
        }
        if (remaining < 37 + sizeof(record_size) || cursor[36] || memchr(cursor, 0, 36) ||
            (client[0] && strcmp(client, cursor)))
        {
            hr = E_INVALIDARG;
            goto done;
        }
        for (j = 0; j < 36; ++j) guid_string[j + 1] = (BYTE)cursor[j];
        guid_string[0] = '{';
        guid_string[37] = '}';
        guid_string[38] = 0;
        if (FAILED(CLSIDFromString( guid_string, &application_id )))
        {
            hr = E_INVALIDARG;
            goto done;
        }
        memcpy( &record_size, cursor + 37, sizeof(record_size) );
        remaining -= 37 + sizeof(record_size);
        if (record_size < 5 || record_size > remaining || cursor[41 + record_size - 1] ||
            memchr( cursor + 41, 0, record_size - 1 ) || strncmp(cursor + 41, "1\n", 2) ||
            !(id = strchr(cursor + 43, '\n')) || id == cursor + 43 || !id[1] || strchr(id + 1, '\n'))
        {
            hr = E_INVALIDARG;
            goto done;
        }
        if (FAILED(hr = read_account( id + 1, cursor, &account ))) goto done;
        cursor += 41 + record_size;
        remaining -= record_size;
        if (!account_in_filter( filter, &account ))
        {
            identity_reply_clear( &account );
            continue;
        }
        for (j = 0; j < returned; ++j)
        {
            if (FAILED(hr = WindowsCompareStringOrdinal( ids[j], account.account_id, &comparison ))) goto done;
            if (!comparison) break;
        }
        if (j == returned)
        {
            if (FAILED(hr = hstring_to_utf8( account.account_id, &account_id )) ||
                FAILED(hr = hstring_to_utf8( account.username, &username ))) goto done;
            id_size = strlen( account_id );
            username_size = strlen( username );
            if (!id_size || id_size > 4096 || !username_size || username_size > 4096)
            {
                hr = E_INVALIDARG;
                goto done;
            }
            if (!(data = realloc( reply->accounts, output_size + 2 * sizeof(count) + id_size + username_size )))
            {
                hr = E_OUTOFMEMORY;
                goto done;
            }
            reply->accounts = data;
            memcpy( data + output_size, &id_size, sizeof(id_size) );
            output_size += sizeof(id_size);
            memcpy( data + output_size, account_id, id_size );
            output_size += id_size;
            memcpy( data + output_size, &username_size, sizeof(username_size) );
            output_size += sizeof(username_size);
            memcpy( data + output_size, username, username_size );
            output_size += username_size;
            ids[returned++] = account.account_id;
            account.account_id = NULL;
            free( account_id );
            free( username );
            account_id = username = NULL;
        }
        identity_reply_clear( &account );
    }
    hr = remaining ? E_INVALIDARG : cancelled( cancel ) ? HRESULT_FROM_WIN32( ERROR_CANCELLED ) : S_OK;
    if (SUCCEEDED(hr))
    {
        memcpy( reply->accounts, &returned, sizeof(returned) );
        reply->accounts_size = output_size;
    }

done:
    identity_reply_clear( &account );
    for (i = 0; i < returned; ++i) WindowsDeleteString( ids[i] );
    free( account_id );
    free( username );
    if (records) SecureZeroMemory( records, MAX_HTTP_RESPONSE );
    free( records );
    if (FAILED(hr))
    {
        identity_reply_clear( reply );
        reply->error = hr;
    }
    eagle_trace_native_identity( trace_id, 5, EAGLE_IDENTITY_COMPLETE, hr, __builtin_return_address(0) );
    return hr;
}

/* Sign-in through the personal-account (OnlineId) path stores work/school
 * accounts under "common", where an "organizations" or tenant listing would
 * never see them; include those records, filtered by the token's tenant. */
HRESULT identity_device_list_accounts( HSTRING client_id, HSTRING authority, HANDLE cancel,
                                       struct identity_reply *reply )
{
    WCHAR tenant[37];
    HSTRING common;
    UINT32 count = 0;
    HRESULT hr;

    hr = list_accounts_at( client_id, authority, NULL, cancel, reply );
    if (FAILED(hr) && hr != TOKENS_NOT_FOUND) return hr;
    if (SUCCEEDED(hr) && reply->accounts_size >= sizeof(count)) memcpy( &count, reply->accounts, sizeof(count) );
    if (count || FAILED(identity_authority_tenant( authority, tenant )) ||
        !wcscmp( tenant, L"common" ) || !wcscmp( tenant, L"consumers" )) return hr;
    if (FAILED(WindowsCreateString( L"common", 6, &common ))) return hr;
    identity_reply_clear( reply );
    hr = list_accounts_at( client_id, common, tenant, cancel, reply );
    WindowsDeleteString( common );
    return hr;
}

static HRESULT build_scopes( HSTRING service, char **out )
{
    static const char defaults[] = "openid profile email offline_access";
    static const char licensing_ticket[] = "service::https://licensing.m365.svc.cloud.microsoft/::MBI_SSL_SHORT";
    static const char licensing_scope[] = "https://licensing.m365.svc.cloud.microsoft/.default";
    char *requested = NULL;
    const char *scope;
    SIZE_T size;
    HRESULT hr;

    if (FAILED(hr = hstring_to_utf8( service, &requested ))) return hr;
    if (!strcmp( requested, "https://events.data.microsoft.com/OneCollector/1.0/" ))
    {
        free( requested );
        return E_INVALIDARG;
    }
    scope = !strcmp( requested, licensing_ticket ) ? licensing_scope : requested;
    size = sizeof(defaults) + strlen( scope ) + 1;
    if (!(*out = malloc( size )))
    {
        free( requested );
        return E_OUTOFMEMORY;
    }
    strcpy( *out, defaults );
    if (*scope)
    {
        strcat( *out, " " );
        strcat( *out, scope );
    }
    free( requested );
    return S_OK;
}

static HRESULT save_native_tokens( const char *response, const char *old_refresh, const char *old_id,
                                   const char *client_id, HSTRING authority )
{
    char *refresh = NULL, *id = NULL, *record = NULL;
    SIZE_T size;
    HRESULT hr;

    hr = json_string( response, "refresh_token", &refresh );
    if (hr == HRESULT_FROM_WIN32( ERROR_NOT_FOUND ) && old_refresh)
        hr = (refresh = strdup(old_refresh)) ? S_OK : E_OUTOFMEMORY;
    if (FAILED(hr)) goto done;
    hr = json_string( response, "id_token", &id );
    if (hr == HRESULT_FROM_WIN32( ERROR_NOT_FOUND ) && old_id)
        hr = (id = strdup(old_id)) ? S_OK : E_OUTOFMEMORY;
    if (FAILED(hr)) goto done;
    if (!*refresh || !*id || strchr(refresh, '\n') || strchr(id, '\n'))
    {
        hr = E_INVALIDARG;
        goto done;
    }
    size = strlen(refresh) + strlen(id) + 4;
    if (size > MAX_HTTP_RESPONSE)
    {
        hr = E_INVALIDARG;
        goto done;
    }
    if (!(record = malloc(size)))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    snprintf( record, size, "1\n%s\n%s", refresh, id );
    hr = identity_native_credentials( credential_store, client_id, authority, record, size, NULL );

done:
    if (refresh) SecureZeroMemory( refresh, strlen(refresh) );
    if (record) SecureZeroMemory( record, strlen(record) );
    free( refresh );
    free( id );
    free( record );
    return hr;
}

static HRESULT token_reply( const char *response, const char *old_id, const char *client_id,
                            struct identity_reply *reply )
{
    char *access = NULL, *id = NULL, *scopes = NULL, *client_info = NULL;
    FILETIME now;
    UINT64 seconds;
    UINT32 lifetime;
    HRESULT hr;

    if (FAILED(hr = json_uint( response, "expires_in", &lifetime ))) goto done;
    if (!lifetime)
    {
        hr = E_INVALIDARG;
        goto done;
    }
    if (FAILED(hr = json_string( response, "access_token", &access ))) goto done;
    hr = json_string( response, "id_token", &id );
    if (hr == HRESULT_FROM_WIN32( ERROR_NOT_FOUND ) && old_id)
        hr = (id = strdup(old_id)) ? S_OK : E_OUTOFMEMORY;
    if (FAILED(hr)) goto done;
    if (!*access || !*id)
    {
        hr = E_INVALIDARG;
        goto done;
    }
    if (FAILED(hr = utf8_to_hstring( access, &reply->access_token )) ||
        FAILED(hr = utf8_to_hstring( id, &reply->id_token )) ||
        FAILED(hr = read_account( id, client_id, reply ))) goto done;
    hr = json_string( response, "scope", &scopes );
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32( ERROR_NOT_FOUND )) goto done;
    hr = json_string( response, "client_info", &client_info );
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32( ERROR_NOT_FOUND )) goto done;
    if (scopes && FAILED(hr = utf8_to_hstring( scopes, &reply->scopes ))) goto done;
    if (client_info && FAILED(hr = utf8_to_hstring( client_info, &reply->client_info ))) goto done;
    GetSystemTimeAsFileTime( &now );
    seconds = (((UINT64)now.dwHighDateTime << 32) | now.dwLowDateTime) / 10000000;
    if (seconds < 11644473600)
    {
        hr = E_INVALIDARG;
        goto done;
    }
    reply->expires_at = seconds - 11644473600 + lifetime;
    hr = S_OK;

done:
    if (access) SecureZeroMemory( access, strlen(access) );
    free( access );
    free( id );
    free( scopes );
    free( client_info );
    return hr;
}

/* Azure AD refresh tokens are not bound to the authority they were issued
 * through: a token obtained via "common" or "organizations" also redeems at
 * the user's tenant. Office signs in through one and later asks for tokens at
 * https://login.microsoftonline.com/<tenant>, so fall back to the generic
 * authorities when there is no record under the exact one. The caller checks
 * that a fallback record belongs to the requested tenant. */
static HRESULT lookup_native_tokens( const char *client_id, HSTRING authority, char *record,
                                     DWORD capacity, DWORD *size, BOOL *fallback )
{
    static const WCHAR * const generic[] = {L"organizations", L"common"};
    WCHAR tenant[37];
    HSTRING alternate;
    HRESULT hr;
    UINT32 i;

    *fallback = FALSE;
    hr = identity_native_credentials( credential_lookup, client_id, authority, record, capacity, size );
    if (hr != TOKENS_NOT_FOUND) return hr;
    if (FAILED(identity_authority_tenant( authority, tenant )) ||
        !wcscmp( tenant, L"common" ) || !wcscmp( tenant, L"consumers" )) return hr;
    for (i = 0; i < ARRAY_SIZE(generic); ++i)
    {
        HRESULT alt_hr;

        if (!wcscmp( tenant, generic[i] )) continue;
        if (FAILED(WindowsCreateString( generic[i], wcslen( generic[i] ), &alternate ))) break;
        memset( record, 0, capacity );
        alt_hr = identity_native_credentials( credential_lookup, client_id, alternate, record, capacity, size );
        WindowsDeleteString( alternate );
        if (alt_hr == TOKENS_NOT_FOUND) continue;
        if (SUCCEEDED(alt_hr)) *fallback = TRUE;
        return alt_hr;
    }
    return hr;
}

/* A fallback record may only serve a tenant-specific request for its own tenant. */
static BOOL fallback_tenant_matches( HSTRING authority, const struct identity_reply *account )
{
    WCHAR tenant[37];

    if (FAILED(identity_authority_tenant( authority, tenant ))) return FALSE;
    if (!wcscmp( tenant, L"organizations" )) return TRUE;
    return account->tenant_id && !_wcsicmp( tenant, WindowsGetStringRawBuffer( account->tenant_id, NULL ) );
}

HRESULT identity_device_get_token( const GUID *application_id, HSTRING service, HSTRING authority,
                                   HSTRING account_id, HSTRING login_hint, HANDLE cancel, struct identity_reply *reply )
{
    BOOL fallback;
    char client_id[37], *record = NULL, *refresh, *id, *encoded_refresh = NULL, *encoded_scopes = NULL;
    char *scopes = NULL, *body = NULL, *response = NULL;
    WCHAR path[80];
    struct identity_reply previous = {0};
    DWORD size, status;
    INT32 comparison;
    HRESULT hr;
    ULONG trace_id = InterlockedIncrement( &trace_counter );

    eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_BEGIN, E_PENDING, __builtin_return_address(0) );
    if (!application_id || !reply)
    {
        eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_COMPLETE, E_POINTER, __builtin_return_address(0) );
        return E_POINTER;
    }
    memset( reply, 0, sizeof(*reply) );
    if (cancelled( cancel ))
    {
        hr = reply->error = HRESULT_FROM_WIN32( ERROR_CANCELLED );
        eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_COMPLETE, hr, __builtin_return_address(0) );
        return hr;
    }
    if (FAILED(hr = guid_to_utf8( application_id, client_id )) ||
        FAILED(hr = build_endpoint( authority, L"token", path )) ||
        FAILED(hr = build_scopes( service, &scopes ))) goto done;
    if (!(record = calloc( 1, MAX_HTTP_RESPONSE )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_CACHE, E_PENDING, __builtin_return_address(0) );
    hr = lookup_native_tokens( client_id, authority, record, MAX_HTTP_RESPONSE, &size, &fallback );
    eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_CACHE, hr, __builtin_return_address(0) );
    if (FAILED(hr)) goto done;
    if (size < 5 || size > MAX_HTTP_RESPONSE || record[size - 1] || strncmp(record, "1\n", 2) ||
        !(id = strchr( record + 2, '\n' )))
    {
        hr = E_INVALIDARG;
        goto done;
    }
    refresh = record + 2;
    *id++ = 0;
    if (!*refresh || !*id || strchr(id, '\n') || FAILED(hr = read_account( id, client_id, &previous )))
    {
        hr = E_INVALIDARG;
        goto done;
    }
    if (fallback && !fallback_tenant_matches( authority, &previous ))
    {
        hr = TOKENS_NOT_FOUND;
        goto done;
    }
    if (WindowsGetStringLen(account_id))
    {
        hr = WindowsCompareStringOrdinal( account_id, previous.account_id, &comparison );
        if (FAILED(hr)) goto done;
        if (comparison)
        {
            hr = E_ACCESSDENIED;
            goto done;
        }
    }
    /* The hint is the account's name or, from Office's sign-in page, its object id. */
    if (WindowsGetStringLen(login_hint) &&
        CompareStringOrdinal( WindowsGetStringRawBuffer(login_hint, NULL), WindowsGetStringLen(login_hint),
                              WindowsGetStringRawBuffer(previous.username, NULL), WindowsGetStringLen(previous.username),
                              TRUE ) != CSTR_EQUAL &&
        CompareStringOrdinal( WindowsGetStringRawBuffer(login_hint, NULL), WindowsGetStringLen(login_hint),
                              WindowsGetStringRawBuffer(previous.account_id, NULL), WindowsGetStringLen(previous.account_id),
                              TRUE ) != CSTR_EQUAL)
    {
        hr = E_ACCESSDENIED;
        goto done;
    }
    if (!(encoded_refresh = form_encode(refresh)) || !(encoded_scopes = form_encode(scopes)))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    size = strlen(encoded_refresh) + strlen(encoded_scopes) + strlen(client_id) + 80;
    if (!(body = malloc(size)))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    snprintf( body, size, "grant_type=refresh_token&client_info=1&client_id=%s&refresh_token=%s&scope=%s",
              client_id, encoded_refresh, encoded_scopes );
    eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_REQUEST, E_PENDING, __builtin_return_address(0) );
    hr = http_post( path, body, cancel, &response, &status );
    eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_REQUEST, hr, __builtin_return_address(0) );
    if (FAILED(hr)) goto done;
    if (status != 200)
    {
        hr = E_ACCESSDENIED;
        goto done;
    }
    hr = token_reply( response, id, client_id, reply );
    eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_RESPONSE, hr, __builtin_return_address(0) );
    if (FAILED(hr) || FAILED(hr = WindowsCompareStringOrdinal( previous.account_id, reply->account_id, &comparison ))) goto done;
    if (!reply->scopes && FAILED(hr = utf8_to_hstring( scopes, &reply->scopes ))) goto done;
    if (comparison)
    {
        hr = E_ACCESSDENIED;
        goto done;
    }
    eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_PERSIST, E_PENDING, __builtin_return_address(0) );
    hr = cancelled( cancel ) ? HRESULT_FROM_WIN32( ERROR_CANCELLED ) :
                              save_native_tokens( response, refresh, id, client_id, authority );
    eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_PERSIST, hr, __builtin_return_address(0) );

done:
    identity_reply_clear( &previous );
    if (FAILED(hr))
    {
        identity_reply_clear( reply );
        reply->error = hr;
    }
    if (record) SecureZeroMemory( record, MAX_HTTP_RESPONSE );
    if (encoded_refresh) SecureZeroMemory( encoded_refresh, strlen(encoded_refresh) );
    if (body) SecureZeroMemory( body, strlen(body) );
    if (response) SecureZeroMemory( response, strlen(response) );
    free( record );
    free( encoded_refresh );
    free( encoded_scopes );
    free( scopes );
    free( body );
    free( response );
    eagle_trace_native_identity( trace_id, 3, EAGLE_IDENTITY_COMPLETE, hr, __builtin_return_address(0) );
    return hr;
}

/* Office asks for tokens from several threads at once; each request that
 * misses the cache would start its own browser sign-in, and the user would
 * see a prompt with a different code for every one of them. Run one
 * interactive sign-in at a time; the others then find its tokens. */
static SRWLOCK interactive_lock = SRWLOCK_INIT;
static DWORD interactive_owner;
static BOOL interactive_declined; /* the user cancelled the last sign-in */
static HANDLE interactive_idle;
static INIT_ONCE interactive_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK interactive_initialize( INIT_ONCE *once, void *param, void **context )
{
    return !!(interactive_idle = CreateEventW( NULL, TRUE, TRUE, NULL ));
}

/* Returns S_OK with *owned set when this call must release, S_OK without it
 * when this thread already runs a sign-in, or ERROR_CANCELLED, also when
 * the user cancelled the sign-in this call waited for. *waited is set when
 * another sign-in finished first. */
static HRESULT begin_interactive( HANDLE cancel, BOOL *owned, BOOL *waited )
{
    HANDLE handles[2];
    DWORD count, ret;
    MSG msg;

    *owned = *waited = FALSE;
    if (!InitOnceExecuteOnce( &interactive_once, interactive_initialize, NULL, NULL ))
        return HRESULT_FROM_WIN32( GetLastError() );
    for (;;)
    {
        AcquireSRWLockExclusive( &interactive_lock );
        if (!interactive_owner || interactive_owner == GetCurrentThreadId())
        {
            if (*waited && interactive_declined)
            {
                ReleaseSRWLockExclusive( &interactive_lock );
                return HRESULT_FROM_WIN32( ERROR_CANCELLED );
            }
            if (!interactive_owner)
            {
                interactive_owner = GetCurrentThreadId();
                ResetEvent( interactive_idle );
                *owned = TRUE;
            }
            ReleaseSRWLockExclusive( &interactive_lock );
            return S_OK;
        }
        ReleaseSRWLockExclusive( &interactive_lock );
        *waited = TRUE;
        handles[0] = interactive_idle;
        handles[1] = cancel;
        count = cancel ? 2 : 1;
        /* Keep messages flowing, as the prompt itself would. */
        ret = MsgWaitForMultipleObjects( count, handles, FALSE, INFINITE, QS_ALLINPUT );
        if (ret == WAIT_OBJECT_0 + 1 && cancel) return HRESULT_FROM_WIN32( ERROR_CANCELLED );
        if (ret == WAIT_OBJECT_0 + count)
        {
            while (PeekMessageW( &msg, NULL, 0, 0, PM_REMOVE ))
            {
                TranslateMessage( &msg );
                DispatchMessageW( &msg );
            }
        }
        else if (ret == WAIT_FAILED) return HRESULT_FROM_WIN32( GetLastError() );
    }
}

static void end_interactive( BOOL owned, BOOL declined )
{
    if (!owned) return;
    AcquireSRWLockExclusive( &interactive_lock );
    interactive_owner = 0;
    interactive_declined = declined;
    SetEvent( interactive_idle );
    ReleaseSRWLockExclusive( &interactive_lock );
}

HRESULT identity_device_authorize( const GUID *application_id, HSTRING service, HSTRING authority, HSTRING login_hint,
                                   BOOL force, HANDLE cancel, struct identity_reply *reply )
{
    char client_id[37], *scopes = NULL, *encoded_scopes = NULL, *body = NULL, *response = NULL;
    char *device_code = NULL, *encoded_code = NULL, *user_code = NULL, *verification_uri = NULL;
    char *verification_uri_complete = NULL, *error = NULL;
    struct device_prompt *prompt = NULL;
    UINT32 expires = 900, interval = 5, elapsed = 0;
    DWORD status;
    SIZE_T size;
    HRESULT hr = E_FAIL;
    ULONG trace_id = InterlockedIncrement( &trace_counter );
    WCHAR device_path[80], token_path[80];
    BOOL owned = FALSE, waited = FALSE, declined = FALSE;

    eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_BEGIN, E_PENDING, __builtin_return_address(0) );
    if (!application_id || !reply)
    {
        eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_COMPLETE, E_POINTER, __builtin_return_address(0) );
        return E_POINTER;
    }
    memset( reply, 0, sizeof(*reply) );
    /* Office forces authentication after the user types their address on its sign-in
     * page. If the keyring already holds that account's working token, as it does just
     * after the prompt at first start, a second device code proves nothing more. */
    if (!force || (login_hint && WindowsGetStringLen( login_hint )))
    {
        eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_CACHE, E_PENDING, __builtin_return_address(0) );
        hr = identity_device_get_token( application_id, service, authority, NULL, login_hint, cancel, reply );
        eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_CACHE, hr, __builtin_return_address(0) );
    }
    if (SUCCEEDED(hr))
    {
        eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_COMPLETE, S_OK, __builtin_return_address(0) );
        return S_OK;
    }
    if (hr == HRESULT_FROM_WIN32( ERROR_SERVICE_NOT_ACTIVE ))
    {
        static const WCHAR message[] = L"Secure credential storage is unavailable. Start or unlock a Secret Service-compatible keyring and try again.";
        WindowsCreateString( message, ARRAY_SIZE(message) - 1, &reply->error_message );
        eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_COMPLETE, hr, __builtin_return_address(0) );
        return hr;
    }
    identity_reply_clear( reply );
    if (cancelled( cancel ))
    {
        hr = reply->error = HRESULT_FROM_WIN32( ERROR_CANCELLED );
        eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_COMPLETE, hr, __builtin_return_address(0) );
        return hr;
    }
    if (FAILED(hr = begin_interactive( cancel, &owned, &waited )))
    {
        reply->error = hr;
        eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_COMPLETE, hr, __builtin_return_address(0) );
        return hr;
    }
    /* A sign-in that finished while this request waited has the tokens. */
    if (waited && !force && SUCCEEDED(identity_device_get_token( application_id, service, authority, NULL,
                                                              login_hint, cancel, reply )))
    {
        end_interactive( owned, FALSE );
        eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_COMPLETE, S_OK, __builtin_return_address(0) );
        return S_OK;
    }
    identity_reply_clear( reply );
    if (FAILED(hr = guid_to_utf8( application_id, client_id )) ||
        FAILED(hr = build_endpoint( authority, L"devicecode", device_path )) ||
        FAILED(hr = build_endpoint( authority, L"token", token_path )) ||
        FAILED(hr = build_scopes( service, &scopes )))
        goto done;
    if (!(encoded_scopes = form_encode( scopes )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    size = strlen( client_id ) + strlen( encoded_scopes ) + 32;
    if (!(body = malloc( size )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    snprintf( body, size, "client_id=%s&scope=%s", client_id, encoded_scopes );
    eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_REQUEST, E_PENDING, __builtin_return_address(0) );
    hr = http_post( device_path, body, cancel, &response, &status );
    eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_REQUEST, hr, __builtin_return_address(0) );
    if (FAILED(hr)) goto done;
    if (status != 200)
    {
        hr = E_ACCESSDENIED;
        goto done;
    }
    if (FAILED(hr = json_string( response, "device_code", &device_code )) ||
        FAILED(hr = json_string( response, "user_code", &user_code )) ||
        FAILED(hr = json_string( response, "verification_uri", &verification_uri )))
        goto done;
    json_uint( response, "expires_in", &expires );
    json_uint( response, "interval", &interval );
    expires = min( max( expires, 60 ), 3600 );
    interval = min( max( interval, 1 ), 60 );
    if (cancelled( cancel ))
    {
        hr = HRESULT_FROM_WIN32( ERROR_CANCELLED );
        goto done;
    }
    json_string( response, "verification_uri_complete", &verification_uri_complete );
    eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_PROMPT, E_PENDING, __builtin_return_address(0) );
    hr = prompt_start( verification_uri, verification_uri_complete, user_code, cancel, &prompt );
    eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_PROMPT, hr, __builtin_return_address(0) );
    if (FAILED(hr)) goto done;
    if (!(encoded_code = form_encode( device_code )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    size = strlen( client_id ) + strlen( encoded_code ) + 112;
    free( body );
    if (!(body = malloc( size )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    snprintf( body, size, "grant_type=urn%%3Aietf%%3Aparams%%3Aoauth%%3Agrant-type%%3Adevice_code&client_info=1&client_id=%s&device_code=%s",
              client_id, encoded_code );
    do
    {
        if (prompt_wait( prompt, cancel, interval, &declined ))
        {
            hr = HRESULT_FROM_WIN32( ERROR_CANCELLED );
            goto done;
        }
        elapsed += interval;
        free( response );
        response = NULL;
        free( error );
        error = NULL;
        eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_REQUEST, E_PENDING, __builtin_return_address(0) );
        hr = http_post( token_path, body, cancel, &response, &status );
        eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_REQUEST, hr, __builtin_return_address(0) );
        if (FAILED(hr)) goto done;
        if (status == 200) break;
        if (FAILED(json_string( response, "error", &error )))
        {
            hr = E_ACCESSDENIED;
            goto done;
        }
        if (!strcmp( error, "slow_down" )) interval += 5;
        else if (strcmp( error, "authorization_pending" ))
        {
            declined = !strcmp( error, "authorization_declined" );
            hr = declined ? HRESULT_FROM_WIN32( ERROR_CANCELLED ) : E_ACCESSDENIED;
            goto done;
        }
    } while (elapsed < expires);
    if (status != 200)
    {
        hr = HRESULT_FROM_WIN32( ERROR_TIMEOUT );
        goto done;
    }
    if (cancelled( cancel ))
    {
        hr = HRESULT_FROM_WIN32( ERROR_CANCELLED );
        goto done;
    }
    hr = token_reply( response, NULL, client_id, reply );
    eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_RESPONSE, hr, __builtin_return_address(0) );
    if (FAILED(hr)) goto done;
    if (!reply->scopes && FAILED(hr = utf8_to_hstring( scopes, &reply->scopes ))) goto done;
    eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_PERSIST, E_PENDING, __builtin_return_address(0) );
    hr = save_native_tokens( response, NULL, NULL, client_id, authority );
    eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_PERSIST, hr, __builtin_return_address(0) );
    if (FAILED(hr)) goto done;
    reply->error = S_OK;
    hr = S_OK;

done:
    if (FAILED(hr))
    {
        identity_reply_clear( reply );
        reply->error = hr;
    }
    free( scopes );
    free( encoded_scopes );
    free( body );
    free( response );
    free( device_code );
    free( encoded_code );
    prompt_finish( prompt );
    free( user_code );
    free( verification_uri );
    free( verification_uri_complete );
    free( error );
    end_interactive( owned, declined );
    eagle_trace_native_identity( trace_id, 2, EAGLE_IDENTITY_COMPLETE, hr, __builtin_return_address(0) );
    return hr;
}

/* Personal Microsoft accounts. Office asks for them with a 16-digit client id, which
 * login.microsoftonline.com rejects; login.live.com serves those clients. The keyring
 * record is "2\nrefresh token\naccount id\nuser name". */
#define MSA_HOST L"login.live.com"
#define MSA_CONNECT_PATH L"/oauth20_connect.srf"
#define MSA_TOKEN_PATH L"/oauth20_token.srf"

BOOL identity_is_msa_client( HSTRING client_id )
{
    UINT32 length, i;
    const WCHAR *value = WindowsGetStringRawBuffer( client_id, &length );

    if (length != 16) return FALSE;
    for (i = 0; i < length; ++i)
        if (!iswxdigit( value[i] )) return FALSE;
    return TRUE;
}

static HRESULT msa_client_utf8( HSTRING client_id, char client[17] )
{
    UINT32 length;
    const WCHAR *value = WindowsGetStringRawBuffer( client_id, &length );

    if (length != 16 || !WideCharToMultiByte( CP_UTF8, 0, value, 16, client, 16, NULL, NULL )) return E_INVALIDARG;
    client[16] = 0;
    return S_OK;
}

static HRESULT msa_authority( HSTRING *authority )
{
    return WindowsCreateString( L"consumers", 9, authority );
}

/* login.microsoftonline.com returns client_info, base64url of {"uid":oid,"utid":tid}, when asked
 * (Office asks with x-client-info); Office's token library builds the account from it and fails
 * with "An unexpected error occurred" (649k9, code 0) without it. login.live.com does not return
 * one, so build it from the id token's oid and tid, as the work account server would. */
static HRESULT msa_client_info( const char *id_token, struct identity_reply *reply, char **name_out )
{
    static const char format[] = "{\"uid\":\"%s\",\"utid\":\"%s\"}";
    char *claims = NULL, *oid = NULL, *tid = NULL, *name = NULL, *json = NULL, *encoded = NULL, *cursor;
    DWORD size = 0;
    SIZE_T length;
    HRESULT hr;

    *name_out = NULL;
    if (FAILED(hr = token_claims( id_token, &claims ))) return hr;
    if (FAILED(hr = json_string( claims, "oid", &oid )) || FAILED(hr = json_string( claims, "tid", &tid ))) goto done;
    if (!*oid || !*tid || strchr( oid, '"' ) || strchr( tid, '"' ))
    {
        hr = E_INVALIDARG;
        goto done;
    }
    if (SUCCEEDED(json_string( claims, "name", &name )) && *name)
    {
        *name_out = name;
        name = NULL;
    }
    length = sizeof(format) + strlen( oid ) + strlen( tid );
    if (!(json = malloc( length )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    snprintf( json, length, format, oid, tid );
    if (!CryptBinaryToStringA( (BYTE *)json, strlen( json ), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, NULL, &size ) ||
        !(encoded = malloc( size )) ||
        !CryptBinaryToStringA( (BYTE *)json, strlen( json ), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, encoded, &size ))
    {
        hr = encoded || !size ? E_FAIL : E_OUTOFMEMORY;
        goto done;
    }
    for (cursor = encoded; *cursor && *cursor != '='; ++cursor)
        if (*cursor == '+') *cursor = '-';
        else if (*cursor == '/') *cursor = '_';
    *cursor = 0;
    hr = utf8_to_hstring( encoded, &reply->client_info );

done:
    free( claims );
    free( oid );
    free( tid );
    free( name );
    free( json );
    free( encoded );
    return hr;
}

/* Fills the reply from a token response, and returns the account's id and name. */
static HRESULT msa_token_reply( const char *response, const char *known_id, const char *known_name,
                                char **account_out, char **username_out, struct identity_reply *reply )
{
    char *access = NULL, *id_token = NULL, *account = NULL, *username = NULL, *scopes = NULL, *name_from_token = NULL;
    FILETIME now;
    UINT64 seconds;
    UINT32 lifetime = 3600;
    HRESULT hr;

    if (FAILED(hr = json_string( response, "access_token", &access ))) goto done;
    json_uint( response, "expires_in", &lifetime );
    if (FAILED(json_string( response, "user_id", &account )) && known_id && !(account = strdup( known_id )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    if (known_name && !(username = strdup( known_name )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    if (SUCCEEDED(json_string( response, "id_token", &id_token )) && *id_token)
    {
        char *name = NULL;

        utf8_to_hstring( id_token, &reply->id_token );
        if (FAILED(msa_client_info( id_token, reply, &name )))
            WARN( "no client_info: the id token has no oid or tid\n" );
        free( name_from_token );
        name_from_token = name;
    }
    if (!account || !*account)
    {
        hr = E_INVALIDARG;
        goto done;
    }
    if (FAILED(hr = utf8_to_hstring( access, &reply->access_token )) ||
        FAILED(hr = utf8_to_hstring( account, &reply->account_id ))) goto done;
    if (username && *username &&
        (FAILED(hr = utf8_to_hstring( username, &reply->username )) ||
         FAILED(hr = utf8_to_hstring( name_from_token ? name_from_token : username, &reply->display_name )))) goto done;
    if (FAILED(hr = WindowsCreateString( consumer_tenant, ARRAY_SIZE(consumer_tenant) - 1, &reply->tenant_id ))) goto done;
    if (SUCCEEDED(json_string( response, "scope", &scopes )) && scopes)
        utf8_to_hstring( scopes, &reply->scopes );
    GetSystemTimeAsFileTime( &now );
    seconds = (((UINT64)now.dwHighDateTime << 32) | now.dwLowDateTime) / 10000000;
    reply->expires_at = seconds - 11644473600 + (lifetime ? lifetime : 3600);
    reply->error = S_OK;
    if (account_out) { *account_out = account; account = NULL; }
    if (username_out) { *username_out = username; username = NULL; }
    hr = S_OK;

done:
    if (access) SecureZeroMemory( access, strlen(access) );
    free( access );
    free( id_token );
    free( account );
    free( username );
    free( scopes );
    free( name_from_token );
    return hr;
}

static HRESULT msa_save( const char *client, const char *response, const char *old_refresh,
                         const char *account, const char *username )
{
    char *refresh = NULL, *record = NULL;
    HSTRING authority = NULL;
    SIZE_T size;
    HRESULT hr;

    hr = json_string( response, "refresh_token", &refresh );
    if (hr == HRESULT_FROM_WIN32( ERROR_NOT_FOUND ) && old_refresh)
        hr = (refresh = strdup( old_refresh )) ? S_OK : E_OUTOFMEMORY;
    if (FAILED(hr)) goto done;
    size = strlen( refresh ) + strlen( account ) + strlen( username ? username : "" ) + 6;
    if (size > MAX_HTTP_RESPONSE || strchr( refresh, '\n' ))
    {
        hr = E_INVALIDARG;
        goto done;
    }
    if (!(record = malloc( size )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    snprintf( record, size, "2\n%s\n%s\n%s", refresh, account, username ? username : "" );
    if (SUCCEEDED(hr = msa_authority( &authority )))
        hr = identity_native_credentials( credential_store, client, authority, record, size, NULL );

done:
    if (refresh) SecureZeroMemory( refresh, strlen(refresh) );
    if (record) SecureZeroMemory( record, strlen(record) );
    free( refresh );
    free( record );
    WindowsDeleteString( authority );
    return hr;
}

/* Splits a stored record in place. */
static HRESULT msa_lookup( const char *client, char *record, char **refresh, char **account, char **username )
{
    HSTRING authority = NULL;
    DWORD size = 0;
    HRESULT hr;

    if (FAILED(hr = msa_authority( &authority ))) return hr;
    hr = identity_native_credentials( credential_lookup, client, authority, record, MAX_HTTP_RESPONSE, &size );
    WindowsDeleteString( authority );
    if (FAILED(hr)) return hr;
    if (size < 5 || record[size - 1] || strncmp( record, "2\n", 2 )) return E_INVALIDARG;
    *refresh = record + 2;
    if (!(*account = strchr( *refresh, '\n' ))) return E_INVALIDARG;
    *(*account)++ = 0;
    if (!(*username = strchr( *account, '\n' ))) return E_INVALIDARG;
    *(*username)++ = 0;
    return **refresh && **account ? S_OK : E_INVALIDARG;
}

/* login.live.com refuses the whole grant ("invalid_grant: one or more scopes requested
 * are unauthorized") when Office's personal account clients ask for offline_access,
 * but returns a refresh token without it. So ask for exactly what Office asked for,
 * minus offline_access, and none of the defaults the work account flow adds. */
static HRESULT msa_scopes( HSTRING service, char **out )
{
    static const char skip[] = "offline_access";
    char *requested = NULL, *cursor, *end;
    SIZE_T length;
    HRESULT hr;

    *out = NULL;
    if (FAILED(hr = hstring_to_utf8( service, &requested ))) return hr;
    if (!strcmp( requested, "https://events.data.microsoft.com/OneCollector/1.0/" ))
    {
        free( requested );
        return E_INVALIDARG;
    }
    if (!(*out = calloc( 1, strlen( requested ) + 1 )))
    {
        free( requested );
        return E_OUTOFMEMORY;
    }
    for (cursor = requested; *cursor; cursor = end)
    {
        while (*cursor == ' ') ++cursor;
        if (!(length = strcspn( cursor, " " ))) break;
        end = cursor + length;
        if (length == sizeof(skip) - 1 && !memcmp( cursor, skip, length )) continue;
        if (**out) strcat( *out, " " );
        strncat( *out, cursor, length );
    }
    free( requested );
    if (**out) return S_OK;
    free( *out );
    *out = NULL;
    return E_INVALIDARG;
}

/* Logs why login.live.com refused a request; the reply holds no secrets when it is an error. */
static void msa_warn_error( const char *what, DWORD status, const char *response )
{
    char *error = NULL, *description = NULL;

    if (response)
    {
        json_string( response, "error", &error );
        json_string( response, "error_description", &description );
    }
    WARN( "%s: status %lu, error %s: %s\n", what, status, debugstr_a( error ), debugstr_a( description ) );
    free( error );
    free( description );
}

HRESULT identity_msa_list_accounts( HSTRING client_id, HANDLE cancel, struct identity_reply *reply )
{
    char client[17], *record, *refresh, *account, *username;
    DWORD count = 0, account_size, username_size, offset;
    HRESULT hr;

    memset( reply, 0, sizeof(*reply) );
    if (FAILED(hr = msa_client_utf8( client_id, client ))) return hr;
    if (!(record = calloc( 1, MAX_HTTP_RESPONSE ))) return E_OUTOFMEMORY;
    hr = msa_lookup( client, record, &refresh, &account, &username );
    if (SUCCEEDED(hr) && *username)
    {
        account_size = strlen( account );
        username_size = strlen( username );
        count = 1;
    }
    else account_size = username_size = 0;
    offset = sizeof(count) + (count ? 2 * sizeof(DWORD) + account_size + username_size : 0);
    if (!(reply->accounts = malloc( offset )))
    {
        SecureZeroMemory( record, MAX_HTTP_RESPONSE );
        free( record );
        return E_OUTOFMEMORY;
    }
    memcpy( reply->accounts, &count, sizeof(count) );
    if (count)
    {
        BYTE *cursor = reply->accounts + sizeof(count);
        memcpy( cursor, &account_size, sizeof(DWORD) ); cursor += sizeof(DWORD);
        memcpy( cursor, account, account_size ); cursor += account_size;
        memcpy( cursor, &username_size, sizeof(DWORD) ); cursor += sizeof(DWORD);
        memcpy( cursor, username, username_size );
    }
    reply->accounts_size = offset;
    SecureZeroMemory( record, MAX_HTTP_RESPONSE );
    free( record );
    return S_OK;
}

HRESULT identity_msa_get_token( HSTRING client_id, HSTRING service, HSTRING login_hint, HANDLE cancel,
                                struct identity_reply *reply )
{
    char client[17], *record, *refresh, *account, *username, *scopes = NULL, *body = NULL, *response = NULL;
    char *encoded_refresh = NULL, *encoded_scopes = NULL;
    DWORD status;
    SIZE_T size;
    HRESULT hr;

    memset( reply, 0, sizeof(*reply) );
    if (FAILED(hr = msa_client_utf8( client_id, client ))) return hr;
    if (!(record = calloc( 1, MAX_HTTP_RESPONSE ))) return E_OUTOFMEMORY;
    if (FAILED(hr = msa_lookup( client, record, &refresh, &account, &username ))) goto done;
    if (login_hint && WindowsGetStringLen( login_hint ))
    {
        UINT32 length;
        const WCHAR *hint = WindowsGetStringRawBuffer( login_hint, &length );
        WCHAR stored[512];
        if (!MultiByteToWideChar( CP_UTF8, 0, username, -1, stored, ARRAY_SIZE(stored) ) || _wcsicmp( hint, stored ))
        {
            hr = E_ACCESSDENIED;
            goto done;
        }
    }
    if (FAILED(hr = msa_scopes( service, &scopes ))) goto done;
    if (!(encoded_refresh = form_encode( refresh )) || !(encoded_scopes = form_encode( scopes )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    size = strlen( encoded_refresh ) + strlen( encoded_scopes ) + 80;
    if (!(body = malloc( size )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    snprintf( body, size, "grant_type=refresh_token&client_id=%s&refresh_token=%s&scope=%s",
              client, encoded_refresh, encoded_scopes );
    if (FAILED(hr = http_post_to( MSA_HOST, MSA_TOKEN_PATH, body, cancel, &response, &status ))) goto done;
    if (status != 200)
    {
        msa_warn_error( "refresh", status, response );
        hr = E_ACCESSDENIED;
        goto done;
    }
    if (FAILED(hr = msa_token_reply( response, account, username, NULL, NULL, reply ))) goto done;
    hr = msa_save( client, response, refresh, account, username );

done:
    if (FAILED(hr))
    {
        identity_reply_clear( reply );
        reply->error = hr;
    }
    SecureZeroMemory( record, MAX_HTTP_RESPONSE );
    free( record );
    if (encoded_refresh) SecureZeroMemory( encoded_refresh, strlen(encoded_refresh) );
    if (body) SecureZeroMemory( body, strlen(body) );
    free( encoded_refresh );
    free( encoded_scopes );
    free( scopes );
    free( body );
    free( response );
    return hr;
}

HRESULT identity_msa_authorize( HSTRING client_id, HSTRING service, HSTRING login_hint, BOOL force,
                                HANDLE cancel, struct identity_reply *reply )
{
    char client[17], *scopes = NULL, *encoded_scopes = NULL, *body = NULL, *response = NULL;
    char *device_code = NULL, *encoded_code = NULL, *user_code = NULL, *verification_uri = NULL, *error = NULL;
    char *verification_uri_complete = NULL, *account = NULL, *username = NULL, *hint = NULL;
    struct device_prompt *prompt = NULL;
    UINT32 expires = 900, interval = 5, elapsed = 0;
    BOOL owned = FALSE, waited = FALSE, declined = FALSE;
    DWORD status = 0;
    SIZE_T size;
    HRESULT hr;

    memset( reply, 0, sizeof(*reply) );
    if (FAILED(hr = msa_client_utf8( client_id, client ))) return hr;
    if (SUCCEEDED(identity_msa_get_token( client_id, service, login_hint, cancel, reply ))) return S_OK;
    identity_reply_clear( reply );
    if (cancelled( cancel )) return reply->error = HRESULT_FROM_WIN32( ERROR_CANCELLED );
    if (FAILED(hr = begin_interactive( cancel, &owned, &waited )))
    {
        reply->error = hr;
        return hr;
    }
    if (waited && SUCCEEDED(identity_msa_get_token( client_id, service, login_hint, cancel, reply )))
    {
        end_interactive( owned, FALSE );
        return S_OK;
    }
    identity_reply_clear( reply );
    if (FAILED(hr = msa_scopes( service, &scopes ))) goto done;
    if (!(encoded_scopes = form_encode( scopes )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    size = strlen( encoded_scopes ) + 80;
    if (!(body = malloc( size )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    snprintf( body, size, "client_id=%s&scope=%s&response_type=device_code", client, encoded_scopes );
    if (FAILED(hr = http_post_to( MSA_HOST, MSA_CONNECT_PATH, body, cancel, &response, &status ))) goto done;
    if (status != 200)
    {
        msa_warn_error( "device code", status, response );
        hr = E_ACCESSDENIED;
        goto done;
    }
    if (FAILED(hr = json_string( response, "device_code", &device_code )) ||
        FAILED(hr = json_string( response, "user_code", &user_code )) ||
        FAILED(hr = json_string( response, "verification_uri", &verification_uri ))) goto done;
    json_uint( response, "expires_in", &expires );
    json_uint( response, "interval", &interval );
    expires = min( max( expires, 60 ), 3600 );
    interval = min( max( interval, 1 ), 60 );
    json_string( response, "verification_uri_complete", &verification_uri_complete );
    if (FAILED(hr = prompt_start( verification_uri, verification_uri_complete, user_code, cancel, &prompt )))
        goto done;
    if (!(encoded_code = form_encode( device_code )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    free( body );
    size = strlen( encoded_code ) + 112;
    if (!(body = malloc( size )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    snprintf( body, size, "grant_type=urn%%3Aietf%%3Aparams%%3Aoauth%%3Agrant-type%%3Adevice_code&client_id=%s&device_code=%s",
              client, encoded_code );
    do
    {
        if (prompt_wait( prompt, cancel, interval, &declined ))
        {
            hr = HRESULT_FROM_WIN32( ERROR_CANCELLED );
            goto done;
        }
        elapsed += interval;
        free( response );
        response = NULL;
        free( error );
        error = NULL;
        if (FAILED(hr = http_post_to( MSA_HOST, MSA_TOKEN_PATH, body, cancel, &response, &status ))) goto done;
        if (status == 200) break;
        if (FAILED(json_string( response, "error", &error )))
        {
            msa_warn_error( "device code poll", status, response );
            hr = E_ACCESSDENIED;
            goto done;
        }
        if (!strcmp( error, "slow_down" )) interval += 5;
        else if (strcmp( error, "authorization_pending" ))
        {
            msa_warn_error( "device code poll", status, response );
            declined = !strcmp( error, "authorization_declined" );
            hr = declined ? HRESULT_FROM_WIN32( ERROR_CANCELLED ) : E_ACCESSDENIED;
            goto done;
        }
    } while (elapsed < expires);
    if (status != 200)
    {
        hr = HRESULT_FROM_WIN32( ERROR_TIMEOUT );
        goto done;
    }
    if (login_hint && WindowsGetStringLen( login_hint ) && FAILED(hr = hstring_to_utf8( login_hint, &hint ))) goto done;
    if (FAILED(hr = msa_token_reply( response, NULL, hint, &account, &username, reply ))) goto done;
    if (!reply->scopes) utf8_to_hstring( scopes, &reply->scopes );
    hr = msa_save( client, response, NULL, account, username );

done:
    if (FAILED(hr))
    {
        identity_reply_clear( reply );
        reply->error = hr;
    }
    free( scopes ); free( encoded_scopes ); free( body ); free( response ); free( device_code );
    prompt_finish( prompt );
    free( encoded_code ); free( user_code ); free( verification_uri ); free( verification_uri_complete );
    free( error ); free( account ); free( username ); free( hint );
    end_interactive( owned, declined );
    return hr;
}
