/* IVector<HSTRING> for MessageWebSocketControl.SupportedProtocols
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

#include "private.h"

WINE_DEFAULT_DEBUG_CHANNEL(websocket);

struct vector_hstring
{
    IVector_HSTRING IVector_HSTRING_iface;
    LONG ref;
    CRITICAL_SECTION cs;
    HSTRING *elements;
    UINT32 size, capacity;
};

static inline struct vector_hstring *impl_from_IVector_HSTRING( IVector_HSTRING *iface )
{
    return CONTAINING_RECORD( iface, struct vector_hstring, IVector_HSTRING_iface );
}

static HRESULT WINAPI vector_QueryInterface( IVector_HSTRING *iface, REFIID iid, void **out )
{
    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IVector_HSTRING ))
    {
        IInspectable_AddRef( (*out = iface) );
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI vector_AddRef( IVector_HSTRING *iface )
{
    return InterlockedIncrement( &impl_from_IVector_HSTRING( iface )->ref );
}

static ULONG WINAPI vector_Release( IVector_HSTRING *iface )
{
    struct vector_hstring *impl = impl_from_IVector_HSTRING( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );
    UINT32 i;

    if (!ref)
    {
        for (i = 0; i < impl->size; i++) WindowsDeleteString( impl->elements[i] );
        free( impl->elements );
        impl->cs.DebugInfo->Spare[0] = 0;
        DeleteCriticalSection( &impl->cs );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI vector_GetIids( IVector_HSTRING *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI vector_GetRuntimeClassName( IVector_HSTRING *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Foundation.Collections.IVector`1<String>";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI vector_GetTrustLevel( IVector_HSTRING *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI vector_GetAt( IVector_HSTRING *iface, UINT32 index, HSTRING *value )
{
    struct vector_hstring *impl = impl_from_IVector_HSTRING( iface );
    HRESULT hr;

    EnterCriticalSection( &impl->cs );
    if (index >= impl->size) hr = E_BOUNDS;
    else hr = WindowsDuplicateString( impl->elements[index], value );
    LeaveCriticalSection( &impl->cs );
    return hr;
}

static HRESULT WINAPI vector_get_Size( IVector_HSTRING *iface, UINT32 *value )
{
    *value = impl_from_IVector_HSTRING( iface )->size;
    return S_OK;
}

static HRESULT WINAPI vector_GetView( IVector_HSTRING *iface, IVectorView_HSTRING **value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    *value = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI vector_IndexOf( IVector_HSTRING *iface, HSTRING element, UINT32 *index, BOOLEAN *found )
{
    struct vector_hstring *impl = impl_from_IVector_HSTRING( iface );
    INT32 order;
    UINT32 i;

    EnterCriticalSection( &impl->cs );
    for (i = 0; i < impl->size; i++)
        if (SUCCEEDED(WindowsCompareStringOrdinal( impl->elements[i], element, &order )) && !order) break;
    *found = i < impl->size;
    *index = *found ? i : 0;
    LeaveCriticalSection( &impl->cs );
    return S_OK;
}

static HRESULT vector_reserve( struct vector_hstring *impl, UINT32 size )
{
    HSTRING *elements;
    UINT32 capacity;

    if (size <= impl->capacity) return S_OK;
    capacity = max( size, impl->capacity * 2 );
    if (!(elements = realloc( impl->elements, capacity * sizeof(*elements) ))) return E_OUTOFMEMORY;
    impl->elements = elements;
    impl->capacity = capacity;
    return S_OK;
}

static HRESULT WINAPI vector_SetAt( IVector_HSTRING *iface, UINT32 index, HSTRING value )
{
    struct vector_hstring *impl = impl_from_IVector_HSTRING( iface );
    HSTRING copy;
    HRESULT hr;

    if (FAILED(hr = WindowsDuplicateString( value, &copy ))) return hr;
    EnterCriticalSection( &impl->cs );
    if (index >= impl->size) hr = E_BOUNDS;
    else
    {
        WindowsDeleteString( impl->elements[index] );
        impl->elements[index] = copy;
        copy = NULL;
    }
    LeaveCriticalSection( &impl->cs );
    WindowsDeleteString( copy );
    return hr;
}

static HRESULT WINAPI vector_InsertAt( IVector_HSTRING *iface, UINT32 index, HSTRING value )
{
    struct vector_hstring *impl = impl_from_IVector_HSTRING( iface );
    HSTRING copy;
    HRESULT hr;

    if (FAILED(hr = WindowsDuplicateString( value, &copy ))) return hr;
    EnterCriticalSection( &impl->cs );
    if (index > impl->size) hr = E_BOUNDS;
    else if (SUCCEEDED(hr = vector_reserve( impl, impl->size + 1 )))
    {
        memmove( impl->elements + index + 1, impl->elements + index, (impl->size - index) * sizeof(*impl->elements) );
        impl->elements[index] = copy;
        impl->size++;
        copy = NULL;
    }
    LeaveCriticalSection( &impl->cs );
    WindowsDeleteString( copy );
    return hr;
}

static HRESULT WINAPI vector_RemoveAt( IVector_HSTRING *iface, UINT32 index )
{
    struct vector_hstring *impl = impl_from_IVector_HSTRING( iface );
    HRESULT hr = S_OK;

    EnterCriticalSection( &impl->cs );
    if (index >= impl->size) hr = E_BOUNDS;
    else
    {
        WindowsDeleteString( impl->elements[index] );
        memmove( impl->elements + index, impl->elements + index + 1, (impl->size - index - 1) * sizeof(*impl->elements) );
        impl->size--;
    }
    LeaveCriticalSection( &impl->cs );
    return hr;
}

static HRESULT WINAPI vector_Append( IVector_HSTRING *iface, HSTRING value )
{
    return vector_InsertAt( iface, impl_from_IVector_HSTRING( iface )->size, value );
}

static HRESULT WINAPI vector_RemoveAtEnd( IVector_HSTRING *iface )
{
    struct vector_hstring *impl = impl_from_IVector_HSTRING( iface );
    return impl->size ? vector_RemoveAt( iface, impl->size - 1 ) : E_BOUNDS;
}

static HRESULT WINAPI vector_Clear( IVector_HSTRING *iface )
{
    struct vector_hstring *impl = impl_from_IVector_HSTRING( iface );

    EnterCriticalSection( &impl->cs );
    while (impl->size) WindowsDeleteString( impl->elements[--impl->size] );
    LeaveCriticalSection( &impl->cs );
    return S_OK;
}

static HRESULT WINAPI vector_GetMany( IVector_HSTRING *iface, UINT32 start, UINT32 count, HSTRING *items, UINT32 *value )
{
    struct vector_hstring *impl = impl_from_IVector_HSTRING( iface );
    HRESULT hr = S_OK;
    UINT32 i;

    *value = 0;
    EnterCriticalSection( &impl->cs );
    for (i = start; i < impl->size && *value < count && SUCCEEDED(hr); i++)
        if (SUCCEEDED(hr = WindowsDuplicateString( impl->elements[i], &items[*value] ))) (*value)++;
    LeaveCriticalSection( &impl->cs );
    return hr;
}

static HRESULT WINAPI vector_ReplaceAll( IVector_HSTRING *iface, UINT32 count, HSTRING *items )
{
    HRESULT hr = S_OK;
    UINT32 i;

    vector_Clear( iface );
    for (i = 0; i < count && SUCCEEDED(hr); i++) hr = vector_Append( iface, items[i] );
    return hr;
}

static const struct IVector_HSTRINGVtbl vector_vtbl =
{
    vector_QueryInterface,
    vector_AddRef,
    vector_Release,
    vector_GetIids,
    vector_GetRuntimeClassName,
    vector_GetTrustLevel,
    vector_GetAt,
    vector_get_Size,
    vector_GetView,
    vector_IndexOf,
    vector_SetAt,
    vector_InsertAt,
    vector_RemoveAt,
    vector_Append,
    vector_RemoveAtEnd,
    vector_Clear,
    vector_GetMany,
    vector_ReplaceAll,
};

HRESULT vector_hstring_create( IVector_HSTRING **out )
{
    struct vector_hstring *impl;

    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->IVector_HSTRING_iface.lpVtbl = &vector_vtbl;
    impl->ref = 1;
    InitializeCriticalSectionEx( &impl->cs, 0, RTL_CRITICAL_SECTION_FLAG_FORCE_DEBUG_INFO );
    impl->cs.DebugInfo->Spare[0] = (DWORD_PTR)(__FILE__ ": vector_hstring.cs");
    *out = &impl->IVector_HSTRING_iface;
    return S_OK;
}
