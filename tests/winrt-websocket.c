/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Windows.Networking.Sockets.MessageWebSocket, as PowerPoint's Presenter Coach
 * uses it: connect with a request header, send text through a DataWriter on
 * the output stream, read the answer through the message's DataReader, send a
 * binary frame, close and get Closed. The class was a stub, so Coach never
 * connected.
 *
 * usage: winrt-websocket.exe ws://127.0.0.1:PORT/path
 * against tests/websocket-echo.py PORT.
 *
 * Build: winegcc -b x86_64-windows -mconsole -I$BD/include -I wine/include
 *        -o winrt-websocket.exe winrt-websocket.c -lcombase -luuid */
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <roapi.h>
#include <winstring.h>
#define WIDL_using_Windows_Foundation
#define WIDL_using_Windows_Foundation_Collections
#include "windows.foundation.h"
#define WIDL_using_Windows_Storage_Streams
#include "windows.storage.streams.h"
#define WIDL_using_Windows_Networking_Sockets
#include "windows.networking.sockets.h"
#include "robuffer.h"
#include <stdio.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static int failures;

static void check( const char *what, BOOL ok, HRESULT hr )
{
    printf( "%s %s (hr %#lx)\n", ok ? "PASS" : "FAIL", what, hr );
    if (!ok) failures++;
}

static HSTRING hstring( const WCHAR *str )
{
    HSTRING value;
    WindowsCreateString( str, wcslen( str ), &value );
    return value;
}

static HRESULT activation_factory( const WCHAR *name, REFIID iid, void **out )
{
    HSTRING class_name = hstring( name );
    HRESULT hr = RoGetActivationFactory( class_name, iid, out );
    WindowsDeleteString( class_name );
    return hr;
}

static AsyncStatus wait_async( IUnknown *operation )
{
    AsyncStatus status = Started;
    IAsyncInfo *info;
    int i;

    if (FAILED(IUnknown_QueryInterface( operation, &IID_IAsyncInfo, (void **)&info ))) return Error;
    for (i = 0; i < 1000 && status == Started; i++)
    {
        IAsyncInfo_get_Status( info, &status );
        if (status == Started) Sleep( 10 );
    }
    IAsyncInfo_Release( info );
    return status;
}

/* Event handlers */

static HANDLE message_event, closed_event;
static WCHAR received_text[256];
static BYTE received_bytes[16];
static UINT32 received_size;
static SocketMessageType received_type;
static UINT16 closed_code;

struct handler
{
    IUnknown IUnknown_iface;
    const GUID *iid;
};

