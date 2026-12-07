/* OLE DB Data Shaping provider setup for ordinary provider commands.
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
 */

#include <stdarg.h>

#define COBJMACROS

#include "windef.h"
#include "winbase.h"
#include "ole2.h"
#include "oledb.h"
#include "oledberr.h"
#include "msdasc.h"

#include "initguid.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(msadds);

DEFINE_GUID(CLSID_DataShapeProvider, 0x3449a1c8, 0xc56c, 0x11d0, 0xad, 0x72, 0x00, 0xc0, 0x4f, 0xc2, 0x98, 0x63);
DEFINE_GUID(IID_ISetUpDSO, 0xe6b53f52, 0xc260, 0x11d0, 0xad, 0x71, 0x00, 0xc0, 0x4f, 0xc2, 0x98, 0x63);
DEFINE_GUID(IID_IDSOShapeExtensions, 0x04a9201a, 0xa243, 0x11d1, 0xad, 0xb8, 0x00, 0xc0, 0x4f, 0xc2, 0x98, 0x63);

/* The client sets up the source before using its standard OLE DB
 * interfaces. A plain SQL command can run directly on the provider. */
typedef struct ISetUpDSO ISetUpDSO;

struct ISetUpDSOVtbl
{
    HRESULT (WINAPI *QueryInterface)(ISetUpDSO *, REFIID, void **);
    ULONG (WINAPI *AddRef)(ISetUpDSO *);
    ULONG (WINAPI *Release)(ISetUpDSO *);
    HRESULT (WINAPI *AddProvider)(ISetUpDSO *, CLSID, const WCHAR *);
    HRESULT (WINAPI *ActivateDSO)(ISetUpDSO *, int *);
    IUnknown *(WINAPI *GetControllingUnknown)(ISetUpDSO *);
};

struct ISetUpDSO
{
    const struct ISetUpDSOVtbl *lpVtbl;
};

typedef struct IDSOShapeExtensions IDSOShapeExtensions;

struct IDSOShapeExtensionsVtbl
{
    HRESULT (WINAPI *QueryInterface)(IDSOShapeExtensions *, REFIID, void **);
    ULONG (WINAPI *AddRef)(IDSOShapeExtensions *);
    ULONG (WINAPI *Release)(IDSOShapeExtensions *);
    HRESULT (WINAPI *GetDataProviderDSO)(IDSOShapeExtensions *, IUnknown **);
};

struct IDSOShapeExtensions
{
    const struct IDSOShapeExtensionsVtbl *lpVtbl;
};

struct shape_source
{
    ISetUpDSO ISetUpDSO_iface;
    IDSOShapeExtensions IDSOShapeExtensions_iface;
    IDBProperties IDBProperties_iface;
    IDBInitialize IDBInitialize_iface;
    IDBCreateSession IDBCreateSession_iface;
    CRITICAL_SECTION setup_cs;
    CLSID provider;
    IUnknown *backend;
    LONG initialized;
    LONG refcount;
};

static HRESULT shape_query(struct shape_source *source, REFIID iid, void **out)
{
    TRACE("%p, %s, %p\n", source, debugstr_guid(iid), out);
    if (!out) return E_POINTER;

    *out = NULL;
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_ISetUpDSO))
        *out = &source->ISetUpDSO_iface;
    else if (IsEqualIID(iid, &IID_IDSOShapeExtensions))
        *out = &source->IDSOShapeExtensions_iface;
    else if (IsEqualIID(iid, &IID_IDBProperties))
        *out = &source->IDBProperties_iface;
    else if (IsEqualIID(iid, &IID_IDBInitialize))
        *out = &source->IDBInitialize_iface;
    else if (IsEqualIID(iid, &IID_IDBCreateSession) && InterlockedCompareExchange(&source->initialized, 0, 0))
        *out = &source->IDBCreateSession_iface;
    else
        return E_NOINTERFACE;

    InterlockedIncrement(&source->refcount);
    return S_OK;
}

