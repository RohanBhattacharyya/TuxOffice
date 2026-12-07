/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <windows.h>
#include <stdio.h>

static BOOL moved;

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_PAINT)
    {
        PAINTSTRUCT ps;
        RECT rect;
        HDC dc = BeginPaint(hwnd, &ps);
        HBRUSH brush = CreateSolidBrush(moved ? RGB(30, 180, 90) : RGB(190, 35, 70));

        GetClientRect(hwnd, &rect);
        FillRect(dc, &rect, brush);
        DeleteObject(brush);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

int main(int argc, char **argv)
{
    WNDCLASSW cls = {.lpfnWndProc = window_proc, .lpszClassName = L"MaximizedRepaint"};
    MONITORINFO monitor = {.cbSize = sizeof(monitor)};
    DWORD start;
    HWND hwnd;
    MSG msg;

    if (argc != 3) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!RegisterClassW(&cls)) return 1;
    hwnd = CreateWindowW(cls.lpszClassName, L"Maximized repaint regression", WS_OVERLAPPEDWINDOW,
                         120, 120, 600, 400, NULL, NULL, NULL, NULL);
    if (!hwnd || !GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &monitor)) return 1;

    ShowWindow(hwnd, SW_SHOWMAXIMIZED);
    UpdateWindow(hwnd);
    for (start = GetTickCount(); GetTickCount() - start < 30000; )
    {
        if (GetFileAttributesA(argv[2]) != INVALID_FILE_ATTRIBUTES)
        {
            DestroyWindow(hwnd);
            return 0;
        }
        if (!moved && GetFileAttributesA(argv[1]) != INVALID_FILE_ATTRIBUTES)
        {
            /* OneNote moves its maximized window to the work area's origin
             * without reducing its size, which still includes the frame. */
            if (!SetWindowPos(hwnd, NULL, monitor.rcWork.left, monitor.rcWork.top, 0, 0,
                              SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE))
                return 1;
            moved = TRUE;
            InvalidateRect(hwnd, NULL, FALSE);
            UpdateWindow(hwnd);
        }
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(20);
    }
    fputs("Timed out waiting for repaint test\n", stderr);
    return 1;
}
