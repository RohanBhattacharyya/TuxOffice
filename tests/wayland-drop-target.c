/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define COBJMACROS
#define CONST_VTABLE
#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>

static const FORMATETC hdrop_format = {.cfFormat = CF_HDROP, .dwAspect = DVASPECT_CONTENT,
                                      .lindex = -1, .tymed = TYMED_HGLOBAL};

static void report_hdrop(const char *target, HDROP drop)
{
    WCHAR path[MAX_PATH];
    POINT point;
    UINT count = DragQueryFileW(drop, 0xffffffff, NULL, 0);
    BOOL in_client = DragQueryPoint(drop, &point);

    DragQueryFileW(drop, 0, path, ARRAYSIZE(path));
    printf("%s count=%u x=%ld y=%ld in_client=%d basename=%ls\n", target, count,
           point.x, point.y, in_client, wcsrchr(path, '\\') ? wcsrchr(path, '\\') + 1 : path);
    fflush(stdout);
}

static LRESULT CALLBACK drop_window(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_DROPFILES)
    {
        report_hdrop(GetParent(window) ? "legacy child" : "legacy parent", (HDROP)wp);
        DragFinish((HDROP)wp);
        return 0;
    }
    if (msg == WM_DESTROY && !GetParent(window)) PostQuitMessage(0);
    return DefWindowProcW(window, msg, wp, lp);
}

static LONG target_refs = 1;

static HRESULT WINAPI drop_query(IDropTarget *target, REFIID iid, void **out)
{
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IDropTarget)) return E_NOINTERFACE;
    *out = target;
    IDropTarget_AddRef(target);
    return S_OK;
}
static ULONG WINAPI drop_addref(IDropTarget *target)
{
    return InterlockedIncrement(&target_refs);
}

static ULONG WINAPI drop_release(IDropTarget *target)
{
    return InterlockedDecrement(&target_refs);
}

static HRESULT WINAPI drop_enter(IDropTarget *target, IDataObject *object, DWORD keys, POINTL point, DWORD *effect)
{
    FORMATETC fmt = hdrop_format;
    *effect = SUCCEEDED(IDataObject_QueryGetData(object, &fmt)) ? *effect & DROPEFFECT_COPY : DROPEFFECT_NONE;
    printf("OLE enter effect=%lu x=%ld y=%ld\n", *effect, point.x, point.y);
    fflush(stdout);
    return S_OK;
}

static HRESULT WINAPI drop_over(IDropTarget *target, DWORD keys, POINTL point, DWORD *effect)
{
    *effect &= DROPEFFECT_COPY;
    printf("OLE over effect=%lu\n", *effect);
    fflush(stdout);
    return S_OK;
}

static HRESULT WINAPI drop_leave(IDropTarget *target)
{
    puts("OLE leave");
    fflush(stdout);
    return S_OK;
}

static HRESULT WINAPI drop_drop(IDropTarget *target, IDataObject *object, DWORD keys, POINTL point, DWORD *effect)
{
    FORMATETC fmt = hdrop_format;
    STGMEDIUM data;
    HRESULT hr = IDataObject_GetData(object, &fmt, &data);
    if (FAILED(hr))
    {
        *effect = DROPEFFECT_NONE;
        return hr;
    }
    report_hdrop("OLE drop", (HDROP)data.hGlobal);
    ReleaseStgMedium(&data);
    *effect &= DROPEFFECT_COPY;
    return S_OK;
}

static const IDropTargetVtbl vtable =
{
    drop_query, drop_addref, drop_release, drop_enter, drop_over, drop_leave, drop_drop,
};

int main(int argc, char **argv)
{
    WNDCLASSW klass = {.lpfnWndProc = drop_window, .lpszClassName = L"TuxOfficeDropWindow",
                       .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1)};
    static IDropTarget target = {&vtable};
    BOOL ole = argc > 1 && !strcmp(argv[1], "ole");
    BOOL above_primary = argc > 2 && !strcmp(argv[2], "above-primary");
    HWND parent, child;
    MSG message;

    if (FAILED(OleInitialize(NULL))) return 1;
    if (!RegisterClassW(&klass)) return 1;
    parent = CreateWindowW(klass.lpszClassName, L"TuxOffice drop target", WS_OVERLAPPEDWINDOW,
                           above_primary ? 2150 : 450, above_primary ? -490 : 270,
                           800, above_primary ? 480 : 580, NULL, NULL, NULL, NULL);
    child = CreateWindowW(klass.lpszClassName, L"child", WS_CHILD | WS_VISIBLE,
                          50, 50, 660, 410, parent, NULL, NULL, NULL);
    if (!parent || !child) return 2;
    if (ole)
    {
        if (FAILED(RegisterDragDrop(child, &target))) return 3;
    }
    else DragAcceptFiles(child, TRUE);
    ShowWindow(parent, SW_SHOW);
    UpdateWindow(parent);
    if (above_primary)
    {
        RECT rect;
        if (!GetWindowRect(parent, &rect) || rect.bottom >= 0)
        {
            fputs("Drop target is outside the area above the primary screen\n", stderr);
            return 4;
        }
    }
    puts("Drop target ready");
    fflush(stdout);
    while (GetMessageW(&message, NULL, 0, 0) > 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (ole) RevokeDragDrop(child);
    OleUninitialize();
    return 0;
}
