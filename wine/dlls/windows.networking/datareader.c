/* DataReader over a received WebSocket message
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
#include "roapi.h"

WINE_DEFAULT_DEBUG_CHANNEL(websocket);

struct data_reader
{
    IDataReader IDataReader_iface;
    IClosable IClosable_iface;
    LONG ref;

    BYTE *data;
    UINT32 size, position;
    UnicodeEncoding encoding;
    ByteOrder byte_order;
    InputStreamOptions options;
};

static inline struct data_reader *impl_from_IDataReader( IDataReader *iface )
{
    return CONTAINING_RECORD( iface, struct data_reader, IDataReader_iface );
}

static HRESULT WINAPI reader_QueryInterface( IDataReader *iface, REFIID iid, void **out )
{
    struct data_reader *impl = impl_from_IDataReader( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IDataReader ))
    {
        IInspectable_AddRef( (*out = &impl->IDataReader_iface) );
        return S_OK;
    }
    if (IsEqualGUID( iid, &IID_IClosable ))
    {
        IInspectable_AddRef( (*out = &impl->IClosable_iface) );
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI reader_AddRef( IDataReader *iface )
{
    return InterlockedIncrement( &impl_from_IDataReader( iface )->ref );
}

static ULONG WINAPI reader_Release( IDataReader *iface )
{
    struct data_reader *impl = impl_from_IDataReader( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        free( impl->data );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI reader_GetIids( IDataReader *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI reader_GetRuntimeClassName( IDataReader *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Storage.Streams.DataReader";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI reader_GetTrustLevel( IDataReader *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI reader_get_UnconsumedBufferLength( IDataReader *iface, UINT32 *value )
{
    struct data_reader *impl = impl_from_IDataReader( iface );
    *value = impl->size - impl->position;
    TRACE( "iface %p, value %u.\n", iface, *value );
    return S_OK;
}

static HRESULT WINAPI reader_get_UnicodeEncoding( IDataReader *iface, UnicodeEncoding *value )
{
    *value = impl_from_IDataReader( iface )->encoding;
    return S_OK;
}

static HRESULT WINAPI reader_put_UnicodeEncoding( IDataReader *iface, UnicodeEncoding value )
{
    impl_from_IDataReader( iface )->encoding = value;
    return S_OK;
}

static HRESULT WINAPI reader_get_ByteOrder( IDataReader *iface, ByteOrder *value )
{
    *value = impl_from_IDataReader( iface )->byte_order;
    return S_OK;
}

static HRESULT WINAPI reader_put_ByteOrder( IDataReader *iface, ByteOrder value )
{
    impl_from_IDataReader( iface )->byte_order = value;
    return S_OK;
}

static HRESULT WINAPI reader_get_InputStreamOptions( IDataReader *iface, InputStreamOptions *value )
{
    *value = impl_from_IDataReader( iface )->options;
    return S_OK;
}

static HRESULT WINAPI reader_put_InputStreamOptions( IDataReader *iface, InputStreamOptions value )
{
    impl_from_IDataReader( iface )->options = value;
    return S_OK;
}

/* Reading past the data is an error, as on Windows. */
static HRESULT reader_take( struct data_reader *impl, void *out, UINT32 size, BOOL ordered )
{
    BYTE *dst = out;
    UINT32 i;

    if (size > impl->size - impl->position) return E_BOUNDS;
    if (ordered && impl->byte_order == ByteOrder_BigEndian)
        for (i = 0; i < size; i++) dst[i] = impl->data[impl->position + size - 1 - i];
    else
        memcpy( dst, impl->data + impl->position, size );
    impl->position += size;
    return S_OK;
}

static HRESULT WINAPI reader_ReadByte( IDataReader *iface, BYTE *value )
{
    return reader_take( impl_from_IDataReader( iface ), value, 1, FALSE );
}

static HRESULT WINAPI reader_ReadBytes( IDataReader *iface, UINT32 size, BYTE *value )
{
    TRACE( "iface %p, size %u.\n", iface, size );
    return reader_take( impl_from_IDataReader( iface ), value, size, FALSE );
}

