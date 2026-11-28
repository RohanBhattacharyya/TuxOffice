/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Windows.Media.Capture.MediaCapture, as PowerPoint's Presenter Coach uses it:
 * audio-only settings, InitializeAsync, a WAV profile with 16 kHz mono PCM, and
 * recording to a stream. The classes did not exist, so Coach said it was not
 * available.
 *
 * Run against the private PipeWire of tests/capture-fixture.sh, whose
 * microphone plays a tone. Prints PASS or FAIL lines.
 *
 * Build: winegcc -b x86_64-windows -mconsole -I$BD/include -I wine/include
 *        -o winrt-mediacapture.exe winrt-mediacapture.c -lcombase -luuid */
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <roapi.h>
#include <winstring.h>
#define WIDL_using_Windows_Foundation
#define WIDL_using_Windows_Foundation_Collections
#define WIDL_using_Windows_Storage_Streams
#define WIDL_using_Windows_Media_MediaProperties
#define WIDL_using_Windows_Media_Capture
#include "windows.foundation.h"
#include "windows.storage.streams.h"
#include "windows.media.mediaproperties.h"
#include "windows.media.capture.h"
#include "robuffer.h"
#include <stdio.h>
#include <stdlib.h>

static int failures;

static void check( const char *what, BOOL ok, HRESULT hr )
{
    printf( "%s %s (%#lx)\n", ok ? "PASS" : "FAIL", what, hr );
    if (!ok) failures++;
}

static HRESULT activate( const WCHAR *name, IInspectable **out )
{
    HSTRING class_name;
    HRESULT hr;

    WindowsCreateString( name, wcslen( name ), &class_name );
    hr = RoActivateInstance( class_name, out );
    WindowsDeleteString( class_name );
    return hr;
}

static HRESULT factory( const WCHAR *name, REFIID iid, void **out )
{
    HSTRING class_name;
    HRESULT hr;

    WindowsCreateString( name, wcslen( name ), &class_name );
    hr = RoGetActivationFactory( class_name, iid, out );
    WindowsDeleteString( class_name );
    return hr;
}

static HRESULT wait( IUnknown *operation )
{
    AsyncStatus status = Started;
    HRESULT hr = S_OK;
    IAsyncInfo *info;
    int i;

    if (FAILED(IUnknown_QueryInterface( operation, &IID_IAsyncInfo, (void **)&info ))) return E_NOINTERFACE;
    for (i = 0; i < 1000 && status == Started; i++)
    {
        IAsyncInfo_get_Status( info, &status );
        if (status == Started) Sleep( 10 );
    }
    if (status != Completed) IAsyncInfo_get_ErrorCode( info, &hr );
    if (status != Completed && SUCCEEDED(hr)) hr = E_FAIL;
    IAsyncInfo_Release( info );
    return hr;
}

