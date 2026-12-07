/*
 * OLE DB service properties
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * Lesser General Public License for more details.
 */

#include <stdarg.h>

#define COBJMACROS

#include "windef.h"
#include "winbase.h"
#include "winreg.h"
#include "ole2.h"
#include "oledb.h"
#include "oledberr.h"
#include "oledb_private.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(oledb);

struct service_source
{
    IUnknown IUnknown_iface;
    IDBProperties IDBProperties_iface;
    IDBInitialize IDBInitialize_iface;
    LONG refcount;
    IUnknown *provider;
    LONG default_services;
    LONG services;
    VARIANT_BOOL persist_security_info;
    BOOL initialized;
};

static HRESULT WINAPI source_QueryInterface(IUnknown *iface, REFIID iid, void **out)
{
    struct service_source *source = CONTAINING_RECORD(iface, struct service_source, IUnknown_iface);
    IUnknown *provider_iface;
    HRESULT hr;

    TRACE("%p, %s, %p\n", source, debugstr_guid(iid), out);
    if (!out) return E_POINTER;
    *out = NULL;
    if (IsEqualIID(iid, &IID_IUnknown))
        *out = iface;
    else if (!source->provider)
        return E_NOINTERFACE;
    else if (IsEqualIID(iid, &IID_IDBProperties) || IsEqualIID(iid, &IID_IDBInitialize))
    {
        if (FAILED(hr = IUnknown_QueryInterface(source->provider, iid, (void **)&provider_iface)))
            return hr;
        IUnknown_Release(provider_iface);
        *out = IsEqualIID(iid, &IID_IDBProperties) ? (void *)&source->IDBProperties_iface
                                                  : &source->IDBInitialize_iface;
    }
    else return IUnknown_QueryInterface(source->provider, iid, out);

    IUnknown_AddRef(iface);
    return S_OK;
}

static ULONG WINAPI source_AddRef(IUnknown *iface)
{
    struct service_source *source = CONTAINING_RECORD(iface, struct service_source, IUnknown_iface);
    return InterlockedIncrement(&source->refcount);
}

static ULONG WINAPI source_Release(IUnknown *iface)
{
    struct service_source *source = CONTAINING_RECORD(iface, struct service_source, IUnknown_iface);
    ULONG refcount = InterlockedDecrement(&source->refcount);

    if (!refcount)
    {
        if (source->provider) IUnknown_Release(source->provider);
        free(source);
    }
    return refcount;
}

static const IUnknownVtbl source_vtbl =
{
    source_QueryInterface,
    source_AddRef,
    source_Release,
};

static struct service_source *impl_from_IDBProperties(IDBProperties *iface)
{
    return CONTAINING_RECORD(iface, struct service_source, IDBProperties_iface);
}

static HRESULT WINAPI service_properties_QueryInterface(IDBProperties *iface, REFIID iid, void **out)
{
    return IUnknown_QueryInterface(&impl_from_IDBProperties(iface)->IUnknown_iface, iid, out);
}

static ULONG WINAPI service_properties_AddRef(IDBProperties *iface)
{
    return IUnknown_AddRef(&impl_from_IDBProperties(iface)->IUnknown_iface);
}

static ULONG WINAPI service_properties_Release(IDBProperties *iface)
{
    return IUnknown_Release(&impl_from_IDBProperties(iface)->IUnknown_iface);
}

static BOOL requests_property(ULONG count, const DBPROPIDSET *sets, DBPROPID id)
{
    ULONG i, j;

    if (!count) return TRUE;
    for (i = 0; i < count; ++i)
    {
        if (!IsEqualGUID(&sets[i].guidPropertySet, &DBPROPSET_DBINIT)) continue;
        if (!sets[i].cPropertyIDs) return TRUE;
        for (j = 0; j < sets[i].cPropertyIDs; ++j)
            if (sets[i].rgPropertyIDs[j] == id) return TRUE;
    }
    return FALSE;
}

static DBPROP *find_property(ULONG *count, DBPROPSET **sets, DBPROPID id)
{
    DBPROPSET *set;
    DBPROP *properties;
    ULONG i, j;

    for (i = 0; i < *count; ++i)
        if (IsEqualGUID(&(*sets)[i].guidPropertySet, &DBPROPSET_DBINIT)) break;
    if (i == *count)
    {
        if (!(set = CoTaskMemRealloc(*sets, (i + 1) * sizeof(*set)))) return NULL;
        *sets = set;
        set[i] = (DBPROPSET){.guidPropertySet = DBPROPSET_DBINIT};
        ++*count;
    }
    set = *sets + i;
    for (j = 0; j < set->cProperties; ++j)
        if (set->rgProperties[j].dwPropertyID == id) return &set->rgProperties[j];

    if (!(properties = CoTaskMemRealloc(set->rgProperties, (j + 1) * sizeof(*properties)))) return NULL;
    set->rgProperties = properties;
    properties[j] = (DBPROP){.dwPropertyID = id};
    ++set->cProperties;
    return &properties[j];
}

