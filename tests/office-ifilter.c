/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define COBJMACROS

#include <windows.h>
#include <ole2.h>
#include <filter.h>
#include <stdio.h>

typedef HRESULT (WINAPI *load_filter_fn)(const WCHAR *, IUnknown *, void **);

int wmain(int argc, WCHAR **argv)
{
    const HRESULT end_of_chunks = 0x80041700;
    BOOL found_first = FALSE, found_second = FALSE;
    WCHAR text[1024];
    STAT_CHUNK chunk;
    load_filter_fn load_filter;
    IFilter *filter;
    HMODULE module;
    ULONG flags;
    HRESULT hr;

    if (argc != 4)
    {
        fputs("Usage: office-ifilter.exe FILE.vsdx FIRST_LABEL SECOND_LABEL\n", stderr);
        return 2;
    }
    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return 1;

    module = LoadLibraryW(L"query.dll");
    load_filter = module ? (load_filter_fn)GetProcAddress(module, "LoadIFilter") : NULL;
    if (!load_filter)
    {
        puts("FAIL loading query.dll!LoadIFilter");
        goto done;
    }

    hr = load_filter(L".vsdx", NULL, (void **)&filter);
    if (FAILED(hr))
    {
        printf("FAIL extension load returned %#lx\n", hr);
        goto done;
    }
    IFilter_Release(filter);

    hr = load_filter(argv[1], NULL, (void **)&filter);
    if (FAILED(hr))
    {
        printf("FAIL file load returned %#lx\n", hr);
        goto done;
    }
    hr = IFilter_Init(filter, IFILTER_INIT_CANON_SPACES, 0, NULL, &flags);
    if (SUCCEEDED(hr))
    {
        while (SUCCEEDED(hr = IFilter_GetChunk(filter, &chunk)))
        {
            HRESULT text_hr;
            ULONG length;

            if (!(chunk.flags & CHUNK_TEXT)) continue;
            do
            {
                length = ARRAYSIZE(text) - 1;
                text_hr = IFilter_GetText(filter, &length, text);
                if (FAILED(text_hr)) break;
                text[length] = 0;
                if (wcsstr(text, argv[2])) found_first = TRUE;
                if (wcsstr(text, argv[3])) found_second = TRUE;
            } while (text_hr == S_OK);
        }
    }
    IFilter_Release(filter);
    if (hr == end_of_chunks && found_first && found_second)
        puts("PASS Visio filter loads by extension and reads both saved shape labels");
    else
        printf("FAIL Visio filter ended with %#lx and found labels %d, %d\n", hr, found_first, found_second);

done:
    if (module) FreeLibrary(module);
    CoUninitialize();
    return hr != end_of_chunks || !found_first || !found_second;
}
