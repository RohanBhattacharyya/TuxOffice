/* Windows.Networking.Sockets.MessageWebSocket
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

/* A message WebSocket on WinHTTP's WebSocket API. PowerPoint's Presenter Coach
 * streams speech to the service through one. ConnectAsync upgrades a request
 * on the thread pool; a thread then receives, raising MessageReceived for each
 * message and Closed at the end. Each write to the output stream is a message;
 * sends are serialized and made in order, from the caller's thread. */

#include "private.h"
#include "winhttp.h"

WINE_DEFAULT_DEBUG_CHANNEL(websocket);

struct handler_entry
{
    EventRegistrationToken token;
    IUnknown *handler;
};

struct handler_list
{
    struct handler_entry *entries;
    UINT32 count, capacity;
};

struct header
{
    WCHAR *name, *value;
};

enum socket_state
{
    SOCKET_NEW,
    SOCKET_CONNECTING,
    SOCKET_OPEN,
    SOCKET_CLOSED,
};

struct control;

struct websocket
{
    IMessageWebSocket IMessageWebSocket_iface;
    IMessageWebSocket2 IMessageWebSocket2_iface;
    IMessageWebSocket3 IMessageWebSocket3_iface;
    IWebSocket IWebSocket_iface;
    IClosable IClosable_iface;
    LONG ref;

    CRITICAL_SECTION cs;
    struct control *control;
    struct handler_list received, closed;
    struct header *headers;
    UINT32 header_count;
    INT64 next_token;
    enum socket_state state;
    HSTRING protocol;

    HINTERNET session, connection, socket;
    CRITICAL_SECTION send_cs;
    HANDLE thread;
};

static inline struct websocket *impl_from_IMessageWebSocket( IMessageWebSocket *iface )
{
    return CONTAINING_RECORD( iface, struct websocket, IMessageWebSocket_iface );
}

/* Event handlers */

static HRESULT handlers_add( struct websocket *ws, struct handler_list *list, IUnknown *handler,
        EventRegistrationToken *token )
{
    struct handler_entry *entries;
    HRESULT hr = S_OK;

    if (!handler) return E_INVALIDARG;
    EnterCriticalSection( &ws->cs );
    if (list->count == list->capacity)
    {
        UINT32 capacity = max( 4, list->capacity * 2 );
        if (!(entries = realloc( list->entries, capacity * sizeof(*entries) ))) hr = E_OUTOFMEMORY;
        else
        {
            list->entries = entries;
            list->capacity = capacity;
        }
    }
    if (SUCCEEDED(hr))
    {
        token->value = ++ws->next_token;
        list->entries[list->count].token = *token;
        IUnknown_AddRef( (list->entries[list->count].handler = handler) );
        list->count++;
    }
    LeaveCriticalSection( &ws->cs );
    return hr;
}

static HRESULT handlers_remove( struct websocket *ws, struct handler_list *list, EventRegistrationToken token )
{
    IUnknown *handler = NULL;
    UINT32 i;

    EnterCriticalSection( &ws->cs );
    for (i = 0; i < list->count; i++)
    {
        if (list->entries[i].token.value != token.value) continue;
        handler = list->entries[i].handler;
        memmove( list->entries + i, list->entries + i + 1, (list->count - i - 1) * sizeof(*list->entries) );
        list->count--;
        break;
    }
    LeaveCriticalSection( &ws->cs );
    if (handler) IUnknown_Release( handler );
    return S_OK;
}

static void handlers_clear( struct handler_list *list )
{
    while (list->count) IUnknown_Release( list->entries[--list->count].handler );
    free( list->entries );
    list->entries = NULL;
    list->capacity = 0;
}

/* A copy of the handlers, so that they are invoked outside the lock. */
static IUnknown **handlers_snapshot( struct websocket *ws, struct handler_list *list, UINT32 *count )
{
    IUnknown **handlers;
    UINT32 i;

    EnterCriticalSection( &ws->cs );
    if ((handlers = malloc( max( 1, list->count ) * sizeof(*handlers) )))
    {
        for (i = 0; i < list->count; i++) IUnknown_AddRef( (handlers[i] = list->entries[i].handler) );
        *count = list->count;
    }
    else *count = 0;
    LeaveCriticalSection( &ws->cs );
    return handlers;
}

/* MessageWebSocketControl */

struct control
{
    IMessageWebSocketControl IMessageWebSocketControl_iface;
    IMessageWebSocketControl2 IMessageWebSocketControl2_iface;
    IWebSocketControl IWebSocketControl_iface;
    IWebSocketControl2 IWebSocketControl2_iface;
    LONG ref;

    UINT32 max_message_size;
    SocketMessageType message_type;
    MessageWebSocketReceiveMode receive_mode;
    UINT32 outbound_buffer_size;
    TimeSpan pong_interval;
    IVector_HSTRING *protocols;
};

static inline struct control *impl_from_IMessageWebSocketControl( IMessageWebSocketControl *iface )
{
    return CONTAINING_RECORD( iface, struct control, IMessageWebSocketControl_iface );
}

static HRESULT WINAPI control_QueryInterface( IMessageWebSocketControl *iface, REFIID iid, void **out )
{
    struct control *impl = impl_from_IMessageWebSocketControl( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IMessageWebSocketControl ))
        *out = &impl->IMessageWebSocketControl_iface;
    else if (IsEqualGUID( iid, &IID_IMessageWebSocketControl2 ))
        *out = &impl->IMessageWebSocketControl2_iface;
    else if (IsEqualGUID( iid, &IID_IWebSocketControl ))
        *out = &impl->IWebSocketControl_iface;
    else if (IsEqualGUID( iid, &IID_IWebSocketControl2 ))
        *out = &impl->IWebSocketControl2_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IInspectable_AddRef( (IInspectable *)*out );
    return S_OK;
}

static ULONG WINAPI control_AddRef( IMessageWebSocketControl *iface )
{
    return InterlockedIncrement( &impl_from_IMessageWebSocketControl( iface )->ref );
}