static HRESULT create_buffer( const BYTE *data, UINT32 size, IBuffer **out )
{
    static const WCHAR name[] = L"Windows.Storage.Streams.Buffer";
    IBufferByteAccess *access;
    IBufferFactory *factory;
    HSTRING class_name;
    BYTE *bytes;
    HRESULT hr;

    *out = NULL;
    if (FAILED(hr = WindowsCreateString( name, ARRAY_SIZE(name) - 1, &class_name ))) return hr;
    hr = RoGetActivationFactory( class_name, &IID_IBufferFactory, (void **)&factory );
    WindowsDeleteString( class_name );
    if (FAILED(hr)) return hr;
    hr = IBufferFactory_Create( factory, size, out );
    IBufferFactory_Release( factory );
    if (FAILED(hr)) return hr;

    if (SUCCEEDED(hr = IBuffer_QueryInterface( *out, &IID_IBufferByteAccess, (void **)&access )))
    {
        if (SUCCEEDED(hr = IBufferByteAccess_Buffer( access, &bytes )))
        {
            memcpy( bytes, data, size );
            hr = IBuffer_put_Length( *out, size );
        }
        IBufferByteAccess_Release( access );
    }
    if (FAILED(hr))
    {
        IBuffer_Release( *out );
        *out = NULL;
    }
    return hr;
}

static HRESULT WINAPI reader_ReadBuffer( IDataReader *iface, UINT32 length, IBuffer **buffer )
{
    struct data_reader *impl = impl_from_IDataReader( iface );
    HRESULT hr;

    TRACE( "iface %p, length %u.\n", iface, length );

    if (length > impl->size - impl->position) return E_BOUNDS;
    if (SUCCEEDED(hr = create_buffer( impl->data + impl->position, length, buffer )))
        impl->position += length;
    return hr;
}

static HRESULT WINAPI reader_ReadBoolean( IDataReader *iface, boolean *value )
{
    BYTE byte;
    HRESULT hr = reader_take( impl_from_IDataReader( iface ), &byte, 1, FALSE );
    if (SUCCEEDED(hr)) *value = !!byte;
    return hr;
}

static HRESULT WINAPI reader_ReadGuid( IDataReader *iface, GUID *value )
{
    struct data_reader *impl = impl_from_IDataReader( iface );
    HRESULT hr;

    if (FAILED(hr = reader_take( impl, &value->Data1, sizeof(value->Data1), TRUE ))) return hr;
    if (FAILED(hr = reader_take( impl, &value->Data2, sizeof(value->Data2), TRUE ))) return hr;
    if (FAILED(hr = reader_take( impl, &value->Data3, sizeof(value->Data3), TRUE ))) return hr;
    return reader_take( impl, value->Data4, sizeof(value->Data4), FALSE );
}

#define DEFINE_READ( name, type )                                                       \
static HRESULT WINAPI reader_Read##name( IDataReader *iface, type *value )               \
{                                                                                        \
    return reader_take( impl_from_IDataReader( iface ), value, sizeof(*value), TRUE );   \
}
DEFINE_READ( Int16, INT16 )
DEFINE_READ( Int32, INT32 )
DEFINE_READ( Int64, INT64 )
DEFINE_READ( UInt16, UINT16 )
DEFINE_READ( UInt32, UINT32 )
DEFINE_READ( UInt64, UINT64 )
DEFINE_READ( Single, FLOAT )
DEFINE_READ( Double, DOUBLE )
DEFINE_READ( DateTime, DateTime )
DEFINE_READ( TimeSpan, TimeSpan )

/* code_unit_count is in the encoding's code units: bytes for UTF-8. */
static HRESULT WINAPI reader_ReadString( IDataReader *iface, UINT32 code_unit_count, HSTRING *value )
{
    struct data_reader *impl = impl_from_IDataReader( iface );
    const BYTE *src = impl->data + impl->position;
    HSTRING_BUFFER buffer;
    UINT32 bytes, length, i;
    WCHAR *str;
    HRESULT hr;

    TRACE( "iface %p, code_unit_count %u.\n", iface, code_unit_count );

    bytes = impl->encoding == UnicodeEncoding_Utf8 ? code_unit_count : code_unit_count * 2;
    if (bytes > impl->size - impl->position || bytes < code_unit_count) return E_BOUNDS;
    if (!bytes) return WindowsCreateString( NULL, 0, value );

    if (impl->encoding == UnicodeEncoding_Utf8)
        length = MultiByteToWideChar( CP_UTF8, 0, (const char *)src, bytes, NULL, 0 );
    else
        length = code_unit_count;
    if (FAILED(hr = WindowsPreallocateStringBuffer( length, &str, &buffer ))) return hr;
    if (impl->encoding == UnicodeEncoding_Utf8)
        MultiByteToWideChar( CP_UTF8, 0, (const char *)src, bytes, str, length );
    else if (impl->encoding == UnicodeEncoding_Utf16LE)
        for (i = 0; i < length; i++) str[i] = src[2 * i] | src[2 * i + 1] << 8;
    else
        for (i = 0; i < length; i++) str[i] = src[2 * i] << 8 | src[2 * i + 1];
    if (SUCCEEDED(hr = WindowsPromoteStringBuffer( buffer, value ))) impl->position += bytes;
    else WindowsDeleteStringBuffer( buffer );
    return hr;
}