static const struct service_property
{
    DBPROPID id;
    VARTYPE type;
    const WCHAR *description;
} service_properties[] =
{
    {DBPROP_INIT_OLEDBSERVICES, VT_I4, L"OLE DB Services"},
    {DBPROP_AUTH_PERSIST_SENSITIVE_AUTHINFO, VT_BOOL, L"Persist Security Info"},
};

static HRESULT WINAPI service_properties_GetProperties(IDBProperties *iface, ULONG count,
        const DBPROPIDSET *sets, ULONG *result_count, DBPROPSET **results)
{
    struct service_source *source = impl_from_IDBProperties(iface);
    IDBProperties *provider;
    DBPROP *property;
    BOOL merged = FALSE;
    ULONG i, j;
    HRESULT hr;

    if (!result_count || !results || (count && !sets)) return E_INVALIDARG;
    *result_count = 0;
    *results = NULL;
    for (i = 0; i < count; ++i)
        if (sets[i].cPropertyIDs && !sets[i].rgPropertyIDs) return E_INVALIDARG;
    if (FAILED(hr = IUnknown_QueryInterface(source->provider, &IID_IDBProperties, (void **)&provider)))
        return hr;
    hr = IDBProperties_GetProperties(provider, count, sets, result_count, results);
    IDBProperties_Release(provider);
    TRACE("%p provider returned %#lx for %lu property sets.\n", source, hr, count);
    if (FAILED(hr) && hr != DB_E_ERRORSOCCURRED) return hr;

    for (i = 0; i < ARRAY_SIZE(service_properties); ++i)
    {
        DBPROPID id = service_properties[i].id;

        if (!requests_property(count, sets, id)) continue;
        if (!(property = find_property(result_count, results, id)))
        {
            free_dbpropset(*result_count, *results);
            *result_count = 0;
            *results = NULL;
            return E_OUTOFMEMORY;
        }
        merged = TRUE;
        property->dwStatus = DBPROPSTATUS_OK;
        VariantClear(&property->vValue);
        V_VT(&property->vValue) = service_properties[i].type;
        if (id == DBPROP_INIT_OLEDBSERVICES)
            V_I4(&property->vValue) = source->services;
        else
            V_BOOL(&property->vValue) = source->persist_security_info;
    }

    if (merged) hr = S_OK;
    for (i = 0; i < *result_count; ++i)
        for (j = 0; j < (*results)[i].cProperties; ++j)
        {
            property = &(*results)[i].rgProperties[j];
            if (source->initialized && !source->persist_security_info &&
                IsEqualGUID(&(*results)[i].guidPropertySet, &DBPROPSET_DBINIT) &&
                property->dwPropertyID == DBPROP_AUTH_PASSWORD)
                VariantClear(&property->vValue);
            if (merged && property->dwStatus != DBPROPSTATUS_OK) hr = DB_S_ERRORSOCCURRED;
        }
    return hr;
}

static DBPROPINFO *find_property_info(ULONG *count, DBPROPINFOSET **sets, DBPROPID id)
{
    DBPROPINFOSET *set;
    DBPROPINFO *properties;
    ULONG i, j;

    for (i = 0; i < *count; ++i)
        if (IsEqualGUID(&(*sets)[i].guidPropertySet, &DBPROPSET_DBINIT)) break;
    if (i == *count)
    {
        if (!(set = CoTaskMemRealloc(*sets, (i + 1) * sizeof(*set)))) return NULL;
        *sets = set;
        set[i] = (DBPROPINFOSET){.guidPropertySet = DBPROPSET_DBINIT};
        ++*count;
    }
    set = *sets + i;
    for (j = 0; j < set->cPropertyInfos; ++j)
        if (set->rgPropertyInfos[j].dwPropertyID == id) return &set->rgPropertyInfos[j];

    if (!(properties = CoTaskMemRealloc(set->rgPropertyInfos, (j + 1) * sizeof(*properties)))) return NULL;
    set->rgPropertyInfos = properties;
    properties[j] = (DBPROPINFO){.dwPropertyID = id};
    ++set->cPropertyInfos;
    return &properties[j];
}