static HRESULT WINAPI handler_QueryInterface( IUnknown *iface, REFIID iid, void **out )
{
    struct handler *impl = CONTAINING_RECORD( iface, struct handler, IUnknown_iface );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, impl->iid ))
    {
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI handler_AddRef( IUnknown *iface ) { return 2; }
static ULONG WINAPI handler_Release( IUnknown *iface ) { return 1; }

static HRESULT WINAPI received_Invoke( IUnknown *iface, IMessageWebSocket *sender,
        IMessageWebSocketMessageReceivedEventArgs *args )
{
    IDataReader *reader;
    HSTRING text;
    UINT32 length;

    IMessageWebSocketMessageReceivedEventArgs_get_MessageType( args, &received_type );
    if (SUCCEEDED(IMessageWebSocketMessageReceivedEventArgs_GetDataReader( args, &reader )))
    {
        IDataReader_get_UnconsumedBufferLength( reader, &length );
        received_size = length;
        if (received_type == SocketMessageType_Utf8 && SUCCEEDED(IDataReader_ReadString( reader, length, &text )))
        {
            lstrcpynW( received_text, WindowsGetStringRawBuffer( text, NULL ), ARRAY_SIZE(received_text) );
            WindowsDeleteString( text );
        }
        else if (received_type == SocketMessageType_Binary)
            IDataReader_ReadBytes( reader, min( length, sizeof(received_bytes) ), received_bytes );
        IDataReader_Release( reader );
    }
    SetEvent( message_event );
    return S_OK;
}

static HRESULT WINAPI closed_Invoke( IUnknown *iface, IWebSocket *sender, IWebSocketClosedEventArgs *args )
{
    IWebSocketClosedEventArgs_get_Code( args, &closed_code );
    SetEvent( closed_event );
    return S_OK;
}

static const struct
{
    IUnknownVtbl unknown;
    void *invoke;
}
received_vtbl = {{handler_QueryInterface, handler_AddRef, handler_Release}, received_Invoke},
closed_vtbl = {{handler_QueryInterface, handler_AddRef, handler_Release}, closed_Invoke};

static struct handler received_handler = {{(IUnknownVtbl *)&received_vtbl},
        &IID_ITypedEventHandler_MessageWebSocket_MessageWebSocketMessageReceivedEventArgs};
static struct handler closed_handler = {{(IUnknownVtbl *)&closed_vtbl},
        &IID_ITypedEventHandler_IWebSocket_WebSocketClosedEventArgs};

static HRESULT send_binary( IMessageWebSocket3 *socket3, const BYTE *data, UINT32 size )
{
    IAsyncOperationWithProgress_UINT32_UINT32 *operation;
    IBufferByteAccess *access;
    IBufferFactory *factory;
    IBuffer *buffer;
    BYTE *bytes;
    HRESULT hr;

    if (FAILED(hr = activation_factory( L"Windows.Storage.Streams.Buffer", &IID_IBufferFactory, (void **)&factory )))
        return hr;
    hr = IBufferFactory_Create( factory, size, &buffer );
    IBufferFactory_Release( factory );
    if (FAILED(hr)) return hr;
    IBuffer_QueryInterface( buffer, &IID_IBufferByteAccess, (void **)&access );
    IBufferByteAccess_Buffer( access, &bytes );
    memcpy( bytes, data, size );
    IBufferByteAccess_Release( access );
    IBuffer_put_Length( buffer, size );
    if (SUCCEEDED(hr = IMessageWebSocket3_SendFinalFrameAsync( socket3, buffer, &operation )))
    {
        if (wait_async( (IUnknown *)operation ) != Completed) hr = E_FAIL;
        IAsyncOperationWithProgress_UINT32_UINT32_Release( operation );
    }
    IBuffer_Release( buffer );
    return hr;
}

int main( int argc, char **argv )
{
    static const BYTE binary[] = {1, 2, 3, 4, 5};
    IMessageWebSocketControl *control;
    IDataWriterFactory *writer_factory;
    IUriRuntimeClassFactory *uri_factory;
    EventRegistrationToken token;
    IAsyncOperation_UINT32 *store;
    IMessageWebSocket3 *socket3;
    IMessageWebSocket *socket;
    IUriRuntimeClass *uri;
    IOutputStream *output;
    IInspectable *object;
    IDataWriter *writer;
    IWebSocket *websocket;
    IAsyncAction *connect;
    IClosable *closable;
    WCHAR url[256];
    HSTRING class_name, str, name, value;
    UINT32 count;
    HRESULT hr;

    if (argc != 2) return 2;
    setvbuf( stdout, NULL, _IONBF, 0 );
    MultiByteToWideChar( CP_ACP, 0, argv[1], -1, url, ARRAY_SIZE(url) );
    RoInitialize( RO_INIT_MULTITHREADED );
    message_event = CreateEventW( NULL, FALSE, FALSE, NULL );
    closed_event = CreateEventW( NULL, FALSE, FALSE, NULL );

    class_name = hstring( L"Windows.Networking.Sockets.MessageWebSocket" );
    hr = RoActivateInstance( class_name, &object );
    WindowsDeleteString( class_name );
    check( "MessageWebSocket activates", SUCCEEDED(hr), hr );
    if (FAILED(hr)) return 1;
    IInspectable_QueryInterface( object, &IID_IMessageWebSocket, (void **)&socket );
    IInspectable_QueryInterface( object, &IID_IWebSocket, (void **)&websocket );
    IInspectable_QueryInterface( object, &IID_IMessageWebSocket3, (void **)&socket3 );
    IInspectable_Release( object );

    hr = IMessageWebSocket_get_Control( socket, &control );
    check( "Control", SUCCEEDED(hr), hr );
    hr = IMessageWebSocketControl_put_MessageType( control, SocketMessageType_Utf8 );
    check( "MessageType = Utf8", SUCCEEDED(hr), hr );
    hr = IMessageWebSocket_add_MessageReceived( socket, (void *)&received_handler, &token );
    check( "MessageReceived handler", SUCCEEDED(hr), hr );
    hr = IWebSocket_add_Closed( websocket, (void *)&closed_handler, &token );
    check( "Closed handler", SUCCEEDED(hr), hr );
    name = hstring( L"X-Test" );
    value = hstring( L"present" );
    hr = IWebSocket_SetRequestHeader( websocket, name, value );
    check( "SetRequestHeader", SUCCEEDED(hr), hr );

    activation_factory( L"Windows.Foundation.Uri", &IID_IUriRuntimeClassFactory, (void **)&uri_factory );
    str = hstring( url );
    hr = IUriRuntimeClassFactory_CreateUri( uri_factory, str, &uri );
    check( "Uri", SUCCEEDED(hr), hr );
    hr = IWebSocket_ConnectAsync( websocket, uri, &connect );
    check( "ConnectAsync starts", SUCCEEDED(hr), hr );
    if (FAILED(hr)) return 1;
    check( "ConnectAsync completes", wait_async( (IUnknown *)connect ) == Completed, S_OK );
    hr = IAsyncAction_GetResults( connect );
    check( "connected", SUCCEEDED(hr), hr );
    if (FAILED(hr)) return 1;

    /* Text through a DataWriter, as Office does. */
    IWebSocket_get_OutputStream( websocket, &output );
    activation_factory( L"Windows.Storage.Streams.DataWriter", &IID_IDataWriterFactory, (void **)&writer_factory );
    hr = IDataWriterFactory_CreateDataWriter( writer_factory, output, &writer );
    check( "DataWriter on the output stream", SUCCEEDED(hr), hr );
    str = hstring( L"hello" );
    IDataWriter_WriteString( writer, str, &count );
    hr = IDataWriter_StoreAsync( writer, &store );
    check( "StoreAsync", SUCCEEDED(hr) && wait_async( (IUnknown *)store ) == Completed, hr );
    check( "the answer arrives", WaitForSingleObject( message_event, 5000 ) == WAIT_OBJECT_0, S_OK );
    printf( "  received \"%ls\"\n", received_text );
    check( "it is the echo, and the header reached the server",
            received_type == SocketMessageType_Utf8 && !wcscmp( received_text, L"echo: hello header=present" ), S_OK );

    /* A binary frame through IMessageWebSocket3. */
    IMessageWebSocketControl_put_MessageType( control, SocketMessageType_Binary );
    hr = send_binary( socket3, binary, sizeof(binary) );
    check( "SendFinalFrameAsync", SUCCEEDED(hr), hr );
    check( "the binary answer arrives", WaitForSingleObject( message_event, 5000 ) == WAIT_OBJECT_0, S_OK );
    check( "it is the bytes reversed", received_type == SocketMessageType_Binary && received_size == 5
            && received_bytes[0] == 5 && received_bytes[4] == 1, received_size );

    IWebSocket_QueryInterface( websocket, &IID_IClosable, (void **)&closable );
    hr = IClosable_Close( closable );
    check( "Close", SUCCEEDED(hr), hr );
    check( "Closed is raised", WaitForSingleObject( closed_event, 5000 ) == WAIT_OBJECT_0, closed_code );
    check( "with the normal status", closed_code == 1000, closed_code );

    IClosable_Release( closable );
    IDataWriter_Release( writer );
    IOutputStream_Release( output );
    IMessageWebSocketControl_Release( control );
    IMessageWebSocket3_Release( socket3 );
    IWebSocket_Release( websocket );
    IMessageWebSocket_Release( socket );
    puts( failures ? "winrt websocket: FAILED" : "winrt websocket: passed" );
    return failures ? 1 : 0;
}
