/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Check that a maximized MDI child draws no frame inside its MDI client.
 *
 * Usage: mdi-max-frame.exe
 * The MDI client places a maximized child so that its frame lies outside the
 * client's own area. Office grows the MDI client before the child follows,
 * and Wine then drew the child's frame inside it: PowerPoint showed a white
 * line along the old edge of its document area at every step of a resize.
 * This moves a maximized child inside a larger, blue MDI client, as during
 * that step, repaints its frame and reads the pixels where the frame is.
 * Prints one "ok"/"FAIL" line per check.
 */
#include <windows.h>
#include <stdio.h>

static int failures;

static void check( BOOL ok, const char *what, COLORREF value )
{
    printf( "%s %s: %06lx\n", ok ? "ok" : "FAIL", what, (unsigned long)value );
    if (!ok) failures++;
}

static void pump(void)
{
    MSG msg;
    DWORD end = GetTickCount() + 300;

    while (GetTickCount() < end)
    {
        while (PeekMessageW( &msg, 0, 0, 0, PM_REMOVE ))
        {
            TranslateMessage( &msg );
            DispatchMessageW( &msg );
        }
        Sleep( 10 );
    }
}

static WNDPROC client_proc;

static LRESULT CALLBACK client_subclass( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    /* keep the maximized child where the test puts it */
    if (msg == WM_SIZE) return DefWindowProcW( hwnd, msg, wparam, lparam );
    return CallWindowProcW( client_proc, hwnd, msg, wparam, lparam );
}

static LRESULT CALLBACK child_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    if (msg == WM_ERASEBKGND) return 1; /* like Office, which draws with the GPU */
    if (msg == WM_PAINT)
    {
        PAINTSTRUCT ps;
        BeginPaint( hwnd, &ps );
        EndPaint( hwnd, &ps );
        return 0;
    }
    return DefMDIChildProcW( hwnd, msg, wparam, lparam );
}

static LRESULT CALLBACK frame_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    return DefFrameProcW( hwnd, (HWND)GetWindowLongPtrW( hwnd, GWLP_USERDATA ), msg, wparam, lparam );
}

int main(void)
{
    WNDCLASSW frame_class = {0}, child_class = {0};
    CLIENTCREATESTRUCT ccs = {0};
    HWND frame, client, child;
    HBRUSH blue = CreateSolidBrush( RGB( 0, 0, 255 ) );
    RECT rect, area;
    COLORREF pixel;
    HDC hdc;
    int x, y;

    frame_class.lpfnWndProc = frame_proc;
    frame_class.hInstance = GetModuleHandleW( NULL );
    frame_class.lpszClassName = L"MdiMaxFrame";
    frame_class.hbrBackground = blue;
    RegisterClassW( &frame_class );
    child_class.lpfnWndProc = child_proc;
    child_class.hInstance = GetModuleHandleW( NULL );
    child_class.lpszClassName = L"MdiMaxChild";
    RegisterClassW( &child_class );

    frame = CreateWindowW( L"MdiMaxFrame", L"MDI frame", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_VISIBLE,
                           100, 100, 600, 400, NULL, NULL, NULL, NULL );
    client = CreateWindowW( L"MDICLIENT", NULL, WS_CHILD | WS_CLIPCHILDREN | WS_VISIBLE,
                            0, 0, 400, 300, frame, NULL, NULL, &ccs );
    SetWindowLongPtrW( frame, GWLP_USERDATA, (LONG_PTR)client );
    SetClassLongPtrW( client, GCLP_HBRBACKGROUND, (LONG_PTR)blue );
    child = CreateWindowExW( WS_EX_MDICHILD, L"MdiMaxChild", L"Document", WS_CHILD | WS_VISIBLE | WS_OVERLAPPEDWINDOW,
                             0, 0, 200, 150, client, NULL, NULL, NULL );
    SendMessageW( client, WM_MDIMAXIMIZE, (WPARAM)child, 0 );
    pump();
    check( (GetWindowLongW( child, GWL_STYLE ) & WS_MAXIMIZE) != 0, "child maximized", 0 );

    /* the MDI client grows, the child is still at its maximized size */
    client_proc = (WNDPROC)SetWindowLongPtrW( client, GWLP_WNDPROC, (LONG_PTR)client_subclass );
    GetWindowRect( child, &rect );
    MapWindowPoints( NULL, client, (POINT *)&rect, 2 );
    SetWindowPos( client, 0, 0, 0, 560, 340, SWP_NOZORDER | SWP_NOACTIVATE );
    InvalidateRect( client, NULL, TRUE );
    UpdateWindow( client );
    RedrawWindow( child, NULL, NULL, RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW );
    pump();

    /* the child's frame: from its window edge to its client area, on the right */
    GetClientRect( child, &area );
    MapWindowPoints( child, client, (POINT *)&area, 2 );
    hdc = GetDC( client );
    y = (area.top + area.bottom) / 2;
    for (x = area.right; x < rect.right; x++)
    {
        char what[64];
        pixel = GetPixel( hdc, x, y );
        sprintf( what, "pixel %d of the right frame is not drawn", (int)(x - area.right) );
        check( pixel == RGB( 0, 0, 255 ) || pixel == RGB( 0, 0, 0 ) || pixel == CLR_INVALID, what, pixel );
    }
    ReleaseDC( client, hdc );

    DestroyWindow( frame );
    printf( "%s\n", failures ? "FAIL" : "PASS" );
    return failures != 0;
}