static ULONG shape_release(struct shape_source *source)
{
    ULONG refcount = InterlockedDecrement(&source->refcount);

    if (!refcount)
    {
        if (source->backend) IUnknown_Release(source->backend);
        DeleteCriticalSection(&source->setup_cs);
        free(source);
    }
    return refcount;
}

#define DEFINE_SHAPE_INTERFACE(type)                                                          \
    static struct shape_source *impl_from_##type(type *iface)                                 \
    {                                                                                        \
        return CONTAINING_RECORD(iface, struct shape_source, type##_iface);                    \
    }                                                                                        \
    static HRESULT WINAPI shape_##type##_QueryInterface(type *iface, REFIID iid, void **out)   \
    {                                                                                        \
        return shape_query(impl_from_##type(iface), iid, out);                                  \
    }                                                                                        \
    static ULONG WINAPI shape_##type##_AddRef(type *iface)                                     \
    {                                                                                        \
        return InterlockedIncrement(&impl_from_##type(iface)->refcount);                       \
    }                                                                                        \
    static ULONG WINAPI shape_##type##_Release(type *iface)                                    \
    {                                                                                        \
        return shape_release(impl_from_##type(iface));                                         \
    }

DEFINE_SHAPE_INTERFACE(ISetUpDSO)
DEFINE_SHAPE_INTERFACE(IDSOShapeExtensions)
DEFINE_SHAPE_INTERFACE(IDBProperties)
DEFINE_SHAPE_INTERFACE(IDBInitialize)
DEFINE_SHAPE_INTERFACE(IDBCreateSession)

/* The backend belongs to the source from activation through final release. */
static IUnknown *get_backend(struct shape_source *source)
{
    return InterlockedCompareExchangePointer((void **)&source->backend, NULL, NULL);
}

static HRESULT query_backend(struct shape_source *source, REFIID iid, void **out)
{
    IUnknown *backend = get_backend(source);

    *out = NULL;
    if (!backend) return E_UNEXPECTED;
    return IUnknown_QueryInterface(backend, iid, out);
}

static HRESULT WINAPI shape_setup_AddProvider(ISetUpDSO *iface, CLSID provider, const WCHAR *provider_name)
{
    struct shape_source *source = impl_from_ISetUpDSO(iface);
    HRESULT hr = S_OK;

    TRACE("%p, %s, %s\n", source, debugstr_guid(&provider), debugstr_w(provider_name));
    if (IsEqualCLSID(&provider, &CLSID_NULL))
    {
        if (!provider_name || !*provider_name) return E_INVALIDARG;
        if (FAILED(hr = CLSIDFromProgID(provider_name, &provider))) return hr;
    }
    if (IsEqualCLSID(&provider, &CLSID_DataShapeProvider)) return E_INVALIDARG;

    EnterCriticalSection(&source->setup_cs);
    if (source->backend) hr = DB_E_ALREADYINITIALIZED;
    else source->provider = provider;
    LeaveCriticalSection(&source->setup_cs);
    return hr;
}

static HRESULT WINAPI shape_setup_ActivateDSO(ISetUpDSO *iface, int *status)
{
    struct shape_source *source = impl_from_ISetUpDSO(iface);
    IDataInitialize *initializer;
    IUnknown *backend;
    HRESULT hr;

    TRACE("%p, %p\n", source, status);
    EnterCriticalSection(&source->setup_cs);
    if (source->backend)
    {
        if (status) *status = -6; /* A provider is already active. */
        hr = DB_E_ERRORSOCCURRED;
    }
    else
    {
        hr = CoCreateInstance(&CLSID_MSDAINITIALIZE, NULL, CLSCTX_INPROC_SERVER,
                              &IID_IDataInitialize, (void **)&initializer);
        if (SUCCEEDED(hr))
        {
            hr = IDataInitialize_CreateDBInstance(initializer, &source->provider, NULL, CLSCTX_INPROC_SERVER,
                                                  NULL, &IID_IUnknown, &backend);
            IDataInitialize_Release(initializer);
            if (SUCCEEDED(hr)) InterlockedExchangePointer((void **)&source->backend, backend);
        }
        if (status) *status = SUCCEEDED(hr) ? 0 : -4; /* Provider activation failed. */
    }
    LeaveCriticalSection(&source->setup_cs);
    return hr;
}

static IUnknown *WINAPI shape_setup_GetControllingUnknown(ISetUpDSO *iface)
{
    return (IUnknown *)iface;
}

static HRESULT WINAPI shape_extensions_GetDataProviderDSO(IDSOShapeExtensions *iface, IUnknown **out)
{
    return out ? query_backend(impl_from_IDSOShapeExtensions(iface), &IID_IUnknown, (void **)out) : E_POINTER;
}

static HRESULT WINAPI shape_properties_GetProperties(IDBProperties *iface, ULONG count, const DBPROPIDSET *sets,
                                                     ULONG *result_count, DBPROPSET **results)
{
    IDBProperties *backend;
    HRESULT hr;

    if (FAILED(hr = query_backend(impl_from_IDBProperties(iface), &IID_IDBProperties, (void **)&backend))) return hr;
    hr = IDBProperties_GetProperties(backend, count, sets, result_count, results);
    IDBProperties_Release(backend);
    return hr;
}

static HRESULT WINAPI shape_properties_GetPropertyInfo(IDBProperties *iface, ULONG count, const DBPROPIDSET *sets,
                                                       ULONG *result_count, DBPROPINFOSET **results, WCHAR **description)
{
    IDBProperties *backend;
    HRESULT hr;

    if (FAILED(hr = query_backend(impl_from_IDBProperties(iface), &IID_IDBProperties, (void **)&backend))) return hr;
    hr = IDBProperties_GetPropertyInfo(backend, count, sets, result_count, results, description);
    IDBProperties_Release(backend);
    return hr;
}

static HRESULT WINAPI shape_properties_SetProperties(IDBProperties *iface, ULONG count, DBPROPSET *sets)
{
    IDBProperties *backend;
    HRESULT hr;

    if (FAILED(hr = query_backend(impl_from_IDBProperties(iface), &IID_IDBProperties, (void **)&backend))) return hr;
    hr = IDBProperties_SetProperties(backend, count, sets);
    IDBProperties_Release(backend);
    return hr;
}

static HRESULT WINAPI shape_init_Initialize(IDBInitialize *iface)
{
    struct shape_source *source = impl_from_IDBInitialize(iface);
    IDBInitialize *backend;
    HRESULT hr;

    if (FAILED(hr = query_backend(source, &IID_IDBInitialize, (void **)&backend))) return hr;
    EnterCriticalSection(&source->setup_cs);
    hr = IDBInitialize_Initialize(backend);
    if (SUCCEEDED(hr)) InterlockedExchange(&source->initialized, TRUE);
    LeaveCriticalSection(&source->setup_cs);
    IDBInitialize_Release(backend);
    return hr;
}

static HRESULT WINAPI shape_init_Uninitialize(IDBInitialize *iface)
{
    struct shape_source *source = impl_from_IDBInitialize(iface);
    IDBInitialize *backend;
    HRESULT hr;

    if (FAILED(hr = query_backend(source, &IID_IDBInitialize, (void **)&backend))) return hr;
    EnterCriticalSection(&source->setup_cs);
    hr = IDBInitialize_Uninitialize(backend);
    if (SUCCEEDED(hr)) InterlockedExchange(&source->initialized, FALSE);
    LeaveCriticalSection(&source->setup_cs);
    IDBInitialize_Release(backend);
    return hr;
}

static HRESULT WINAPI shape_session_CreateSession(IDBCreateSession *iface, IUnknown *outer, REFIID iid, IUnknown **session)
{
    struct shape_source *source = impl_from_IDBCreateSession(iface);
    IDBCreateSession *backend;
    HRESULT hr;

    if (!session) return E_INVALIDARG;
    *session = NULL;
    if (FAILED(hr = query_backend(source, &IID_IDBCreateSession, (void **)&backend))) return hr;
    hr = IDBCreateSession_CreateSession(backend, outer, iid, session);
    IDBCreateSession_Release(backend);
    return hr;
}

static const struct ISetUpDSOVtbl shape_setup_vtbl =
{
    shape_ISetUpDSO_QueryInterface,
    shape_ISetUpDSO_AddRef,
    shape_ISetUpDSO_Release,
    shape_setup_AddProvider,
    shape_setup_ActivateDSO,
    shape_setup_GetControllingUnknown,
};

static const struct IDSOShapeExtensionsVtbl shape_extensions_vtbl =
{
    shape_IDSOShapeExtensions_QueryInterface,
    shape_IDSOShapeExtensions_AddRef,
    shape_IDSOShapeExtensions_Release,
    shape_extensions_GetDataProviderDSO,
};

static const IDBPropertiesVtbl shape_properties_vtbl =
{
    shape_IDBProperties_QueryInterface,
    shape_IDBProperties_AddRef,
    shape_IDBProperties_Release,
    shape_properties_GetProperties,
    shape_properties_GetPropertyInfo,
    shape_properties_SetProperties,
};

static const IDBInitializeVtbl shape_init_vtbl =
{
    shape_IDBInitialize_QueryInterface,
    shape_IDBInitialize_AddRef,
    shape_IDBInitialize_Release,
    shape_init_Initialize,
    shape_init_Uninitialize,
};

static const IDBCreateSessionVtbl shape_session_vtbl =
{
    shape_IDBCreateSession_QueryInterface,
    shape_IDBCreateSession_AddRef,
    shape_IDBCreateSession_Release,
    shape_session_CreateSession,
};

static HRESULT WINAPI factory_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID iid, void **out)
{
    struct shape_source *source;
    HRESULT hr;

    TRACE("%p, %s, %p\n", outer, debugstr_guid(iid), out);
    if (!out) return E_POINTER;
    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    if (!(source = calloc(1, sizeof(*source)))) return E_OUTOFMEMORY;
    if (!InitializeCriticalSectionEx(&source->setup_cs, 0, 0))
    {
        free(source);
        return E_OUTOFMEMORY;
    }

    source->ISetUpDSO_iface.lpVtbl = &shape_setup_vtbl;
    source->IDSOShapeExtensions_iface.lpVtbl = &shape_extensions_vtbl;
    source->IDBProperties_iface.lpVtbl = &shape_properties_vtbl;
    source->IDBInitialize_iface.lpVtbl = &shape_init_vtbl;
    source->IDBCreateSession_iface.lpVtbl = &shape_session_vtbl;
    source->refcount = 1;
    hr = shape_query(source, iid, out);
    shape_release(source);
    return hr;
}

static HRESULT WINAPI factory_QueryInterface(IClassFactory *iface, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IClassFactory)) return E_NOINTERFACE;
    *out = iface;
    IClassFactory_AddRef(iface);
    return S_OK;
}

static ULONG WINAPI factory_AddRef(IClassFactory *iface)
{
    return 2;
}

static ULONG WINAPI factory_Release(IClassFactory *iface)
{
    return 1;
}

static HRESULT WINAPI factory_LockServer(IClassFactory *iface, BOOL lock)
{
    return S_OK;
}

static const IClassFactoryVtbl factory_vtbl =
{
    factory_QueryInterface,
    factory_AddRef,
    factory_Release,
    factory_CreateInstance,
    factory_LockServer,
};

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    static IClassFactory factory = {&factory_vtbl};

    TRACE("%s, %s, %p\n", debugstr_guid(clsid), debugstr_guid(iid), out);
    if (!out) return E_POINTER;
    *out = NULL;
    if (!IsEqualCLSID(clsid, &CLSID_DataShapeProvider)) return CLASS_E_CLASSNOTAVAILABLE;
    return IClassFactory_QueryInterface(&factory, iid, out);
}