int main( void )
{
    IMediaCaptureInitializationSettings *settings;
    IAudioEncodingPropertiesStatics *audio_statics;
    IMediaEncodingProfileStatics2 *profile_statics;
    IAsyncOperationWithProgress_IBuffer_UINT32 *read;
    IAudioEncodingProperties *audio;
    IMediaEncodingProfile *profile;
    IRandomAccessStream *stream;
    IBufferByteAccess *access;
    IBufferFactory *buffers;
    IInputStream *input;
    IMediaCapture *capture;
    IInspectable *object;
    IAsyncAction *action;
    IBuffer *buffer, *result;
    UINT64 size = 0;
    UINT32 length = 0, i;
    BYTE *bytes;
    int peak = 0;
    HRESULT hr;

    setvbuf( stdout, NULL, _IONBF, 0 );
    RoInitialize( RO_INIT_MULTITHREADED );

    hr = activate( L"Windows.Media.Capture.MediaCaptureInitializationSettings", &object );
    check( "MediaCaptureInitializationSettings activates", SUCCEEDED(hr), hr );
    if (FAILED(hr)) return 1;
    IInspectable_QueryInterface( object, &IID_IMediaCaptureInitializationSettings, (void **)&settings );
    IInspectable_Release( object );
    IMediaCaptureInitializationSettings_put_StreamingCaptureMode( settings, StreamingCaptureMode_Audio );

    hr = activate( L"Windows.Media.Capture.MediaCapture", &object );
    check( "MediaCapture activates", SUCCEEDED(hr), hr );
    if (FAILED(hr)) return 1;
    IInspectable_QueryInterface( object, &IID_IMediaCapture, (void **)&capture );
    IInspectable_Release( object );
    hr = IMediaCapture_InitializeWithSettingsAsync( capture, settings, &action );
    if (SUCCEEDED(hr)) hr = wait( (IUnknown *)action );
    check( "InitializeAsync finds the microphone", SUCCEEDED(hr), hr );
    if (FAILED(hr)) return 1;

    /* As PowerPoint: CreateWav, then 16 kHz mono 16-bit PCM. */
    factory( L"Windows.Media.MediaProperties.MediaEncodingProfile", &IID_IMediaEncodingProfileStatics2, (void **)&profile_statics );
    factory( L"Windows.Media.MediaProperties.AudioEncodingProperties", &IID_IAudioEncodingPropertiesStatics, (void **)&audio_statics );
    hr = IMediaEncodingProfileStatics2_CreateWav( profile_statics, AudioEncodingQuality_High, &profile );
    check( "CreateWav", SUCCEEDED(hr), hr );
    hr = IAudioEncodingPropertiesStatics_CreatePcm( audio_statics, 16000, 1, 16, &audio );
    check( "CreatePcm", SUCCEEDED(hr), hr );
    IMediaEncodingProfile_put_Audio( profile, audio );

    hr = activate( L"Windows.Storage.Streams.InMemoryRandomAccessStream", &object );
    check( "InMemoryRandomAccessStream", SUCCEEDED(hr), hr );
    IInspectable_QueryInterface( object, &IID_IRandomAccessStream, (void **)&stream );
    IInspectable_Release( object );

    hr = IMediaCapture_StartRecordToStreamAsync( capture, (IInspectable *)profile, stream, &action );
    if (SUCCEEDED(hr)) hr = wait( (IUnknown *)action );
    check( "StartRecordToStreamAsync", SUCCEEDED(hr), hr );
    if (FAILED(hr)) return 1;
    Sleep( 2000 );
    hr = IMediaCapture_StopRecordAsync( capture, &action );
    if (SUCCEEDED(hr)) hr = wait( (IUnknown *)action );
    check( "StopRecordAsync", SUCCEEDED(hr), hr );

    IRandomAccessStream_get_Size( stream, &size );
    printf( "  %I64u bytes\n", size );
    check( "about two seconds of 16 kHz mono 16-bit audio", size >= 44 + 16000 * 2 * 3 / 2 && size <= 44 + 16000 * 2 * 3, (HRESULT)size );

    /* Read it back: the header, then the tone. */
    IRandomAccessStream_Seek( stream, 0 );
    IRandomAccessStream_QueryInterface( stream, &IID_IInputStream, (void **)&input );
    factory( L"Windows.Storage.Streams.Buffer", &IID_IBufferFactory, (void **)&buffers );
    IBufferFactory_Create( buffers, 44 + 16000, &buffer );
    hr = IInputStream_ReadAsync( input, buffer, 44 + 16000, InputStreamOptions_None, &read );
    if (SUCCEEDED(hr)) hr = wait( (IUnknown *)read );
    if (SUCCEEDED(hr)) hr = IAsyncOperationWithProgress_IBuffer_UINT32_GetResults( read, &result );
    check( "the recording reads back", SUCCEEDED(hr), hr );
    if (FAILED(hr)) return 1;
    IBuffer_get_Length( result, &length );
    IBuffer_QueryInterface( result, &IID_IBufferByteAccess, (void **)&access );
    IBufferByteAccess_Buffer( access, &bytes );
    check( "it is a WAV file", length >= 44 && !memcmp( bytes, "RIFF", 4 ) && !memcmp( bytes + 8, "WAVEfmt ", 8 )
            && !memcmp( bytes + 36, "data", 4 ), length );
    check( "of 16 kHz mono 16-bit PCM", *(UINT16 *)(bytes + 20) == 1 && *(UINT16 *)(bytes + 22) == 1
            && *(UINT32 *)(bytes + 24) == 16000 && *(UINT16 *)(bytes + 34) == 16, *(UINT32 *)(bytes + 24) );
    check( "whose sizes were written when it stopped", *(UINT32 *)(bytes + 40) == size - 44
            && *(UINT32 *)(bytes + 4) == size - 8, *(UINT32 *)(bytes + 40) );
    for (i = 44 + 8000; i + 1 < length; i += 2) peak = max( peak, abs( *(INT16 *)(bytes + i) ) );
    check( "and it holds the tone", peak > 3000, peak );

    puts( failures ? "winrt mediacapture: FAILED" : "winrt mediacapture: passed" );
    return failures ? 1 : 0;
}