static HRESULT load_async( IUnknown *invoker, IUnknown *param, PROPVARIANT *result, BOOL called_async )
{
    struct data_reader *impl = impl_from_IDataReader( (IDataReader *)invoker );

    result->vt = VT_UI4;
    result->ulVal = impl->size - impl->position;
    return S_OK;
}

/* The whole message is loaded already. */
static HRESULT WINAPI reader_LoadAsync( IDataReader *iface, UINT32 count, IAsyncOperation_UINT32 **operation )
{
    TRACE( "iface %p, count %u, operation %p.\n", iface, count, operation );
    return async_operation_uint32_create( (IUnknown *)iface, NULL, load_async, operation );
}

static HRESULT WINAPI reader_DetachBuffer( IDataReader *iface, IBuffer **buffer )
{
    struct data_reader *impl = impl_from_IDataReader( iface );
    return reader_ReadBuffer( iface, impl->size - impl->position, buffer );
}

static HRESULT WINAPI reader_DetachStream( IDataReader *iface, IInputStream **stream )
{
    FIXME( "iface %p, stream %p stub!\n", iface, stream );
    *stream = NULL;
    return E_NOTIMPL;
}

static const struct IDataReaderVtbl reader_vtbl =
{
    reader_QueryInterface,
    reader_AddRef,
    reader_Release,
    reader_GetIids,
    reader_GetRuntimeClassName,
    reader_GetTrustLevel,
    reader_get_UnconsumedBufferLength,
    reader_get_UnicodeEncoding,
    reader_put_UnicodeEncoding,
    reader_get_ByteOrder,
    reader_put_ByteOrder,
    reader_get_InputStreamOptions,
    reader_put_InputStreamOptions,
    reader_ReadByte,
    reader_ReadBytes,
    reader_ReadBuffer,
    reader_ReadBoolean,
    reader_ReadGuid,
    reader_ReadInt16,
    reader_ReadInt32,
    reader_ReadInt64,
    reader_ReadUInt16,
    reader_ReadUInt32,
    reader_ReadUInt64,
    reader_ReadSingle,
    reader_ReadDouble,
    reader_ReadString,
    reader_ReadDateTime,
    reader_ReadTimeSpan,
    reader_LoadAsync,
    reader_DetachBuffer,
    reader_DetachStream,
};

DEFINE_IINSPECTABLE( reader_closable, IClosable, struct data_reader, IDataReader_iface )

static HRESULT WINAPI reader_closable_Close( IClosable *iface )
{
    TRACE( "iface %p.\n", iface );
    return S_OK;
}

static const struct IClosableVtbl reader_closable_vtbl =
{
    reader_closable_QueryInterface,
    reader_closable_AddRef,
    reader_closable_Release,
    reader_closable_GetIids,
    reader_closable_GetRuntimeClassName,
    reader_closable_GetTrustLevel,
    reader_closable_Close,
};

HRESULT data_reader_create( const BYTE *data, UINT32 size, IDataReader **out )
{
    struct data_reader *impl;

    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    if (size && !(impl->data = malloc( size )))
    {
        free( impl );
        return E_OUTOFMEMORY;
    }
    impl->IDataReader_iface.lpVtbl = &reader_vtbl;
    impl->IClosable_iface.lpVtbl = &reader_closable_vtbl;
    impl->ref = 1;
    memcpy( impl->data, data, size );
    impl->size = size;
    impl->encoding = UnicodeEncoding_Utf8;
    impl->byte_order = ByteOrder_BigEndian;
    *out = &impl->IDataReader_iface;
    return S_OK;
}