static WCHAR *append_description(ULONG count, DBPROPINFOSET *sets, WCHAR **descriptions, const WCHAR *description)
{
    WCHAR *old = *descriptions, *buffer;
    SIZE_T length = 0, added = lstrlenW(description) + 1;
    ULONG i, j;

    /* Descriptions share the buffer returned by GetPropertyInfo. Moving it
     * requires adjusting every pointer the provider put into the sets. */
    if (old)
    {
        for (i = 0; i < count; ++i)
            for (j = 0; j < sets[i].cPropertyInfos; ++j)
            {
                const WCHAR *text = sets[i].rgPropertyInfos[j].pwszDescription;
                if (text) length = max(length, text - old + lstrlenW(text) + 1);
            }
    }
    if (!(buffer = CoTaskMemAlloc((length + added) * sizeof(WCHAR)))) return NULL;
    if (old)
    {
        memcpy(buffer, old, length * sizeof(WCHAR));
        for (i = 0; i < count; ++i)
            for (j = 0; j < sets[i].cPropertyInfos; ++j)
            {
                WCHAR **text = &sets[i].rgPropertyInfos[j].pwszDescription;
                if (*text) *text = buffer + (*text - old);
            }
        CoTaskMemFree(old);
    }
    memcpy(buffer + length, description, added * sizeof(WCHAR));
    *descriptions = buffer;
    return buffer + length;
}

static HRESULT WINAPI service_properties_GetPropertyInfo(IDBProperties *iface, ULONG count,
        const DBPROPIDSET *sets, ULONG *result_count, DBPROPINFOSET **results, OLECHAR **descriptions)
{
    struct service_source *source = impl_from_IDBProperties(iface);
    IDBProperties *provider;
    DBPROPINFO *property;
    BOOL merged = FALSE;
    ULONG i, j;
    HRESULT hr;

    if (!result_count || !results || (count && !sets)) return E_INVALIDARG;
    *result_count = 0;
    *results = NULL;
    if (descriptions) *descriptions = NULL;
    for (i = 0; i < count; ++i)
        if (sets[i].cPropertyIDs && !sets[i].rgPropertyIDs) return E_INVALIDARG;
    if (FAILED(hr = IUnknown_QueryInterface(source->provider, &IID_IDBProperties, (void **)&provider)))
        return hr;
    hr = IDBProperties_GetPropertyInfo(provider, count, sets, result_count, results, descriptions);
    IDBProperties_Release(provider);
    if (FAILED(hr) && hr != DB_E_ERRORSOCCURRED) return hr;

    for (i = 0; i < ARRAY_SIZE(service_properties); ++i)
    {
        const struct service_property *entry = &service_properties[i];

        if (!requests_property(count, sets, entry->id)) continue;
        if (!(property = find_property_info(result_count, results, entry->id)))
            goto failed;
        if (descriptions && !(property->pwszDescription = append_description(*result_count, *results,
                descriptions, entry->description)))
            goto failed;
        VariantClear(&property->vValues);
        property->vtType = entry->type;
        property->dwFlags = DBPROPFLAGS_DBINIT | DBPROPFLAGS_READ | DBPROPFLAGS_WRITE;
        merged = TRUE;
    }
    if (!merged) return hr;
    for (i = 0; i < *result_count; ++i)
        for (j = 0; j < (*results)[i].cPropertyInfos; ++j)
            if ((*results)[i].rgPropertyInfos[j].dwFlags == DBPROPFLAGS_NOTSUPPORTED) return DB_S_ERRORSOCCURRED;
    return S_OK;

failed:
    free_dbpropinfoset(*result_count, *results);
    *result_count = 0;
    *results = NULL;
    if (descriptions)
    {
        CoTaskMemFree(*descriptions);
        *descriptions = NULL;
    }
    return E_OUTOFMEMORY;
}

static BOOL is_service_property(const DBPROPSET *set, const DBPROP *prop)
{
    return (prop->dwPropertyID == DBPROP_INIT_OLEDBSERVICES ||
            prop->dwPropertyID == DBPROP_AUTH_PERSIST_SENSITIVE_AUTHINFO) &&
           IsEqualGUID(&set->guidPropertySet, &DBPROPSET_DBINIT);
}