static ULONG WINAPI control_Release( IMessageWebSocketControl *iface )
{
    struct control *impl = impl_from_IMessageWebSocketControl( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        IVector_HSTRING_Release( impl->protocols );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI control_GetIids( IMessageWebSocketControl *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI control_GetRuntimeClassName( IMessageWebSocketControl *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Networking.Sockets.MessageWebSocketControl";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI control_GetTrustLevel( IMessageWebSocketControl *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI control_get_MaxMessageSize( IMessageWebSocketControl *iface, UINT32 *value )
{
    *value = impl_from_IMessageWebSocketControl( iface )->max_message_size;
    return S_OK;
}

static HRESULT WINAPI control_put_MaxMessageSize( IMessageWebSocketControl *iface, UINT32 value )
{
    TRACE( "iface %p, value %u.\n", iface, value );
    if (!value) return E_INVALIDARG;
    impl_from_IMessageWebSocketControl( iface )->max_message_size = value;
    return S_OK;
}

static HRESULT WINAPI control_get_MessageType( IMessageWebSocketControl *iface, SocketMessageType *value )
{
    *value = impl_from_IMessageWebSocketControl( iface )->message_type;
    return S_OK;
}

static HRESULT WINAPI control_put_MessageType( IMessageWebSocketControl *iface, SocketMessageType value )
{
    TRACE( "iface %p, value %d.\n", iface, value );
    impl_from_IMessageWebSocketControl( iface )->message_type = value;
    return S_OK;
}

static const struct IMessageWebSocketControlVtbl control_vtbl =
{
    control_QueryInterface,
    control_AddRef,
    control_Release,
    control_GetIids,
    control_GetRuntimeClassName,
    control_GetTrustLevel,
    control_get_MaxMessageSize,
    control_put_MaxMessageSize,
    control_get_MessageType,
    control_put_MessageType,
};

DEFINE_IINSPECTABLE( control2, IMessageWebSocketControl2, struct control, IMessageWebSocketControl_iface )

static HRESULT WINAPI control2_get_DesiredUnsolicitedPongInterval( IMessageWebSocketControl2 *iface, TimeSpan *value )
{
    *value = impl_from_IMessageWebSocketControl2( iface )->pong_interval;
    return S_OK;
}

static HRESULT WINAPI control2_put_DesiredUnsolicitedPongInterval( IMessageWebSocketControl2 *iface, TimeSpan value )
{
    TRACE( "iface %p, value %I64d.\n", iface, value.Duration );
    impl_from_IMessageWebSocketControl2( iface )->pong_interval = value;
    return S_OK;
}

static HRESULT WINAPI control2_get_ActualUnsolicitedPongInterval( IMessageWebSocketControl2 *iface, TimeSpan *value )
{
    value->Duration = 0;
    return S_OK;
}

static HRESULT WINAPI control2_get_ReceiveMode( IMessageWebSocketControl2 *iface, MessageWebSocketReceiveMode *value )
{
    *value = impl_from_IMessageWebSocketControl2( iface )->receive_mode;
    return S_OK;
}

static HRESULT WINAPI control2_put_ReceiveMode( IMessageWebSocketControl2 *iface, MessageWebSocketReceiveMode value )
{
    TRACE( "iface %p, value %d.\n", iface, value );
    impl_from_IMessageWebSocketControl2( iface )->receive_mode = value;
    return S_OK;
}

static HRESULT WINAPI control2_get_ClientCertificate( IMessageWebSocketControl2 *iface, IInspectable **value )
{
    *value = NULL;
    return S_OK;
}

static HRESULT WINAPI control2_put_ClientCertificate( IMessageWebSocketControl2 *iface, IInspectable *value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    return S_OK;
}

static const struct IMessageWebSocketControl2Vtbl control2_vtbl =
{
    control2_QueryInterface,
    control2_AddRef,
    control2_Release,
    control2_GetIids,
    control2_GetRuntimeClassName,
    control2_GetTrustLevel,
    control2_get_DesiredUnsolicitedPongInterval,
    control2_put_DesiredUnsolicitedPongInterval,
    control2_get_ActualUnsolicitedPongInterval,
    control2_get_ReceiveMode,
    control2_put_ReceiveMode,
    control2_get_ClientCertificate,
    control2_put_ClientCertificate,
};

DEFINE_IINSPECTABLE( websocket_control, IWebSocketControl, struct control, IMessageWebSocketControl_iface )

static HRESULT WINAPI websocket_control_get_OutboundBufferSizeInBytes( IWebSocketControl *iface, UINT32 *value )
{
    *value = impl_from_IWebSocketControl( iface )->outbound_buffer_size;
    return S_OK;
}

static HRESULT WINAPI websocket_control_put_OutboundBufferSizeInBytes( IWebSocketControl *iface, UINT32 value )
{
    impl_from_IWebSocketControl( iface )->outbound_buffer_size = value;
    return S_OK;
}

static HRESULT WINAPI websocket_control_get_ServerCredential( IWebSocketControl *iface, IInspectable **value )
{
    *value = NULL;
    return S_OK;
}

static HRESULT WINAPI websocket_control_put_ServerCredential( IWebSocketControl *iface, IInspectable *value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    return S_OK;
}

static HRESULT WINAPI websocket_control_get_ProxyCredential( IWebSocketControl *iface, IInspectable **value )
{
    *value = NULL;
    return S_OK;
}

static HRESULT WINAPI websocket_control_put_ProxyCredential( IWebSocketControl *iface, IInspectable *value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    return S_OK;
}

static HRESULT WINAPI websocket_control_get_SupportedProtocols( IWebSocketControl *iface, IVector_HSTRING **value )
{
    struct control *impl = impl_from_IWebSocketControl( iface );
    IVector_HSTRING_AddRef( (*value = impl->protocols) );
    return S_OK;
}

static const struct IWebSocketControlVtbl websocket_control_vtbl =
{
    websocket_control_QueryInterface,
    websocket_control_AddRef,
    websocket_control_Release,
    websocket_control_GetIids,
    websocket_control_GetRuntimeClassName,
    websocket_control_GetTrustLevel,
    websocket_control_get_OutboundBufferSizeInBytes,
    websocket_control_put_OutboundBufferSizeInBytes,
    websocket_control_get_ServerCredential,
    websocket_control_put_ServerCredential,
    websocket_control_get_ProxyCredential,
    websocket_control_put_ProxyCredential,
    websocket_control_get_SupportedProtocols,
};

DEFINE_IINSPECTABLE( websocket_control2, IWebSocketControl2, struct control, IMessageWebSocketControl_iface )

static HRESULT WINAPI websocket_control2_get_IgnorableServerCertificateErrors( IWebSocketControl2 *iface,
        IInspectable **value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    *value = NULL;
    return E_NOTIMPL;
}

static const struct IWebSocketControl2Vtbl websocket_control2_vtbl =
{
    websocket_control2_QueryInterface,
    websocket_control2_AddRef,
    websocket_control2_Release,
    websocket_control2_GetIids,
    websocket_control2_GetRuntimeClassName,
    websocket_control2_GetTrustLevel,
    websocket_control2_get_IgnorableServerCertificateErrors,
};

static HRESULT control_create( struct control **out )
{
    struct control *impl;
    HRESULT hr;

    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->IMessageWebSocketControl_iface.lpVtbl = &control_vtbl;
    impl->IMessageWebSocketControl2_iface.lpVtbl = &control2_vtbl;
    impl->IWebSocketControl_iface.lpVtbl = &websocket_control_vtbl;
    impl->IWebSocketControl2_iface.lpVtbl = &websocket_control2_vtbl;
    impl->ref = 1;
    impl->max_message_size = 0x2000000; /* 32 MiB, as on Windows */
    impl->message_type = SocketMessageType_Binary;
    impl->receive_mode = MessageWebSocketReceiveMode_FullMessage;
    if (FAILED(hr = vector_hstring_create( &impl->protocols )))
    {
        free( impl );
        return hr;
    }
    *out = impl;
    return S_OK;
}

/* MessageWebSocketInformation */

struct information
{
    IWebSocketInformation IWebSocketInformation_iface;
    IWebSocketInformation2 IWebSocketInformation2_iface;
    LONG ref;
    struct websocket *websocket;
};

static inline struct information *impl_from_IWebSocketInformation( IWebSocketInformation *iface )
{
    return CONTAINING_RECORD( iface, struct information, IWebSocketInformation_iface );
}

static HRESULT WINAPI information_QueryInterface( IWebSocketInformation *iface, REFIID iid, void **out )
{
    struct information *impl = impl_from_IWebSocketInformation( iface );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IWebSocketInformation ))
        *out = &impl->IWebSocketInformation_iface;
    else if (IsEqualGUID( iid, &IID_IWebSocketInformation2 ))
        *out = &impl->IWebSocketInformation2_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IInspectable_AddRef( (IInspectable *)*out );
    return S_OK;
}

static ULONG WINAPI information_AddRef( IWebSocketInformation *iface )
{
    return InterlockedIncrement( &impl_from_IWebSocketInformation( iface )->ref );
}

static ULONG WINAPI information_Release( IWebSocketInformation *iface )
{
    struct information *impl = impl_from_IWebSocketInformation( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        IMessageWebSocket_Release( &impl->websocket->IMessageWebSocket_iface );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI information_GetIids( IWebSocketInformation *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI information_GetRuntimeClassName( IWebSocketInformation *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Networking.Sockets.MessageWebSocketInformation";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI information_GetTrustLevel( IWebSocketInformation *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI information_get_LocalAddress( IWebSocketInformation *iface, IInspectable **value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    *value = NULL;
    return S_OK;
}

static HRESULT WINAPI information_get_BandwidthStatistics( IWebSocketInformation *iface, BandwidthStatistics *value )
{
    memset( value, 0, sizeof(*value) );
    return S_OK;
}

static HRESULT WINAPI information_get_Protocol( IWebSocketInformation *iface, HSTRING *value )
{
    struct websocket *ws = impl_from_IWebSocketInformation( iface )->websocket;
    HRESULT hr;

    EnterCriticalSection( &ws->cs );
    hr = WindowsDuplicateString( ws->protocol, value );
    LeaveCriticalSection( &ws->cs );
    return hr;
}

static const struct IWebSocketInformationVtbl information_vtbl =
{
    information_QueryInterface,
    information_AddRef,
    information_Release,
    information_GetIids,
    information_GetRuntimeClassName,
    information_GetTrustLevel,
    information_get_LocalAddress,
    information_get_BandwidthStatistics,
    information_get_Protocol,
};

DEFINE_IINSPECTABLE( information2, IWebSocketInformation2, struct information, IWebSocketInformation_iface )

static HRESULT WINAPI information2_get_ServerCertificate( IWebSocketInformation2 *iface, IInspectable **value )
{
    *value = NULL;
    return S_OK;
}

static HRESULT WINAPI information2_get_ServerCertificateErrorSeverity( IWebSocketInformation2 *iface,
        SocketSslErrorSeverity *value )
{
    *value = SocketSslErrorSeverity_None;
    return S_OK;
}

static HRESULT WINAPI information2_get_ServerCertificateErrors( IWebSocketInformation2 *iface, IInspectable **value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    *value = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI information2_get_ServerIntermediateCertificates( IWebSocketInformation2 *iface,
        IInspectable **value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    *value = NULL;
    return E_NOTIMPL;
}

static const struct IWebSocketInformation2Vtbl information2_vtbl =
{
    information2_QueryInterface,
    information2_AddRef,
    information2_Release,
    information2_GetIids,
    information2_GetRuntimeClassName,
    information2_GetTrustLevel,
    information2_get_ServerCertificate,
    information2_get_ServerCertificateErrorSeverity,
    information2_get_ServerCertificateErrors,
    information2_get_ServerIntermediateCertificates,
};

/* MessageWebSocketMessageReceivedEventArgs */

struct received_args
{
    IMessageWebSocketMessageReceivedEventArgs IMessageWebSocketMessageReceivedEventArgs_iface;
    IMessageWebSocketMessageReceivedEventArgs2 IMessageWebSocketMessageReceivedEventArgs2_iface;
    LONG ref;
    SocketMessageType type;
    BOOL complete;
    BYTE *data;
    UINT32 size;
};

static inline struct received_args *impl_from_IMessageWebSocketMessageReceivedEventArgs(
        IMessageWebSocketMessageReceivedEventArgs *iface )
{
    return CONTAINING_RECORD( iface, struct received_args, IMessageWebSocketMessageReceivedEventArgs_iface );
}

static HRESULT WINAPI received_args_QueryInterface( IMessageWebSocketMessageReceivedEventArgs *iface,
        REFIID iid, void **out )
{
    struct received_args *impl = impl_from_IMessageWebSocketMessageReceivedEventArgs( iface );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IMessageWebSocketMessageReceivedEventArgs ))
        *out = &impl->IMessageWebSocketMessageReceivedEventArgs_iface;
    else if (IsEqualGUID( iid, &IID_IMessageWebSocketMessageReceivedEventArgs2 ))
        *out = &impl->IMessageWebSocketMessageReceivedEventArgs2_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IInspectable_AddRef( (IInspectable *)*out );
    return S_OK;
}

static ULONG WINAPI received_args_AddRef( IMessageWebSocketMessageReceivedEventArgs *iface )
{
    return InterlockedIncrement( &impl_from_IMessageWebSocketMessageReceivedEventArgs( iface )->ref );
}

static ULONG WINAPI received_args_Release( IMessageWebSocketMessageReceivedEventArgs *iface )
{
    struct received_args *impl = impl_from_IMessageWebSocketMessageReceivedEventArgs( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        free( impl->data );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI received_args_GetIids( IMessageWebSocketMessageReceivedEventArgs *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI received_args_GetRuntimeClassName( IMessageWebSocketMessageReceivedEventArgs *iface,
        HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Networking.Sockets.MessageWebSocketMessageReceivedEventArgs";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI received_args_GetTrustLevel( IMessageWebSocketMessageReceivedEventArgs *iface,
        TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI received_args_get_MessageType( IMessageWebSocketMessageReceivedEventArgs *iface,
        SocketMessageType *value )
{
    *value = impl_from_IMessageWebSocketMessageReceivedEventArgs( iface )->type;
    return S_OK;
}

static HRESULT WINAPI received_args_GetDataReader( IMessageWebSocketMessageReceivedEventArgs *iface,
        IDataReader **reader )
{
    struct received_args *impl = impl_from_IMessageWebSocketMessageReceivedEventArgs( iface );

    TRACE( "iface %p, reader %p.\n", iface, reader );
    return data_reader_create( impl->data, impl->size, reader );
}

static HRESULT WINAPI received_args_GetDataStream( IMessageWebSocketMessageReceivedEventArgs *iface,
        IInputStream **stream )
{
    FIXME( "iface %p, stream %p stub!\n", iface, stream );
    *stream = NULL;
    return E_NOTIMPL;
}

static const struct IMessageWebSocketMessageReceivedEventArgsVtbl received_args_vtbl =
{
    received_args_QueryInterface,
    received_args_AddRef,
    received_args_Release,
    received_args_GetIids,
    received_args_GetRuntimeClassName,
    received_args_GetTrustLevel,
    received_args_get_MessageType,
    received_args_GetDataReader,
    received_args_GetDataStream,
};

DEFINE_IINSPECTABLE( received_args2, IMessageWebSocketMessageReceivedEventArgs2, struct received_args,
        IMessageWebSocketMessageReceivedEventArgs_iface )

static HRESULT WINAPI received_args2_get_IsMessageComplete( IMessageWebSocketMessageReceivedEventArgs2 *iface,
        boolean *value )
{
    *value = impl_from_IMessageWebSocketMessageReceivedEventArgs2( iface )->complete;
    return S_OK;
}

static const struct IMessageWebSocketMessageReceivedEventArgs2Vtbl received_args2_vtbl =
{
    received_args2_QueryInterface,
    received_args2_AddRef,
    received_args2_Release,
    received_args2_GetIids,
    received_args2_GetRuntimeClassName,
    received_args2_GetTrustLevel,
    received_args2_get_IsMessageComplete,
};

/* WebSocketClosedEventArgs */

struct closed_args
{
    IWebSocketClosedEventArgs IWebSocketClosedEventArgs_iface;
    LONG ref;
    UINT16 code;
    HSTRING reason;
};

static inline struct closed_args *impl_from_IWebSocketClosedEventArgs( IWebSocketClosedEventArgs *iface )
{
    return CONTAINING_RECORD( iface, struct closed_args, IWebSocketClosedEventArgs_iface );
}

static HRESULT WINAPI closed_args_QueryInterface( IWebSocketClosedEventArgs *iface, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IWebSocketClosedEventArgs ))
    {
        IInspectable_AddRef( (*out = iface) );
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI closed_args_AddRef( IWebSocketClosedEventArgs *iface )
{
    return InterlockedIncrement( &impl_from_IWebSocketClosedEventArgs( iface )->ref );
}

static ULONG WINAPI closed_args_Release( IWebSocketClosedEventArgs *iface )
{
    struct closed_args *impl = impl_from_IWebSocketClosedEventArgs( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        WindowsDeleteString( impl->reason );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI closed_args_GetIids( IWebSocketClosedEventArgs *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI closed_args_GetRuntimeClassName( IWebSocketClosedEventArgs *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Networking.Sockets.WebSocketClosedEventArgs";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI closed_args_GetTrustLevel( IWebSocketClosedEventArgs *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI closed_args_get_Code( IWebSocketClosedEventArgs *iface, UINT16 *value )
{
    *value = impl_from_IWebSocketClosedEventArgs( iface )->code;
    return S_OK;
}

static HRESULT WINAPI closed_args_get_Reason( IWebSocketClosedEventArgs *iface, HSTRING *value )
{
    return WindowsDuplicateString( impl_from_IWebSocketClosedEventArgs( iface )->reason, value );
}

static const struct IWebSocketClosedEventArgsVtbl closed_args_vtbl =
{
    closed_args_QueryInterface,
    closed_args_AddRef,
    closed_args_Release,
    closed_args_GetIids,
    closed_args_GetRuntimeClassName,
    closed_args_GetTrustLevel,
    closed_args_get_Code,
    closed_args_get_Reason,
};

/* Receiving */

static void raise_received( struct websocket *ws, SocketMessageType type, BOOL complete, const BYTE *data, UINT32 size )
{
    struct received_args *args;
    IUnknown **handlers;
    UINT32 count, i;

    TRACE( "ws %p, type %d, complete %d, size %u.\n", ws, type, complete, size );

    if (!(args = calloc( 1, sizeof(*args) ))) return;
    if (size && !(args->data = malloc( size )))
    {
        free( args );
        return;
    }
    args->IMessageWebSocketMessageReceivedEventArgs_iface.lpVtbl = &received_args_vtbl;
    args->IMessageWebSocketMessageReceivedEventArgs2_iface.lpVtbl = &received_args2_vtbl;
    args->ref = 1;
    args->type = type;
    args->complete = complete;
    memcpy( args->data, data, size );
    args->size = size;

    handlers = handlers_snapshot( ws, &ws->received, &count );
    for (i = 0; i < count; i++)
    {
        ITypedEventHandler_MessageWebSocket_MessageWebSocketMessageReceivedEventArgs *handler = (void *)handlers[i];
        ITypedEventHandler_MessageWebSocket_MessageWebSocketMessageReceivedEventArgs_Invoke( handler,
                (IMessageWebSocket *)&ws->IMessageWebSocket_iface, &args->IMessageWebSocketMessageReceivedEventArgs_iface );
        IUnknown_Release( handlers[i] );
    }
    free( handlers );
    IMessageWebSocketMessageReceivedEventArgs_Release( &args->IMessageWebSocketMessageReceivedEventArgs_iface );
}

static void raise_closed( struct websocket *ws, UINT16 code, const WCHAR *reason )
{
    struct closed_args *args;
    IUnknown **handlers;
    UINT32 count, i;

    TRACE( "ws %p, code %u, reason %s.\n", ws, code, debugstr_w( reason ) );

    if (!(args = calloc( 1, sizeof(*args) ))) return;
    args->IWebSocketClosedEventArgs_iface.lpVtbl = &closed_args_vtbl;
    args->ref = 1;
    args->code = code;
    WindowsCreateString( reason, wcslen( reason ), &args->reason );

    handlers = handlers_snapshot( ws, &ws->closed, &count );
    for (i = 0; i < count; i++)
    {
        ITypedEventHandler_IWebSocket_WebSocketClosedEventArgs *handler = (void *)handlers[i];
        ITypedEventHandler_IWebSocket_WebSocketClosedEventArgs_Invoke( handler, &ws->IWebSocket_iface,
                &args->IWebSocketClosedEventArgs_iface );
        IUnknown_Release( handlers[i] );
    }
    free( handlers );
    IWebSocketClosedEventArgs_Release( &args->IWebSocketClosedEventArgs_iface );
}

static DWORD WINAPI receive_thread( void *arg )
{
    struct websocket *ws = arg;
    WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
    UINT32 size = 0, capacity = 0x10000, max_size;
    MessageWebSocketReceiveMode mode;
    USHORT status = 1006;
    WCHAR reason[124] = L"";
    BYTE *buffer, *grown;
    DWORD read, err;

    SetThreadDescription( GetCurrentThread(), L"wine_websocket_receive" );

    if (!(buffer = malloc( capacity ))) goto done;
    for (;;)
    {
        if (size == capacity)
        {
            if (!(grown = realloc( buffer, capacity * 2 ))) break;
            buffer = grown;
            capacity *= 2;
        }
        if ((err = WinHttpWebSocketReceive( ws->socket, buffer + size, capacity - size, &read, &type )))
        {
            WARN( "Receive failed, error %lu.\n", err );
            break;
        }
        size += read;

        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE)
        {
            char reason_utf8[123];
            DWORD reason_size = 0;

            if (!WinHttpWebSocketQueryCloseStatus( ws->socket, &status, reason_utf8, sizeof(reason_utf8), &reason_size ))
                reason[MultiByteToWideChar( CP_UTF8, 0, reason_utf8, reason_size, reason, ARRAY_SIZE(reason) - 1 )] = 0;
            TRACE( "Closed by the server, status %u.\n", status );
            break;
        }

        mode = ws->control->receive_mode;
        max_size = ws->control->max_message_size;
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE)
        {
            raise_received( ws, type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ? SocketMessageType_Utf8
                    : SocketMessageType_Binary, TRUE, buffer, size );
            size = 0;
        }
        else if (mode == MessageWebSocketReceiveMode_PartialMessage)
        {
            raise_received( ws, type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE ? SocketMessageType_Utf8
                    : SocketMessageType_Binary, FALSE, buffer, size );
            size = 0;
        }
        else if (size > max_size)
        {
            WARN( "Message larger than %u bytes, closing.\n", max_size );
            WinHttpWebSocketShutdown( ws->socket, 1009, NULL, 0 );
            status = 1009;
            break;
        }
    }
    free( buffer );

done:
    EnterCriticalSection( &ws->cs );
    ws->state = SOCKET_CLOSED;
    LeaveCriticalSection( &ws->cs );
    raise_closed( ws, status, reason );
    /* The thread kept the socket alive while it received. */
    IMessageWebSocket_Release( &ws->IMessageWebSocket_iface );
    return 0;
}

/* Connecting */

static HRESULT uri_part( IUriRuntimeClass *uri, HRESULT (*get)(IUriRuntimeClass *, HSTRING *), WCHAR **out )
{
    const WCHAR *str;
    HSTRING value;
    UINT32 length;
    HRESULT hr;

    *out = NULL;
    if (FAILED(hr = get( uri, &value ))) return hr;
    str = WindowsGetStringRawBuffer( value, &length );
    if ((*out = malloc( (length + 1) * sizeof(WCHAR) )))
    {
        memcpy( *out, str, length * sizeof(WCHAR) );
        (*out)[length] = 0;
    }
    else hr = E_OUTOFMEMORY;
    WindowsDeleteString( value );
    return hr;
}

static HRESULT get_scheme( IUriRuntimeClass *uri, HSTRING *value ) { return IUriRuntimeClass_get_SchemeName( uri, value ); }
static HRESULT get_host( IUriRuntimeClass *uri, HSTRING *value ) { return IUriRuntimeClass_get_Host( uri, value ); }
static HRESULT get_path( IUriRuntimeClass *uri, HSTRING *value ) { return IUriRuntimeClass_get_Path( uri, value ); }
static HRESULT get_query( IUriRuntimeClass *uri, HSTRING *value ) { return IUriRuntimeClass_get_Query( uri, value ); }

static HRESULT add_request_headers( struct websocket *ws, HINTERNET request )
{
    UINT32 i, count = 0, length;
    WCHAR *line, *protocols = NULL;
    const WCHAR *str;
    HSTRING value;
    HRESULT hr = S_OK;

    for (i = 0; i < ws->header_count && SUCCEEDED(hr); i++)
    {
        if (!(line = malloc( (wcslen( ws->headers[i].name ) + wcslen( ws->headers[i].value ) + 3) * sizeof(WCHAR) )))
            return E_OUTOFMEMORY;
        swprintf( line, wcslen( ws->headers[i].name ) + wcslen( ws->headers[i].value ) + 3, L"%s: %s",
                ws->headers[i].name, ws->headers[i].value );
        if (!WinHttpAddRequestHeaders( request, line, -1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE ))
            hr = HRESULT_FROM_WIN32( GetLastError() );
        free( line );
    }

    IVector_HSTRING_get_Size( ws->control->protocols, &count );
    for (i = 0; i < count && SUCCEEDED(hr); i++)
    {
        if (FAILED(hr = IVector_HSTRING_GetAt( ws->control->protocols, i, &value ))) break;
        str = WindowsGetStringRawBuffer( value, &length );
        if ((line = realloc( protocols, ((protocols ? wcslen( protocols ) : 0) + length + 32) * sizeof(WCHAR) )))
        {
            if (!protocols) wcscpy( line, L"Sec-WebSocket-Protocol: " );
            else wcscat( line, L", " );
            protocols = line;
            wcsncat( protocols, str, length );
        }
        else hr = E_OUTOFMEMORY;
        WindowsDeleteString( value );
    }
    if (SUCCEEDED(hr) && protocols && !WinHttpAddRequestHeaders( request, protocols, -1, WINHTTP_ADDREQ_FLAG_ADD ))
        hr = HRESULT_FROM_WIN32( GetLastError() );
    free( protocols );
    return hr;
}

/* HTTP statuses become HRESULTs as WinRT gives them, HTTP_E_STATUS_*. */
static HRESULT hresult_from_status( DWORD status )
{
    return MAKE_HRESULT( SEVERITY_ERROR, 0x19, status );
}

static HRESULT websocket_connect( struct websocket *ws, IUriRuntimeClass *uri )
{
    WCHAR *scheme = NULL, *host = NULL, *path = NULL, *query = NULL, *object = NULL, *protocol;
    DWORD status = 0, size = sizeof(status);
    HINTERNET request = NULL;
    INT32 port = 0;
    BOOL secure;
    HRESULT hr;

    if (FAILED(hr = uri_part( uri, get_scheme, &scheme )) || FAILED(hr = uri_part( uri, get_host, &host ))
            || FAILED(hr = uri_part( uri, get_path, &path )) || FAILED(hr = uri_part( uri, get_query, &query )))
        goto done;
    IUriRuntimeClass_get_Port( uri, &port );
    secure = !wcsicmp( scheme, L"wss" ) || !wcsicmp( scheme, L"https" );
    if (!secure && wcsicmp( scheme, L"ws" ) && wcsicmp( scheme, L"http" ))
    {
        WARN( "Unsupported scheme %s.\n", debugstr_w( scheme ) );
        hr = E_INVALIDARG;
        goto done;
    }
    if (!port) port = secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    if (!(object = malloc( (wcslen( path ) + wcslen( query ) + 2) * sizeof(WCHAR) )))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    wcscpy( object, *path ? path : L"/" );
    wcscat( object, query );
    TRACE( "Connecting to %s:%d%s, secure %d.\n", debugstr_w( host ), port, debugstr_w( object ), secure );

    if (!(ws->session = WinHttpOpen( L"Windows.Networking.Sockets.MessageWebSocket",
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0 ))
            || !(ws->connection = WinHttpConnect( ws->session, host, port, 0 ))
            || !(request = WinHttpOpenRequest( ws->connection, L"GET", object, NULL, WINHTTP_NO_REFERER,
                    WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0 ))
            || !WinHttpSetOption( request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0 ))
    {
        hr = HRESULT_FROM_WIN32( GetLastError() );
        goto done;
    }
    EnterCriticalSection( &ws->cs );
    hr = add_request_headers( ws, request );
    LeaveCriticalSection( &ws->cs );
    if (FAILED(hr)) goto done;

    if (!WinHttpSendRequest( request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0 )
            || !WinHttpReceiveResponse( request, NULL ))
    {
        hr = HRESULT_FROM_WIN32( GetLastError() );
        WARN( "Request failed, hr %#lx.\n", hr );
        goto done;
    }
    WinHttpQueryHeaders( request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &size, NULL );
    if (status != HTTP_STATUS_SWITCH_PROTOCOLS)
    {
        WARN( "The server answered %lu.\n", status );
        hr = hresult_from_status( status );
        goto done;
    }

    size = 0;
    WinHttpQueryHeaders( request, WINHTTP_QUERY_CUSTOM, L"Sec-WebSocket-Protocol", NULL, &size, NULL );
    if (size && (protocol = malloc( size )))
    {
        if (WinHttpQueryHeaders( request, WINHTTP_QUERY_CUSTOM, L"Sec-WebSocket-Protocol", protocol, &size, NULL ))
        {
            EnterCriticalSection( &ws->cs );
            WindowsDeleteString( ws->protocol );
            WindowsCreateString( protocol, size / sizeof(WCHAR), &ws->protocol );
            LeaveCriticalSection( &ws->cs );
        }
        free( protocol );
    }

    if (!(ws->socket = WinHttpWebSocketCompleteUpgrade( request, 0 )))
    {
        hr = HRESULT_FROM_WIN32( GetLastError() );
        goto done;
    }

    EnterCriticalSection( &ws->cs );
    ws->state = SOCKET_OPEN;
    IMessageWebSocket_AddRef( &ws->IMessageWebSocket_iface );
    if (!(ws->thread = CreateThread( NULL, 0, receive_thread, ws, 0, NULL )))
    {
        hr = HRESULT_FROM_WIN32( GetLastError() );
        ws->state = SOCKET_CLOSED;
        IMessageWebSocket_Release( &ws->IMessageWebSocket_iface );
    }
    LeaveCriticalSection( &ws->cs );
    TRACE( "Connected, hr %#lx.\n", hr );

done:
    if (request) WinHttpCloseHandle( request );
    if (FAILED(hr))
    {
        EnterCriticalSection( &ws->cs );
        if (ws->state == SOCKET_CONNECTING) ws->state = SOCKET_NEW;
        LeaveCriticalSection( &ws->cs );
    }
    free( scheme );
    free( host );
    free( path );
    free( query );
    free( object );
    return hr;
}

static HRESULT connect_async( IUnknown *invoker, IUnknown *param, PROPVARIANT *result, BOOL called_async )
{
    struct websocket *ws = impl_from_IMessageWebSocket( (IMessageWebSocket *)invoker );
    IUriRuntimeClass *uri;
    HRESULT hr;

    if (!called_async) return STATUS_PENDING;
    if (FAILED(hr = IUnknown_QueryInterface( param, &IID_IUriRuntimeClass, (void **)&uri ))) return hr;
    hr = websocket_connect( ws, uri );
    IUriRuntimeClass_Release( uri );
    return hr;
}

/* Sending */

static HRESULT websocket_send( struct websocket *ws, IBuffer *buffer, BOOL final, UINT32 *sent )
{
    WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
    IBufferByteAccess *access;
    UINT32 length = 0;
    BYTE *data;
    DWORD err;
    HRESULT hr;

    *sent = 0;
    if (FAILED(hr = IBuffer_get_Length( buffer, &length ))) return hr;
    if (FAILED(hr = IBuffer_QueryInterface( buffer, &IID_IBufferByteAccess, (void **)&access ))) return hr;
    if (FAILED(hr = IBufferByteAccess_Buffer( access, &data )))
    {
        IBufferByteAccess_Release( access );
        return hr;
    }

    if (ws->control->message_type == SocketMessageType_Utf8)
        type = final ? WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE : WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE;
    else
        type = final ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE : WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE;

    EnterCriticalSection( &ws->send_cs );
    if (!ws->socket || ws->state != SOCKET_OPEN) hr = RO_E_CLOSED;
    else if ((err = WinHttpWebSocketSend( ws->socket, type, data, length )))
    {
        WARN( "Send failed, error %lu.\n", err );
        hr = HRESULT_FROM_WIN32( err );
    }
    else *sent = length;
    LeaveCriticalSection( &ws->send_cs );

    IBufferByteAccess_Release( access );
    TRACE( "ws %p, %u bytes, final %d, hr %#lx.\n", ws, length, final, hr );
    return hr;
}

/* Sends are made when they are asked for, in order, not on the thread pool. */
static HRESULT send_async( IUnknown *invoker, IUnknown *param, PROPVARIANT *result, BOOL called_async, BOOL final )
{
    struct websocket *ws = impl_from_IMessageWebSocket( (IMessageWebSocket *)invoker );
    IBuffer *buffer;
    UINT32 sent;
    HRESULT hr;

    if (FAILED(hr = IUnknown_QueryInterface( param, &IID_IBuffer, (void **)&buffer ))) return hr;
    hr = websocket_send( ws, buffer, final, &sent );
    IBuffer_Release( buffer );
    result->vt = VT_UI4;
    result->ulVal = sent;
    return hr;
}

static HRESULT send_final_async( IUnknown *invoker, IUnknown *param, PROPVARIANT *result, BOOL called_async )
{
    return send_async( invoker, param, result, called_async, TRUE );
}

static HRESULT send_nonfinal_async( IUnknown *invoker, IUnknown *param, PROPVARIANT *result, BOOL called_async )
{
    return send_async( invoker, param, result, called_async, FALSE );
}

static HRESULT flush_async( IUnknown *invoker, IUnknown *param, PROPVARIANT *result, BOOL called_async )
{
    result->vt = VT_BOOL;
    result->boolVal = VARIANT_TRUE;
    return S_OK;
}

/* The output stream: each write is a message. */

struct output_stream
{
    IOutputStream IOutputStream_iface;
    IClosable IClosable_iface;
    LONG ref;
    struct websocket *websocket;
};

static inline struct output_stream *impl_from_IOutputStream( IOutputStream *iface )
{
    return CONTAINING_RECORD( iface, struct output_stream, IOutputStream_iface );
}

static HRESULT WINAPI output_stream_QueryInterface( IOutputStream *iface, REFIID iid, void **out )
{
    struct output_stream *impl = impl_from_IOutputStream( iface );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IOutputStream ))
        *out = &impl->IOutputStream_iface;
    else if (IsEqualGUID( iid, &IID_IClosable ))
        *out = &impl->IClosable_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IInspectable_AddRef( (IInspectable *)*out );
    return S_OK;
}

static ULONG WINAPI output_stream_AddRef( IOutputStream *iface )
{
    return InterlockedIncrement( &impl_from_IOutputStream( iface )->ref );
}

static ULONG WINAPI output_stream_Release( IOutputStream *iface )
{
    struct output_stream *impl = impl_from_IOutputStream( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        IMessageWebSocket_Release( &impl->websocket->IMessageWebSocket_iface );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI output_stream_GetIids( IOutputStream *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI output_stream_GetRuntimeClassName( IOutputStream *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Storage.Streams.IOutputStream";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI output_stream_GetTrustLevel( IOutputStream *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI output_stream_WriteAsync( IOutputStream *iface, IBuffer *buffer,
        IAsyncOperationWithProgress_UINT32_UINT32 **operation )
{
    struct output_stream *impl = impl_from_IOutputStream( iface );

    TRACE( "iface %p, buffer %p, operation %p.\n", iface, buffer, operation );

    if (!buffer) return E_POINTER;
    return async_operation_uint32_uint32_create( (IUnknown *)&impl->websocket->IMessageWebSocket_iface,
            (IUnknown *)buffer, send_final_async, operation );
}

static HRESULT WINAPI output_stream_FlushAsync( IOutputStream *iface, IAsyncOperation_boolean **operation )
{
    TRACE( "iface %p, operation %p.\n", iface, operation );
    return async_operation_boolean_create( NULL, NULL, flush_async, operation );
}

static const struct IOutputStreamVtbl output_stream_vtbl =
{
    output_stream_QueryInterface,
    output_stream_AddRef,
    output_stream_Release,
    output_stream_GetIids,
    output_stream_GetRuntimeClassName,
    output_stream_GetTrustLevel,
    output_stream_WriteAsync,
    output_stream_FlushAsync,
};

DEFINE_IINSPECTABLE_( output_closable, IClosable, struct output_stream, output_stream_from_IClosable, IClosable_iface, &impl->IOutputStream_iface )

static HRESULT WINAPI output_closable_Close( IClosable *iface )
{
    TRACE( "iface %p.\n", iface );
    return S_OK;
}

static const struct IClosableVtbl output_closable_vtbl =
{
    output_closable_QueryInterface,
    output_closable_AddRef,
    output_closable_Release,
    output_closable_GetIids,
    output_closable_GetRuntimeClassName,
    output_closable_GetTrustLevel,
    output_closable_Close,
};

/* MessageWebSocket */

static HRESULT WINAPI websocket_QueryInterface( IMessageWebSocket *iface, REFIID iid, void **out )
{
    struct websocket *impl = impl_from_IMessageWebSocket( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IMessageWebSocket ))
        *out = &impl->IMessageWebSocket_iface;
    else if (IsEqualGUID( iid, &IID_IMessageWebSocket2 ))
        *out = &impl->IMessageWebSocket2_iface;
    else if (IsEqualGUID( iid, &IID_IMessageWebSocket3 ))
        *out = &impl->IMessageWebSocket3_iface;
    else if (IsEqualGUID( iid, &IID_IWebSocket ))
        *out = &impl->IWebSocket_iface;
    else if (IsEqualGUID( iid, &IID_IClosable ))
        *out = &impl->IClosable_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IInspectable_AddRef( (IInspectable *)*out );
    return S_OK;
}

static ULONG WINAPI websocket_AddRef( IMessageWebSocket *iface )
{
    struct websocket *impl = impl_from_IMessageWebSocket( iface );
    ULONG ref = InterlockedIncrement( &impl->ref );
    TRACE( "iface %p, ref %lu.\n", iface, ref );
    return ref;
}

static ULONG WINAPI websocket_Release( IMessageWebSocket *iface )
{
    struct websocket *impl = impl_from_IMessageWebSocket( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );
    UINT32 i;

    TRACE( "iface %p, ref %lu.\n", iface, ref );

    if (!ref)
    {
        /* The receive thread holds a reference until it is done. */
        if (impl->thread) CloseHandle( impl->thread );
        if (impl->socket) WinHttpCloseHandle( impl->socket );
        if (impl->connection) WinHttpCloseHandle( impl->connection );
        if (impl->session) WinHttpCloseHandle( impl->session );
        handlers_clear( &impl->received );
        handlers_clear( &impl->closed );
        for (i = 0; i < impl->header_count; i++)
        {
            free( impl->headers[i].name );
            free( impl->headers[i].value );
        }
        free( impl->headers );
        WindowsDeleteString( impl->protocol );
        IMessageWebSocketControl_Release( &impl->control->IMessageWebSocketControl_iface );
        impl->cs.DebugInfo->Spare[0] = 0;
        DeleteCriticalSection( &impl->cs );
        impl->send_cs.DebugInfo->Spare[0] = 0;
        DeleteCriticalSection( &impl->send_cs );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI websocket_GetIids( IMessageWebSocket *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI websocket_GetRuntimeClassName( IMessageWebSocket *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Networking.Sockets.MessageWebSocket";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI websocket_GetTrustLevel( IMessageWebSocket *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI websocket_get_Control( IMessageWebSocket *iface, IMessageWebSocketControl **value )
{
    struct websocket *impl = impl_from_IMessageWebSocket( iface );

    TRACE( "iface %p, value %p.\n", iface, value );
    IMessageWebSocketControl_AddRef( (*value = &impl->control->IMessageWebSocketControl_iface) );
    return S_OK;
}

static HRESULT WINAPI websocket_get_Information( IMessageWebSocket *iface, IWebSocketInformation **value )
{
    struct websocket *impl = impl_from_IMessageWebSocket( iface );
    struct information *info;

    TRACE( "iface %p, value %p.\n", iface, value );

    if (!(info = calloc( 1, sizeof(*info) ))) return E_OUTOFMEMORY;
    info->IWebSocketInformation_iface.lpVtbl = &information_vtbl;
    info->IWebSocketInformation2_iface.lpVtbl = &information2_vtbl;
    info->ref = 1;
    IMessageWebSocket_AddRef( (IMessageWebSocket *)(info->websocket = impl) );
    *value = &info->IWebSocketInformation_iface;
    return S_OK;
}

static HRESULT WINAPI websocket_add_MessageReceived( IMessageWebSocket *iface,
        ITypedEventHandler_MessageWebSocket_MessageWebSocketMessageReceivedEventArgs *handler,
        EventRegistrationToken *token )
{
    struct websocket *impl = impl_from_IMessageWebSocket( iface );
    TRACE( "iface %p, handler %p, token %p.\n", iface, handler, token );
    return handlers_add( impl, &impl->received, (IUnknown *)handler, token );
}

static HRESULT WINAPI websocket_remove_MessageReceived( IMessageWebSocket *iface, EventRegistrationToken token )
{
    struct websocket *impl = impl_from_IMessageWebSocket( iface );
    TRACE( "iface %p, token %#I64x.\n", iface, token.value );
    return handlers_remove( impl, &impl->received, token );
}

static const struct IMessageWebSocketVtbl websocket_vtbl =
{
    websocket_QueryInterface,
    websocket_AddRef,
    websocket_Release,
    websocket_GetIids,
    websocket_GetRuntimeClassName,
    websocket_GetTrustLevel,
    websocket_get_Control,
    websocket_get_Information,
    websocket_add_MessageReceived,
    websocket_remove_MessageReceived,
};

DEFINE_IINSPECTABLE( websocket2, IMessageWebSocket2, struct websocket, IMessageWebSocket_iface )

static HRESULT WINAPI websocket2_add_ServerCustomValidationRequested( IMessageWebSocket2 *iface,
        ITypedEventHandler_MessageWebSocket_IInspectable *handler, EventRegistrationToken *token )
{
    FIXME( "iface %p, handler %p, token %p stub!\n", iface, handler, token );
    token->value = 0;
    return S_OK;
}

static HRESULT WINAPI websocket2_remove_ServerCustomValidationRequested( IMessageWebSocket2 *iface,
        EventRegistrationToken token )
{
    FIXME( "iface %p stub!\n", iface );
    return S_OK;
}

static const struct IMessageWebSocket2Vtbl websocket2_vtbl =
{
    websocket2_QueryInterface,
    websocket2_AddRef,
    websocket2_Release,
    websocket2_GetIids,
    websocket2_GetRuntimeClassName,
    websocket2_GetTrustLevel,
    websocket2_add_ServerCustomValidationRequested,
    websocket2_remove_ServerCustomValidationRequested,
};

DEFINE_IINSPECTABLE( websocket3, IMessageWebSocket3, struct websocket, IMessageWebSocket_iface )

static HRESULT WINAPI websocket3_SendNonfinalFrameAsync( IMessageWebSocket3 *iface, IBuffer *data,
        IAsyncOperationWithProgress_UINT32_UINT32 **operation )
{
    struct websocket *impl = impl_from_IMessageWebSocket3( iface );
    TRACE( "iface %p, data %p, operation %p.\n", iface, data, operation );
    if (!data) return E_POINTER;
    return async_operation_uint32_uint32_create( (IUnknown *)&impl->IMessageWebSocket_iface, (IUnknown *)data,
            send_nonfinal_async, operation );
}

static HRESULT WINAPI websocket3_SendFinalFrameAsync( IMessageWebSocket3 *iface, IBuffer *data,
        IAsyncOperationWithProgress_UINT32_UINT32 **operation )
{
    struct websocket *impl = impl_from_IMessageWebSocket3( iface );
    TRACE( "iface %p, data %p, operation %p.\n", iface, data, operation );
    if (!data) return E_POINTER;
    return async_operation_uint32_uint32_create( (IUnknown *)&impl->IMessageWebSocket_iface, (IUnknown *)data,
            send_final_async, operation );
}

static const struct IMessageWebSocket3Vtbl websocket3_vtbl =
{
    websocket3_QueryInterface,
    websocket3_AddRef,
    websocket3_Release,
    websocket3_GetIids,
    websocket3_GetRuntimeClassName,
    websocket3_GetTrustLevel,
    websocket3_SendNonfinalFrameAsync,
    websocket3_SendFinalFrameAsync,
};

DEFINE_IINSPECTABLE( iwebsocket, IWebSocket, struct websocket, IMessageWebSocket_iface )

static HRESULT WINAPI iwebsocket_get_OutputStream( IWebSocket *iface, IOutputStream **value )
{
    struct websocket *impl = impl_from_IWebSocket( iface );
    struct output_stream *stream;

    TRACE( "iface %p, value %p.\n", iface, value );

    if (!(stream = calloc( 1, sizeof(*stream) ))) return E_OUTOFMEMORY;
    stream->IOutputStream_iface.lpVtbl = &output_stream_vtbl;
    stream->IClosable_iface.lpVtbl = &output_closable_vtbl;
    stream->ref = 1;
    IMessageWebSocket_AddRef( (IMessageWebSocket *)(stream->websocket = impl) );
    *value = &stream->IOutputStream_iface;
    return S_OK;
}

static HRESULT WINAPI iwebsocket_ConnectAsync( IWebSocket *iface, IUriRuntimeClass *uri, IAsyncAction **operation )
{
    struct websocket *impl = impl_from_IWebSocket( iface );
    HRESULT hr = S_OK;

    TRACE( "iface %p, uri %p, operation %p.\n", iface, uri, operation );

    if (!uri) return E_POINTER;
    EnterCriticalSection( &impl->cs );
    if (impl->state != SOCKET_NEW) hr = E_ILLEGAL_METHOD_CALL;
    else impl->state = SOCKET_CONNECTING;
    LeaveCriticalSection( &impl->cs );
    if (FAILED(hr)) return hr;
    return async_action_create( (IUnknown *)&impl->IMessageWebSocket_iface, (IUnknown *)uri, connect_async, operation );
}

static HRESULT WINAPI iwebsocket_SetRequestHeader( IWebSocket *iface, HSTRING name, HSTRING value )
{
    struct websocket *impl = impl_from_IWebSocket( iface );
    const WCHAR *name_str = WindowsGetStringRawBuffer( name, NULL );
    const WCHAR *value_str = WindowsGetStringRawBuffer( value, NULL );
    struct header *headers;
    HRESULT hr = S_OK;

    TRACE( "iface %p, name %s.\n", iface, debugstr_w( name_str ) );

    if (!*name_str) return E_INVALIDARG;
    EnterCriticalSection( &impl->cs );
    if (!(headers = realloc( impl->headers, (impl->header_count + 1) * sizeof(*headers) ))) hr = E_OUTOFMEMORY;
    else
    {
        impl->headers = headers;
        headers[impl->header_count].name = wcsdup( name_str );
        headers[impl->header_count].value = wcsdup( value_str );
        impl->header_count++;
    }
    LeaveCriticalSection( &impl->cs );
    return hr;
}

static HRESULT WINAPI iwebsocket_add_Closed( IWebSocket *iface,
        ITypedEventHandler_IWebSocket_WebSocketClosedEventArgs *handler, EventRegistrationToken *token )
{
    struct websocket *impl = impl_from_IWebSocket( iface );
    TRACE( "iface %p, handler %p, token %p.\n", iface, handler, token );
    return handlers_add( impl, &impl->closed, (IUnknown *)handler, token );
}

static HRESULT WINAPI iwebsocket_remove_Closed( IWebSocket *iface, EventRegistrationToken token )
{
    struct websocket *impl = impl_from_IWebSocket( iface );
    TRACE( "iface %p, token %#I64x.\n", iface, token.value );
    return handlers_remove( impl, &impl->closed, token );
}

/* The server answers with its own close frame, which ends the receive
 * thread and raises Closed. */
static HRESULT websocket_close( struct websocket *impl, UINT16 code, const WCHAR *reason )
{
    char reason_utf8[123];
    int length = 0;
    DWORD err;

    if (reason && *reason)
        length = WideCharToMultiByte( CP_UTF8, 0, reason, -1, reason_utf8, sizeof(reason_utf8), NULL, NULL ) - 1;
    if (length < 0) length = 0;

    EnterCriticalSection( &impl->send_cs );
    if (impl->socket && impl->state == SOCKET_OPEN
            && (err = WinHttpWebSocketShutdown( impl->socket, code, length ? reason_utf8 : NULL, length )))
        WARN( "Shutdown failed, error %lu.\n", err );
    LeaveCriticalSection( &impl->send_cs );
    return S_OK;
}

static HRESULT WINAPI iwebsocket_CloseWithStatus( IWebSocket *iface, UINT16 code, HSTRING reason )
{
    TRACE( "iface %p, code %u, reason %s.\n", iface, code, debugstr_hstring( reason ) );
    return websocket_close( impl_from_IWebSocket( iface ), code, WindowsGetStringRawBuffer( reason, NULL ) );
}

static const struct IWebSocketVtbl iwebsocket_vtbl =
{
    iwebsocket_QueryInterface,
    iwebsocket_AddRef,
    iwebsocket_Release,
    iwebsocket_GetIids,
    iwebsocket_GetRuntimeClassName,
    iwebsocket_GetTrustLevel,
    iwebsocket_get_OutputStream,
    iwebsocket_ConnectAsync,
    iwebsocket_SetRequestHeader,
    iwebsocket_add_Closed,
    iwebsocket_remove_Closed,
    iwebsocket_CloseWithStatus,
};

DEFINE_IINSPECTABLE( closable, IClosable, struct websocket, IMessageWebSocket_iface )

static HRESULT WINAPI closable_Close( IClosable *iface )
{
    TRACE( "iface %p.\n", iface );
    return websocket_close( impl_from_IClosable( iface ), 1000, NULL );
}

static const struct IClosableVtbl closable_vtbl =
{
    closable_QueryInterface,
    closable_AddRef,
    closable_Release,
    closable_GetIids,
    closable_GetRuntimeClassName,
    closable_GetTrustLevel,
    closable_Close,
};

HRESULT message_websocket_create( IInspectable **out )
{
    struct websocket *impl;
    HRESULT hr;

    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->IMessageWebSocket_iface.lpVtbl = &websocket_vtbl;
    impl->IMessageWebSocket2_iface.lpVtbl = &websocket2_vtbl;
    impl->IMessageWebSocket3_iface.lpVtbl = &websocket3_vtbl;
    impl->IWebSocket_iface.lpVtbl = &iwebsocket_vtbl;
    impl->IClosable_iface.lpVtbl = &closable_vtbl;
    impl->ref = 1;
    if (FAILED(hr = control_create( &impl->control )))
    {
        free( impl );
        return hr;
    }
    InitializeCriticalSectionEx( &impl->cs, 0, RTL_CRITICAL_SECTION_FLAG_FORCE_DEBUG_INFO );
    impl->cs.DebugInfo->Spare[0] = (DWORD_PTR)(__FILE__ ": websocket.cs");
    InitializeCriticalSectionEx( &impl->send_cs, 0, RTL_CRITICAL_SECTION_FLAG_FORCE_DEBUG_INFO );
    impl->send_cs.DebugInfo->Spare[0] = (DWORD_PTR)(__FILE__ ": websocket.send_cs");

    TRACE( "Created MessageWebSocket %p.\n", impl );
    *out = (IInspectable *)&impl->IMessageWebSocket_iface;
    return S_OK;
}
