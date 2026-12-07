/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <windows.h>
#include <stdio.h>

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_GETDPISCALEDSIZE:
    {
        SIZE *size = (SIZE *)lp;

        size->cx += 12;
        printf("custom size %u %ld\n", (UINT)wp, size->cx);
        fflush(stdout);
        return TRUE;
    }
    case WM_DPICHANGED_BEFOREPARENT:
        printf("child before %u\n", GetDpiForWindow(hwnd));
        break;
    case WM_DPICHANGED:
    {
        const RECT *rect = (const RECT *)lp;

        printf("parent %u %u\n", LOWORD(wp), GetDpiForWindow(hwnd));
        SetWindowPos(hwnd, NULL, rect->left, rect->top, rect->right - rect->left,
                     rect->bottom - rect->top, SWP_NOACTIVATE | SWP_NOZORDER);
        break;
    }
    case WM_DPICHANGED_AFTERPARENT:
        printf("child after %u\n", GetDpiForWindow(hwnd));
        break;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv)
{
    WNDCLASSW cls = {.lpfnWndProc = window_proc, .lpszClassName = L"WaylandDpiProbe",
                     .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1)};
    HWND hwnd;
    DWORD start;
    MSG msg;

    if (argc != 2) return 2;
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) || !RegisterClassW(&cls)) return 1;

    hwnd = CreateWindowW(cls.lpszClassName, L"Wayland DPI regression", WS_OVERLAPPEDWINDOW,
                         120, 120, 600, 400, NULL, NULL, NULL, NULL);
    if (!hwnd || !CreateWindowW(cls.lpszClassName, L"", WS_CHILD | WS_VISIBLE, 0, 0, 100, 100,
                                hwnd, NULL, NULL, NULL)) return 1;
    ShowWindow(hwnd, SW_SHOW);

    for (start = GetTickCount(); GetTickCount() - start < 30000; )
    {
        if (GetFileAttributesA(argv[1]) != INVALID_FILE_ATTRIBUTES)
        {
            DestroyWindow(hwnd);
            return 0;
        }
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(20);
    }
    fputs("Timed out waiting for the monitor test\n", stderr);
    return 1;
}