static void set_service_property(struct service_source *source, DBPROP *prop)
{
    VARTYPE type = V_VT(&prop->vValue);

    if (prop->dwOptions != DBPROPOPTIONS_REQUIRED && prop->dwOptions != DBPROPOPTIONS_OPTIONAL)
        prop->dwStatus = DBPROPSTATUS_BADOPTION;
    else if (source->initialized)
        prop->dwStatus = DBPROPSTATUS_NOTSETTABLE;
    else if (prop->dwPropertyID == DBPROP_INIT_OLEDBSERVICES)
    {
        if (type == VT_I4 || type == VT_EMPTY)
        {
            source->services = type == VT_EMPTY ? source->default_services : V_I4(&prop->vValue);
            prop->dwStatus = DBPROPSTATUS_OK;
        }
        else prop->dwStatus = DBPROPSTATUS_BADVALUE;
    }
    else if (type == VT_EMPTY || (type == VT_BOOL &&
             (V_BOOL(&prop->vValue) == VARIANT_TRUE || V_BOOL(&prop->vValue) == VARIANT_FALSE)))
    {
        source->persist_security_info = type == VT_EMPTY ? VARIANT_FALSE : V_BOOL(&prop->vValue);
        prop->dwStatus = DBPROPSTATUS_OK;
    }
    else
        prop->dwStatus = DBPROPSTATUS_BADVALUE;
}

static HRESULT set_filtered_properties(struct service_source *source, IDBProperties *provider,
        ULONG count, DBPROPSET *sets)
{
    DBPROPSET *filtered, *forward;
    ULONG i, j, k, n = 0;
    HRESULT hr = S_OK;

    if (!(filtered = calloc(count, 2 * sizeof(*filtered)))) return E_OUTOFMEMORY;
    forward = filtered + count;
    for (i = 0; i < count; ++i)
    {
        for (j = 0; j < sets[i].cProperties; ++j)
            if (is_service_property(&sets[i], &sets[i].rgProperties[j])) break;
        if (j == sets[i].cProperties)
        {
            filtered[i] = sets[i];
        }
        else
        {
            filtered[i].guidPropertySet = sets[i].guidPropertySet;
            if (!(filtered[i].rgProperties = calloc(sets[i].cProperties, sizeof(DBPROP))))
            {
                hr = E_OUTOFMEMORY;
                goto done;
            }
            for (j = 0; j < sets[i].cProperties; ++j)
                if (!is_service_property(&sets[i], &sets[i].rgProperties[j]))
                    filtered[i].rgProperties[filtered[i].cProperties++] = sets[i].rgProperties[j];
        }
        if (filtered[i].cProperties) forward[n++] = filtered[i];
    }
    if (n) hr = IDBProperties_SetProperties(provider, n, forward);
    if (FAILED(hr) && hr != DB_E_ERRORSOCCURRED) goto done;

    for (i = 0; i < count; ++i)
    {
        for (j = 0, k = 0; j < sets[i].cProperties; ++j)
        {
            DBPROP *prop = &sets[i].rgProperties[j];
            if (is_service_property(&sets[i], prop)) set_service_property(source, prop);
            else prop->dwStatus = filtered[i].rgProperties[k++].dwStatus;
            if (prop->dwStatus != DBPROPSTATUS_OK)
            {
                TRACE("property set %s, id %lu, type %u, options %lu, status %lu.\n",
                      debugstr_guid(&sets[i].guidPropertySet), prop->dwPropertyID,
                      V_VT(&prop->vValue), prop->dwOptions, prop->dwStatus);
                if (prop->dwOptions == DBPROPOPTIONS_REQUIRED) hr = DB_E_ERRORSOCCURRED;
                else if (hr == S_OK) hr = DB_S_ERRORSOCCURRED;
            }
        }
    }

done:
    for (i = 0; i < count; ++i)
        if (filtered[i].rgProperties != sets[i].rgProperties) free(filtered[i].rgProperties);
    free(filtered);
    return hr;
}

static HRESULT WINAPI service_properties_SetProperties(IDBProperties *iface, ULONG count, DBPROPSET *sets)
{
    struct service_source *source = impl_from_IDBProperties(iface);
    IDBProperties *provider;
    ULONG i, j;
    HRESULT hr;
    BOOL has_services = FALSE;

    if (count && !sets) return E_INVALIDARG;
    for (i = 0; i < count; ++i)
        if (sets[i].cProperties && !sets[i].rgProperties) return E_INVALIDARG;
    if (FAILED(hr = IUnknown_QueryInterface(source->provider, &IID_IDBProperties, (void **)&provider)))
        return hr;
    for (i = 0; i < count && !has_services; ++i)
        for (j = 0; j < sets[i].cProperties && !has_services; ++j)
            has_services = is_service_property(&sets[i], &sets[i].rgProperties[j]);
    if (has_services) hr = set_filtered_properties(source, provider, count, sets);
    else hr = IDBProperties_SetProperties(provider, count, sets);
    IDBProperties_Release(provider);
    TRACE("%p, %lu property sets, services property %d, result %#lx\n", source, count, has_services, hr);
    return hr;
}

