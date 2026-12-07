/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s: %lu\n", #x, GetLastError()); return 1; } } while (0)
static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}
int wmain(int argc, wchar_t **argv)
{
    WNDCLASSW cls = {.lpfnWndProc = proc, .lpszClassName = L"TuxTestBackgroundClipboard"};
    HWND window;
    HANDLE memory;
    WCHAR *string;
    SIZE_T bytes;
    CHECK(RegisterClassW(&cls));
    CHECK(window = CreateWindowW(cls.lpszClassName, L"Clipboard", WS_OVERLAPPEDWINDOW, 0, 0, 320, 240,
                                 NULL, NULL, NULL, NULL));
    CHECK(OpenClipboard(window));
    if (argc > 1)
    {
        CHECK(EmptyClipboard());
        bytes = (wcslen(argv[1]) + 1) * sizeof(WCHAR);
        CHECK(memory = GlobalAlloc(GMEM_MOVEABLE, bytes));
        CHECK(string = GlobalLock(memory));
        memcpy(string, argv[1], bytes);
        GlobalUnlock(memory);
        CHECK(SetClipboardData(CF_UNICODETEXT, memory));
    }
    else
    {
        CHECK(memory = GetClipboardData(CF_UNICODETEXT));
        CHECK(string = GlobalLock(memory));
        printf("%ls\n", string);
        GlobalUnlock(memory);
    }
    CloseClipboard();
    puts("Windows clipboard ready");
    fflush(stdout);
    if (argc > 1)
    {
        ULONGLONG until = GetTickCount64() + 15000;
        while (GetTickCount64() < until)
        {
            MSG msg;
            MsgWaitForMultipleObjects(0, NULL, FALSE, 100, QS_ALLINPUT);
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        }
    }
    return 0;
}
