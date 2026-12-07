/*
 *    Query Implementation
 *
 * Copyright 2006 Mike McCormack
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

#define COBJMACROS


#include <stdarg.h>
#include <stdio.h>

#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "winreg.h"
#include "ole2.h"
#include "ntquery.h"
#include "cierror.h"
#include "shlwapi.h"
#include "propsys.h"
#include "initguid.h"
#include "filter.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(query);

#define FILTER_E_ACCESS ((HRESULT)0x80041703)

/***********************************************************************
 *             DllGetClassObject (QUERY.@)
 */
HRESULT WINAPI DllGetClassObject(REFCLSID rclsid, REFIID iid, LPVOID *ppv)
{
    FIXME("%s %s %p\n", debugstr_guid(rclsid), debugstr_guid(iid), ppv);

    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI CIState( WCHAR const *pwcsCat, WCHAR const *pwcsMachine, CI_STATE *pCiState)
{
    FIXME("%s %s %p\n", debugstr_w(pwcsCat), debugstr_w(pwcsMachine), pCiState);
    return CI_E_NOT_RUNNING;
}

HRESULT WINAPI LocateCatalogsA(CHAR const *pwszScope, ULONG iBm,
                               CHAR *pwszMachine, ULONG *pcMachine,
                               CHAR *pwszCat, ULONG *pcCat)
{

    FIXME("%s %lu %p %p %p %p\n", debugstr_a(pwszScope),
          iBm, pwszMachine, pcMachine, pwszCat, pcCat);
    return CI_E_NOT_RUNNING;
}

HRESULT WINAPI LocateCatalogsW(WCHAR const *pwszScope, ULONG iBm,
                               WCHAR *pwszMachine, ULONG *pcMachine,
                               WCHAR *pwszCat, ULONG *pcCat)
{

    FIXME("%s %lu %p %p %p %p\n", debugstr_w(pwszScope),
          iBm, pwszMachine, pcMachine, pwszCat, pcCat);
    return CI_E_NOT_RUNNING;
}

static HRESULT find_filter_class(HKEY classes, const WCHAR *extension, CLSID *clsid)
{
    static const WCHAR handler_suffix[] = L"\\PersistentHandler";
    WCHAR key[MAX_PATH], progid[MAX_PATH], guid[39];
    DWORD size = sizeof(guid);
    LSTATUS status;

    if (swprintf(key, ARRAY_SIZE(key), L"%s%s", extension, handler_suffix) < 0) return E_FAIL;
    status = RegGetValueW(classes, key, NULL, RRF_RT_REG_SZ, NULL, guid, &size);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND)
    {
        size = sizeof(progid);
        if (RegGetValueW(classes, extension, NULL, RRF_RT_REG_SZ, NULL, progid, &size)) return E_FAIL;
        if (swprintf(key, ARRAY_SIZE(key), L"%s\\CLSID", progid) < 0) return E_FAIL;
        size = sizeof(guid);
        if (RegGetValueW(classes, key, NULL, RRF_RT_REG_SZ, NULL, guid, &size)) return E_FAIL;
        swprintf(key, ARRAY_SIZE(key), L"CLSID\\%s%s", guid, handler_suffix);
        size = sizeof(guid);
        status = RegGetValueW(classes, key, NULL, RRF_RT_REG_SZ, NULL, guid, &size);
    }
    if (status) return E_FAIL;

    swprintf(key, ARRAY_SIZE(key), L"CLSID\\%s\\PersistentAddinsRegistered\\{89BCB740-6119-101A-BCB7-00DD010655AF}", guid);
    size = sizeof(guid);
    if (RegGetValueW(classes, key, NULL, RRF_RT_REG_SZ, NULL, guid, &size)) return E_FAIL;
    return SUCCEEDED(CLSIDFromString(guid, clsid)) ? S_OK : E_FAIL;
}

static HRESULT load_filter_file(IFilter *filter, const WCHAR *path)
{
    const DWORD mode = STGM_READ | STGM_SHARE_DENY_NONE;
    IInitializeWithStream *initializer;
    IPersistStream *persist_stream;
    IPersistFile *persist_file;
    IStream *stream;
    HRESULT hr;

    if (SUCCEEDED(IFilter_QueryInterface(filter, &IID_IPersistFile, (void **)&persist_file)))
    {
        hr = IPersistFile_Load(persist_file, path, mode);
        IPersistFile_Release(persist_file);
        return hr;
    }

    if (FAILED(hr = SHCreateStreamOnFileEx(path, mode, 0, FALSE, NULL, &stream))) return hr;

    if (SUCCEEDED(IFilter_QueryInterface(filter, &IID_IInitializeWithStream, (void **)&initializer)))
    {
        hr = IInitializeWithStream_Initialize(initializer, stream, mode);
        IInitializeWithStream_Release(initializer);
    }
    else if (SUCCEEDED(hr = IFilter_QueryInterface(filter, &IID_IPersistStream, (void **)&persist_stream)))
    {
        hr = IPersistStream_Load(persist_stream, stream);
        IPersistStream_Release(persist_stream);
    }
    IStream_Release(stream);
    return hr;
}

HRESULT WINAPI LoadIFilter(const WCHAR *path, IUnknown *outer, void **out)
{
    const WCHAR *extension;
    IFilter *filter;
    HRESULT hr;
    HKEY classes;
    CLSID clsid;

    TRACE("%s %p %p\n", debugstr_w(path), outer, out);

    if (!path || !out) return E_INVALIDARG;
    extension = PathFindExtensionW(path);
    if (!*extension) return E_FAIL;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Classes", 0, KEY_READ, &classes)) return E_FAIL;
    hr = find_filter_class(classes, extension, &clsid);
    RegCloseKey(classes);
    if (FAILED(hr)) return hr;

    /* Windows activates the registered filter independently of the caller's outer object. */
    hr = CoCreateInstance(&clsid, NULL, CLSCTX_INPROC_SERVER, &IID_IFilter, (void **)&filter);
    if (FAILED(hr)) return hr;

    if (extension != path && FAILED(hr = load_filter_file(filter, path)))
    {
        IFilter_Release(filter);
        if (hr == STG_E_FILENOTFOUND || hr == STG_E_PATHNOTFOUND
            || hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND))
            return FILTER_E_ACCESS;
        return hr;
    }
    *out = filter;
    return S_OK;
}