static const IDBPropertiesVtbl service_properties_vtbl =
{
    service_properties_QueryInterface,
    service_properties_AddRef,
    service_properties_Release,
    service_properties_GetProperties,
    service_properties_GetPropertyInfo,
    service_properties_SetProperties,
};

static struct service_source *impl_from_IDBInitialize(IDBInitialize *iface)
{
    return CONTAINING_RECORD(iface, struct service_source, IDBInitialize_iface);
}

static HRESULT WINAPI service_init_QueryInterface(IDBInitialize *iface, REFIID iid, void **out)
{
    return IUnknown_QueryInterface(&impl_from_IDBInitialize(iface)->IUnknown_iface, iid, out);
}

static ULONG WINAPI service_init_AddRef(IDBInitialize *iface)
{
    return IUnknown_AddRef(&impl_from_IDBInitialize(iface)->IUnknown_iface);
}

static ULONG WINAPI service_init_Release(IDBInitialize *iface)
{
    return IUnknown_Release(&impl_from_IDBInitialize(iface)->IUnknown_iface);
}

static HRESULT WINAPI service_init_Initialize(IDBInitialize *iface)
{
    struct service_source *source = impl_from_IDBInitialize(iface);
    IDBInitialize *provider;
    HRESULT hr;

    if (FAILED(hr = IUnknown_QueryInterface(source->provider, &IID_IDBInitialize, (void **)&provider)))
        return hr;
    hr = IDBInitialize_Initialize(provider);
    IDBInitialize_Release(provider);
    TRACE("%p provider initialization returned %#lx.\n", source, hr);
    if (SUCCEEDED(hr)) source->initialized = TRUE;
    return hr;
}

static HRESULT WINAPI service_init_Uninitialize(IDBInitialize *iface)
{
    struct service_source *source = impl_from_IDBInitialize(iface);
    IDBInitialize *provider;
    HRESULT hr;

    if (FAILED(hr = IUnknown_QueryInterface(source->provider, &IID_IDBInitialize, (void **)&provider)))
        return hr;
    hr = IDBInitialize_Uninitialize(provider);
    IDBInitialize_Release(provider);
    if (SUCCEEDED(hr)) source->initialized = FALSE;
    return hr;
}

static const IDBInitializeVtbl service_init_vtbl =
{
    service_init_QueryInterface,
    service_init_AddRef,
    service_init_Release,
    service_init_Initialize,
    service_init_Uninitialize,
};

HRESULT create_service_data_source(REFCLSID provider, IUnknown *outer, DWORD context, REFIID iid, IUnknown **out)
{
    WCHAR path[6 + 39] = L"CLSID\\";
    struct service_source *source;
    DWORD size = sizeof(LONG);
    LONG services;
    HRESULT hr;

    if (!out) return E_POINTER;
    *out = NULL;
    StringFromGUID2(provider, path + 6, ARRAY_SIZE(path) - 6);
    if (outer || RegGetValueW(HKEY_CLASSES_ROOT, path, L"OLEDB_SERVICES", RRF_RT_REG_DWORD, NULL, &services, &size))
        return CoCreateInstance(provider, outer, context, iid, (void **)out);

    if (!(source = calloc(1, sizeof(*source)))) return E_OUTOFMEMORY;
    source->IUnknown_iface.lpVtbl = &source_vtbl;
    source->IDBProperties_iface.lpVtbl = &service_properties_vtbl;
    source->IDBInitialize_iface.lpVtbl = &service_init_vtbl;
    source->refcount = 1;
    source->default_services = source->services = services;

    hr = CoCreateInstance(provider, &source->IUnknown_iface, context, &IID_IUnknown, (void **)&source->provider);
    if (SUCCEEDED(hr)) hr = IUnknown_QueryInterface(&source->IUnknown_iface, iid, (void **)out);
    TRACE("%s service source %p, mask %#lx, result %#lx.\n", debugstr_guid(provider), source, services, hr);
    IUnknown_Release(&source->IUnknown_iface);
    if (hr == CLASS_E_NOAGGREGATION) return CoCreateInstance(provider, NULL, context, iid, (void **)out);
    return hr;
}
