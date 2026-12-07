/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Win32 side of tests/wayland-stacking.py.
 *
 * "window TITLE": show a top-level window at a fixed Win32 position and run
 * its message loop. Wayland toplevels do not learn where the compositor put
 * them, so two of these overlap completely in Win32 coordinates, as Word and
 * Excel side by side do.
 * "query TITLE": print which top-level window WindowFromPoint finds at the
 * centre of TITLE's window, as OLE drag and drop does to pick its target. */
#include <windows.h>
#include <stdio.h>

static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

static int show_window(const char *title)
{
    WNDCLASSA cls = {0};
    HWND hwnd;
    MSG msg;

    cls.lpfnWndProc = proc;
    cls.hInstance = GetModuleHandleA(NULL);
    cls.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    cls.hbrBackground = GetStockObject(WHITE_BRUSH);
    cls.lpszClassName = "TuxOfficeStacking";
    RegisterClassA(&cls);
    hwnd = CreateWindowA(cls.lpszClassName, title, WS_OVERLAPPEDWINDOW, 100, 100, 640, 420,
                         NULL, NULL, cls.hInstance, NULL);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    printf("ready %s\n", title);
    fflush(stdout);
    while (GetMessageA(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return 0;
}

static int query(const char *title)
{
    char hit[256] = "", foreground[256] = "";
    HWND hwnd = FindWindowA("TuxOfficeStacking", title), found;
    RECT rect;
    POINT pt;

    if (!hwnd)
    {
        printf("missing %s\n", title);
        return 1;
    }
    GetWindowRect(hwnd, &rect);
    pt.x = (rect.left + rect.right) / 2;
    pt.y = (rect.top + rect.bottom) / 2;
    found = GetAncestor(WindowFromPoint(pt), GA_ROOT);
    GetWindowTextA(found, hit, sizeof(hit));
    GetWindowTextA(GetForegroundWindow(), foreground, sizeof(foreground));
    printf("rect %ld,%ld-%ld,%ld hit '%s' foreground '%s'\n", rect.left, rect.top,
           rect.right, rect.bottom, hit, foreground);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "window")) return show_window(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "query")) return query(argv[2]);
    fprintf(stderr, "usage: wayland-stacking.exe window|query TITLE\n");
    return 2;
}
