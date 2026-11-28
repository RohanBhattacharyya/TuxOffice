/* Windows.Media.Capture.MediaCapture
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

/* Office's speech features (Presenter Coach, Dictate) capture the microphone
 * through MediaCapture: settings for audio only, InitializeAsync, then
 * recording. */

#include "private.h"
#include "initguid.h"
#include "mmdeviceapi.h"
#include "audioclient.h"
#include "mmsystem.h"
#include "mmreg.h"
#include "roapi.h"
#include "robuffer.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(media);

#define MF_E_NO_CAPTURE_DEVICES_AVAILABLE ((HRESULT)0xc00dabe0)

/* MediaCaptureInitializationSettings */

struct settings
{
    IMediaCaptureInitializationSettings IMediaCaptureInitializationSettings_iface;
    IMediaCaptureInitializationSettings2 IMediaCaptureInitializationSettings2_iface;
    IMediaCaptureInitializationSettings3 IMediaCaptureInitializationSettings3_iface;
    IMediaCaptureInitializationSettings4 IMediaCaptureInitializationSettings4_iface;
    IMediaCaptureInitializationSettings5 IMediaCaptureInitializationSettings5_iface;
    IMediaCaptureInitializationSettings6 IMediaCaptureInitializationSettings6_iface;
    LONG ref;

    HSTRING audio_device_id, video_device_id;
    StreamingCaptureMode mode;
    PhotoCaptureSource photo_source;
    MediaCategory category;
    INT32 audio_processing;
    MediaCaptureSharingMode sharing_mode;
    MediaCaptureMemoryPreference memory_preference;
    boolean shutter_sound;
};

static inline struct settings *impl_from_IMediaCaptureInitializationSettings( IMediaCaptureInitializationSettings *iface )
{
    return CONTAINING_RECORD( iface, struct settings, IMediaCaptureInitializationSettings_iface );
}

static HRESULT WINAPI settings_QueryInterface( IMediaCaptureInitializationSettings *iface, REFIID iid, void **out )
{
    struct settings *impl = impl_from_IMediaCaptureInitializationSettings( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IMediaCaptureInitializationSettings ))
        *out = &impl->IMediaCaptureInitializationSettings_iface;
    else if (IsEqualGUID( iid, &IID_IMediaCaptureInitializationSettings2 ))
        *out = &impl->IMediaCaptureInitializationSettings2_iface;
    else if (IsEqualGUID( iid, &IID_IMediaCaptureInitializationSettings3 ))
        *out = &impl->IMediaCaptureInitializationSettings3_iface;
    else if (IsEqualGUID( iid, &IID_IMediaCaptureInitializationSettings4 ))
        *out = &impl->IMediaCaptureInitializationSettings4_iface;
    else if (IsEqualGUID( iid, &IID_IMediaCaptureInitializationSettings5 ))
        *out = &impl->IMediaCaptureInitializationSettings5_iface;
    else if (IsEqualGUID( iid, &IID_IMediaCaptureInitializationSettings6 ))
        *out = &impl->IMediaCaptureInitializationSettings6_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IInspectable_AddRef( (IInspectable *)*out );
    return S_OK;
}

static ULONG WINAPI settings_AddRef( IMediaCaptureInitializationSettings *iface )
{
    return InterlockedIncrement( &impl_from_IMediaCaptureInitializationSettings( iface )->ref );
}

static ULONG WINAPI settings_Release( IMediaCaptureInitializationSettings *iface )
{
    struct settings *impl = impl_from_IMediaCaptureInitializationSettings( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        WindowsDeleteString( impl->audio_device_id );
        WindowsDeleteString( impl->video_device_id );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI settings_GetIids( IMediaCaptureInitializationSettings *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI settings_GetRuntimeClassName( IMediaCaptureInitializationSettings *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Media.Capture.MediaCaptureInitializationSettings";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI settings_GetTrustLevel( IMediaCaptureInitializationSettings *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT replace_string( HSTRING *dst, HSTRING value )
{
    HSTRING copy;
    HRESULT hr;

    if (FAILED(hr = WindowsDuplicateString( value, &copy ))) return hr;
    WindowsDeleteString( *dst );
    *dst = copy;
    return S_OK;
}

static HRESULT WINAPI settings_put_AudioDeviceId( IMediaCaptureInitializationSettings *iface, HSTRING value )
{
    TRACE( "iface %p, value %s.\n", iface, debugstr_hstring( value ) );
    return replace_string( &impl_from_IMediaCaptureInitializationSettings( iface )->audio_device_id, value );
}

static HRESULT WINAPI settings_get_AudioDeviceId( IMediaCaptureInitializationSettings *iface, HSTRING *value )
{
    return WindowsDuplicateString( impl_from_IMediaCaptureInitializationSettings( iface )->audio_device_id, value );
}

static HRESULT WINAPI settings_put_VideoDeviceId( IMediaCaptureInitializationSettings *iface, HSTRING value )
{
    TRACE( "iface %p, value %s.\n", iface, debugstr_hstring( value ) );
    return replace_string( &impl_from_IMediaCaptureInitializationSettings( iface )->video_device_id, value );
}

static HRESULT WINAPI settings_get_VideoDeviceId( IMediaCaptureInitializationSettings *iface, HSTRING *value )
{
    return WindowsDuplicateString( impl_from_IMediaCaptureInitializationSettings( iface )->video_device_id, value );
}

static HRESULT WINAPI settings_put_StreamingCaptureMode( IMediaCaptureInitializationSettings *iface, StreamingCaptureMode value )
{
    TRACE( "iface %p, value %d.\n", iface, value );
    impl_from_IMediaCaptureInitializationSettings( iface )->mode = value;
    return S_OK;
}

static HRESULT WINAPI settings_get_StreamingCaptureMode( IMediaCaptureInitializationSettings *iface, StreamingCaptureMode *value )
{
    *value = impl_from_IMediaCaptureInitializationSettings( iface )->mode;
    return S_OK;
}

static HRESULT WINAPI settings_put_PhotoCaptureSource( IMediaCaptureInitializationSettings *iface, PhotoCaptureSource value )
{
    impl_from_IMediaCaptureInitializationSettings( iface )->photo_source = value;
    return S_OK;
}

static HRESULT WINAPI settings_get_PhotoCaptureSource( IMediaCaptureInitializationSettings *iface, PhotoCaptureSource *value )
{
    *value = impl_from_IMediaCaptureInitializationSettings( iface )->photo_source;
    return S_OK;
}

static const struct IMediaCaptureInitializationSettingsVtbl settings_vtbl =
{
    settings_QueryInterface,
    settings_AddRef,
    settings_Release,
    settings_GetIids,
    settings_GetRuntimeClassName,
    settings_GetTrustLevel,
    settings_put_AudioDeviceId,
    settings_get_AudioDeviceId,
    settings_put_VideoDeviceId,
    settings_get_VideoDeviceId,
    settings_put_StreamingCaptureMode,
    settings_get_StreamingCaptureMode,
    settings_put_PhotoCaptureSource,
    settings_get_PhotoCaptureSource,
};

DEFINE_IINSPECTABLE( settings2, IMediaCaptureInitializationSettings2, struct settings, IMediaCaptureInitializationSettings_iface )

static HRESULT WINAPI settings2_put_MediaCategory( IMediaCaptureInitializationSettings2 *iface, MediaCategory value )
{
    TRACE( "iface %p, value %d.\n", iface, value );
    impl_from_IMediaCaptureInitializationSettings2( iface )->category = value;
    return S_OK;
}

static HRESULT WINAPI settings2_get_MediaCategory( IMediaCaptureInitializationSettings2 *iface, MediaCategory *value )
{
    *value = impl_from_IMediaCaptureInitializationSettings2( iface )->category;
    return S_OK;
}

static HRESULT WINAPI settings2_put_AudioProcessing( IMediaCaptureInitializationSettings2 *iface, INT32 value )
{
    TRACE( "iface %p, value %d.\n", iface, value );
    impl_from_IMediaCaptureInitializationSettings2( iface )->audio_processing = value;
    return S_OK;
}

static HRESULT WINAPI settings2_get_AudioProcessing( IMediaCaptureInitializationSettings2 *iface, INT32 *value )
{
    *value = impl_from_IMediaCaptureInitializationSettings2( iface )->audio_processing;
    return S_OK;
}

static const struct IMediaCaptureInitializationSettings2Vtbl settings2_vtbl =
{
    settings2_QueryInterface,
    settings2_AddRef,
    settings2_Release,
    settings2_GetIids,
    settings2_GetRuntimeClassName,
    settings2_GetTrustLevel,
    settings2_put_MediaCategory,
    settings2_get_MediaCategory,
    settings2_put_AudioProcessing,
    settings2_get_AudioProcessing,
};

DEFINE_IINSPECTABLE( settings3, IMediaCaptureInitializationSettings3, struct settings, IMediaCaptureInitializationSettings_iface )

static HRESULT WINAPI settings3_put_AudioSource( IMediaCaptureInitializationSettings3 *iface, IInspectable *value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    return S_OK;
}

static HRESULT WINAPI settings3_get_AudioSource( IMediaCaptureInitializationSettings3 *iface, IInspectable **value )
{
    *value = NULL;
    return S_OK;
}

static HRESULT WINAPI settings3_put_VideoSource( IMediaCaptureInitializationSettings3 *iface, IInspectable *value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    return S_OK;
}

static HRESULT WINAPI settings3_get_VideoSource( IMediaCaptureInitializationSettings3 *iface, IInspectable **value )
{
    *value = NULL;
    return S_OK;
}

static const struct IMediaCaptureInitializationSettings3Vtbl settings3_vtbl =
{
    settings3_QueryInterface,
    settings3_AddRef,
    settings3_Release,
    settings3_GetIids,
    settings3_GetRuntimeClassName,
    settings3_GetTrustLevel,
    settings3_put_AudioSource,
    settings3_get_AudioSource,
    settings3_put_VideoSource,
    settings3_get_VideoSource,
};

DEFINE_IINSPECTABLE( settings4, IMediaCaptureInitializationSettings4, struct settings, IMediaCaptureInitializationSettings_iface )

#define DEFINE_OBJECT_SETTING( name )                                                               \
static HRESULT WINAPI settings4_get_##name( IMediaCaptureInitializationSettings4 *iface, IInspectable **value ) \
{                                                                                                   \
    *value = NULL;                                                                                  \
    return S_OK;                                                                                    \
}                                                                                                   \
static HRESULT WINAPI settings4_put_##name( IMediaCaptureInitializationSettings4 *iface, IInspectable *value )  \
{                                                                                                   \
    FIXME( "iface %p, value %p stub!\n", iface, value );                                            \
    return S_OK;                                                                                    \
}
DEFINE_OBJECT_SETTING( VideoProfile )
DEFINE_OBJECT_SETTING( PreviewMediaDescription )
DEFINE_OBJECT_SETTING( RecordMediaDescription )
DEFINE_OBJECT_SETTING( PhotoMediaDescription )

static const struct IMediaCaptureInitializationSettings4Vtbl settings4_vtbl =
{
    settings4_QueryInterface,
    settings4_AddRef,
    settings4_Release,
    settings4_GetIids,
    settings4_GetRuntimeClassName,
    settings4_GetTrustLevel,
    settings4_get_VideoProfile,
    settings4_put_VideoProfile,
    settings4_get_PreviewMediaDescription,
    settings4_put_PreviewMediaDescription,
    settings4_get_RecordMediaDescription,
    settings4_put_RecordMediaDescription,
    settings4_get_PhotoMediaDescription,
    settings4_put_PhotoMediaDescription,
};

DEFINE_IINSPECTABLE( settings5, IMediaCaptureInitializationSettings5, struct settings, IMediaCaptureInitializationSettings_iface )

static HRESULT WINAPI settings5_get_SourceGroup( IMediaCaptureInitializationSettings5 *iface, IInspectable **value )
{
    *value = NULL;
    return S_OK;
}

static HRESULT WINAPI settings5_put_SourceGroup( IMediaCaptureInitializationSettings5 *iface, IInspectable *value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    return S_OK;
}

static HRESULT WINAPI settings5_get_SharingMode( IMediaCaptureInitializationSettings5 *iface, MediaCaptureSharingMode *value )
{
    *value = impl_from_IMediaCaptureInitializationSettings5( iface )->sharing_mode;
    return S_OK;
}

static HRESULT WINAPI settings5_put_SharingMode( IMediaCaptureInitializationSettings5 *iface, MediaCaptureSharingMode value )
{
    impl_from_IMediaCaptureInitializationSettings5( iface )->sharing_mode = value;
    return S_OK;
}

static HRESULT WINAPI settings5_get_MemoryPreference( IMediaCaptureInitializationSettings5 *iface, MediaCaptureMemoryPreference *value )
{
    *value = impl_from_IMediaCaptureInitializationSettings5( iface )->memory_preference;
    return S_OK;
}

static HRESULT WINAPI settings5_put_MemoryPreference( IMediaCaptureInitializationSettings5 *iface, MediaCaptureMemoryPreference value )
{
    impl_from_IMediaCaptureInitializationSettings5( iface )->memory_preference = value;
    return S_OK;
}

static const struct IMediaCaptureInitializationSettings5Vtbl settings5_vtbl =
{
    settings5_QueryInterface,
    settings5_AddRef,
    settings5_Release,
    settings5_GetIids,
    settings5_GetRuntimeClassName,
    settings5_GetTrustLevel,
    settings5_get_SourceGroup,
    settings5_put_SourceGroup,
    settings5_get_SharingMode,
    settings5_put_SharingMode,
    settings5_get_MemoryPreference,
    settings5_put_MemoryPreference,
};

DEFINE_IINSPECTABLE( settings6, IMediaCaptureInitializationSettings6, struct settings, IMediaCaptureInitializationSettings_iface )

static HRESULT WINAPI settings6_get_AlwaysPlaySystemShutterSound( IMediaCaptureInitializationSettings6 *iface, boolean *value )
{
    *value = impl_from_IMediaCaptureInitializationSettings6( iface )->shutter_sound;
    return S_OK;
}

static HRESULT WINAPI settings6_put_AlwaysPlaySystemShutterSound( IMediaCaptureInitializationSettings6 *iface, boolean value )
{
    impl_from_IMediaCaptureInitializationSettings6( iface )->shutter_sound = value;
    return S_OK;
}

static const struct IMediaCaptureInitializationSettings6Vtbl settings6_vtbl =
{
    settings6_QueryInterface,
    settings6_AddRef,
    settings6_Release,
    settings6_GetIids,
    settings6_GetRuntimeClassName,
    settings6_GetTrustLevel,
    settings6_get_AlwaysPlaySystemShutterSound,
    settings6_put_AlwaysPlaySystemShutterSound,
};

static HRESULT settings_create( IInspectable **out )
{
    struct settings *impl;

    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->IMediaCaptureInitializationSettings_iface.lpVtbl = &settings_vtbl;
    impl->IMediaCaptureInitializationSettings2_iface.lpVtbl = &settings2_vtbl;
    impl->IMediaCaptureInitializationSettings3_iface.lpVtbl = &settings3_vtbl;
    impl->IMediaCaptureInitializationSettings4_iface.lpVtbl = &settings4_vtbl;
    impl->IMediaCaptureInitializationSettings5_iface.lpVtbl = &settings5_vtbl;
    impl->IMediaCaptureInitializationSettings6_iface.lpVtbl = &settings6_vtbl;
    impl->ref = 1;
    impl->mode = StreamingCaptureMode_AudioAndVideo;
    *out = (IInspectable *)&impl->IMediaCaptureInitializationSettings_iface;
    return S_OK;
}

/* MediaCapture */

/* A recording of the microphone into a stream, as WAV. */
struct recording
{
    IRandomAccessStream *stream;
    IOutputStream *output;
    IAudioClient *client;
    IAudioCaptureClient *capture;
    WAVEFORMATEX format;
    HANDLE thread, stop;
    UINT64 data_size;
    BOOL header_written;
};

static void recording_destroy( struct recording *recording );

struct capture
{
    IMediaCapture IMediaCapture_iface;
    IClosable IClosable_iface;
    LONG ref;

    CRITICAL_SECTION cs;
    BOOL initialized;
    StreamingCaptureMode mode;
    MediaCategory category;
    HSTRING audio_device_id;
    struct recording *recording;
};

static inline struct capture *impl_from_IMediaCapture( IMediaCapture *iface )
{
    return CONTAINING_RECORD( iface, struct capture, IMediaCapture_iface );
}

static HRESULT WINAPI capture_QueryInterface( IMediaCapture *iface, REFIID iid, void **out )
{
    struct capture *impl = impl_from_IMediaCapture( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IMediaCapture ))
        *out = &impl->IMediaCapture_iface;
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

static ULONG WINAPI capture_AddRef( IMediaCapture *iface )
{
    return InterlockedIncrement( &impl_from_IMediaCapture( iface )->ref );
}

static ULONG WINAPI capture_Release( IMediaCapture *iface )
{
    struct capture *impl = impl_from_IMediaCapture( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        if (impl->recording)
        {
            SetEvent( impl->recording->stop );
            if (impl->recording->thread) WaitForSingleObject( impl->recording->thread, INFINITE );
            recording_destroy( impl->recording );
        }
        WindowsDeleteString( impl->audio_device_id );
        impl->cs.DebugInfo->Spare[0] = 0;
        DeleteCriticalSection( &impl->cs );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI capture_GetIids( IMediaCapture *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI capture_GetRuntimeClassName( IMediaCapture *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Media.Capture.MediaCapture";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI capture_GetTrustLevel( IMediaCapture *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

/* There is something to record from: a microphone for audio. */
static HRESULT capture_check_devices( struct capture *impl )
{
    IMMDeviceEnumerator *enumerator;
    IMMDevice *device = NULL;
    HRESULT hr;

    if (impl->mode == StreamingCaptureMode_Video)
    {
        FIXME( "Video capture is not implemented.\n" );
        return MF_E_NO_CAPTURE_DEVICES_AVAILABLE;
    }
    if (FAILED(hr = CoCreateInstance( &CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
            &IID_IMMDeviceEnumerator, (void **)&enumerator )))
        return hr;
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint( enumerator, eCapture,
            impl->category == MediaCategory_Communications ? eCommunications : eConsole, &device );
    IMMDeviceEnumerator_Release( enumerator );
    if (device) IMMDevice_Release( device );
    if (FAILED(hr))
    {
        WARN( "No microphone, hr %#lx.\n", hr );
        return MF_E_NO_CAPTURE_DEVICES_AVAILABLE;
    }
    if (impl->mode == StreamingCaptureMode_AudioAndVideo)
        FIXME( "Video capture is not implemented; capturing audio only.\n" );
    return S_OK;
}

static HRESULT initialize_async( IUnknown *invoker, IUnknown *param, PROPVARIANT *result, BOOL called_async )
{
    struct capture *impl = impl_from_IMediaCapture( (IMediaCapture *)invoker );
    HRESULT hr;

    if (!called_async) return STATUS_PENDING;
    EnterCriticalSection( &impl->cs );
    if (SUCCEEDED(hr = capture_check_devices( impl ))) impl->initialized = TRUE;
    LeaveCriticalSection( &impl->cs );
    TRACE( "MediaCapture %p initialized, hr %#lx.\n", impl, hr );
    return hr;
}

static HRESULT WINAPI capture_InitializeAsync( IMediaCapture *iface, IAsyncAction **operation )
{
    struct capture *impl = impl_from_IMediaCapture( iface );

    TRACE( "iface %p, operation %p.\n", iface, operation );

    impl->mode = StreamingCaptureMode_AudioAndVideo;
    return async_action_create( (IUnknown *)iface, NULL, initialize_async, operation );
}

static HRESULT WINAPI capture_InitializeWithSettingsAsync( IMediaCapture *iface,
        IMediaCaptureInitializationSettings *settings, IAsyncAction **operation )
{
    struct capture *impl = impl_from_IMediaCapture( iface );
    IMediaCaptureInitializationSettings2 *settings2;

    TRACE( "iface %p, settings %p, operation %p.\n", iface, settings, operation );

    if (!settings) return E_POINTER;
    EnterCriticalSection( &impl->cs );
    IMediaCaptureInitializationSettings_get_StreamingCaptureMode( settings, &impl->mode );
    WindowsDeleteString( impl->audio_device_id );
    IMediaCaptureInitializationSettings_get_AudioDeviceId( settings, &impl->audio_device_id );
    if (SUCCEEDED(IMediaCaptureInitializationSettings_QueryInterface( settings,
            &IID_IMediaCaptureInitializationSettings2, (void **)&settings2 )))
    {
        IMediaCaptureInitializationSettings2_get_MediaCategory( settings2, &impl->category );
        IMediaCaptureInitializationSettings2_Release( settings2 );
    }
    TRACE( "mode %d, category %d, audio device %s.\n", impl->mode, impl->category,
            debugstr_hstring( impl->audio_device_id ) );
    LeaveCriticalSection( &impl->cs );
    return async_action_create( (IUnknown *)iface, NULL, initialize_async, operation );
}

static HRESULT WINAPI capture_StartRecordToStorageFileAsync( IMediaCapture *iface, IInspectable *profile,
        IInspectable *file, IAsyncAction **operation )
{
    FIXME( "iface %p, profile %p, file %p, operation %p stub!\n", iface, profile, file, operation );
    *operation = NULL;
    return E_NOTIMPL;
}

/* Writing to the application's stream */

/* A completion handler that signals an event: the application's async
 * operations need not answer for IAsyncInfo, so they are waited for the way
 * C++/WinRT does, by their Completed handler. */
struct wait_handler
{
    IUnknown IUnknown_iface;
    LONG ref;
    HANDLE done;
    AsyncStatus status;
    const GUID *iid;
};

static struct wait_handler *impl_from_wait_handler( IUnknown *iface )
{
    return CONTAINING_RECORD( iface, struct wait_handler, IUnknown_iface );
}

static HRESULT WINAPI wait_handler_QueryInterface( IUnknown *iface, REFIID iid, void **out )
{
    struct wait_handler *impl = impl_from_wait_handler( iface );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, impl->iid ))
    {
        *out = iface;
        IUnknown_AddRef( iface );
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI wait_handler_AddRef( IUnknown *iface )
{
    return InterlockedIncrement( &impl_from_wait_handler( iface )->ref );
}

static ULONG WINAPI wait_handler_Release( IUnknown *iface )
{
    struct wait_handler *impl = impl_from_wait_handler( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        CloseHandle( impl->done );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI wait_handler_Invoke( IUnknown *iface, IUnknown *operation, AsyncStatus status )
{
    struct wait_handler *impl = impl_from_wait_handler( iface );

    impl->status = status;
    SetEvent( impl->done );
    return S_OK;
}

static const struct
{
    IUnknownVtbl unknown;
    HRESULT (WINAPI *Invoke)( IUnknown *iface, IUnknown *operation, AsyncStatus status );
}
wait_handler_vtbl =
{
    {wait_handler_QueryInterface, wait_handler_AddRef, wait_handler_Release},
    wait_handler_Invoke,
};

static struct wait_handler *wait_handler_create( const GUID *iid )
{
    struct wait_handler *impl;

    if (!(impl = calloc( 1, sizeof(*impl) ))) return NULL;
    impl->IUnknown_iface.lpVtbl = (IUnknownVtbl *)&wait_handler_vtbl;
    impl->ref = 1;
    impl->iid = iid;
    if (!(impl->done = CreateEventW( NULL, TRUE, FALSE, NULL )))
    {
        free( impl );
        return NULL;
    }
    return impl;
}

static HRESULT wait_handler_wait( struct wait_handler *handler )
{
    if (WaitForSingleObject( handler->done, 10000 ))
    {
        WARN( "The operation did not complete.\n" );
        return E_FAIL;
    }
    return S_OK;
}

static HRESULT wait_write( IAsyncOperationWithProgress_UINT32_UINT32 *operation )
{
    struct wait_handler *handler;
    UINT32 written;
    HRESULT hr;

    if (!(handler = wait_handler_create( &IID_IAsyncOperationWithProgressCompletedHandler_UINT32_UINT32 )))
        return E_OUTOFMEMORY;
    if (SUCCEEDED(hr = IAsyncOperationWithProgress_UINT32_UINT32_put_Completed( operation,
            (IAsyncOperationWithProgressCompletedHandler_UINT32_UINT32 *)&handler->IUnknown_iface ))
            && SUCCEEDED(hr = wait_handler_wait( handler )))
        hr = IAsyncOperationWithProgress_UINT32_UINT32_GetResults( operation, &written );
    if (FAILED(hr)) WARN( "The write ended with status %d, hr %#lx.\n", handler->status, hr );
    IUnknown_Release( &handler->IUnknown_iface );
    return hr;
}

static HRESULT wait_flush( IAsyncOperation_boolean *operation )
{
    struct wait_handler *handler;
    boolean flushed;
    HRESULT hr;

    if (!(handler = wait_handler_create( &IID_IAsyncOperationCompletedHandler_boolean ))) return E_OUTOFMEMORY;
    if (SUCCEEDED(hr = IAsyncOperation_boolean_put_Completed( operation,
            (IAsyncOperationCompletedHandler_boolean *)&handler->IUnknown_iface ))
            && SUCCEEDED(hr = wait_handler_wait( handler )))
        hr = IAsyncOperation_boolean_GetResults( operation, &flushed );
    IUnknown_Release( &handler->IUnknown_iface );
    return hr;
}

static HRESULT stream_write( IOutputStream *output, const BYTE *data, UINT32 size )
{
    static const WCHAR name[] = L"Windows.Storage.Streams.Buffer";
    IAsyncOperationWithProgress_UINT32_UINT32 *operation;
    IBufferByteAccess *access;
    IBufferFactory *factory;
    HSTRING class_name;
    IBuffer *buffer;
    BYTE *bytes;
    HRESULT hr;

    if (FAILED(hr = WindowsCreateString( name, ARRAY_SIZE(name) - 1, &class_name ))) return hr;
    hr = RoGetActivationFactory( class_name, &IID_IBufferFactory, (void **)&factory );
    WindowsDeleteString( class_name );
    if (FAILED(hr))
    {
        WARN( "No buffer factory, hr %#lx.\n", hr );
        return hr;
    }
    hr = IBufferFactory_Create( factory, size, &buffer );
    IBufferFactory_Release( factory );
    if (FAILED(hr)) return hr;

    if (SUCCEEDED(hr = IBuffer_QueryInterface( buffer, &IID_IBufferByteAccess, (void **)&access )))
    {
        if (SUCCEEDED(hr = IBufferByteAccess_Buffer( access, &bytes )))
        {
            memcpy( bytes, data, size );
            hr = IBuffer_put_Length( buffer, size );
        }
        IBufferByteAccess_Release( access );
    }
    if (SUCCEEDED(hr) && SUCCEEDED(hr = IOutputStream_WriteAsync( output, buffer, &operation )))
    {
        hr = wait_write( operation );
        IAsyncOperationWithProgress_UINT32_UINT32_Release( operation );
    }
    else if (FAILED(hr)) WARN( "WriteAsync failed, hr %#lx.\n", hr );
    IBuffer_Release( buffer );
    return hr;
}

/* RIFF and data sizes are unknown while recording; they are written at the
 * end if the stream can seek. */
static void wav_header( const WAVEFORMATEX *format, UINT32 data_size, BYTE header[44] )
{
    DWORD *dw = (DWORD *)header;

    dw[0] = mmioFOURCC('R','I','F','F');
    dw[1] = data_size == ~0u ? ~0u : 36 + data_size;
    dw[2] = mmioFOURCC('W','A','V','E');
    dw[3] = mmioFOURCC('f','m','t',' ');
    dw[4] = 16;
    memcpy( header + 20, format, 16 );
    dw[9] = mmioFOURCC('d','a','t','a');
    dw[10] = data_size;
}

static void recording_destroy( struct recording *recording )
{
    if (recording->capture) IAudioCaptureClient_Release( recording->capture );
    if (recording->client) IAudioClient_Release( recording->client );
    if (recording->output) IOutputStream_Release( recording->output );
    if (recording->stream) IRandomAccessStream_Release( recording->stream );
    if (recording->thread) CloseHandle( recording->thread );
    if (recording->stop) CloseHandle( recording->stop );
    free( recording );
}

/* Writes what the microphone gives, every 100 ms, until stopped. */
static DWORD WINAPI recording_thread( void *arg )
{
    struct recording *recording = arg;
    UINT32 chunk = recording->format.nAvgBytesPerSec / 10, size = 0, frames, i;
    BYTE *buffer, *data;
    DWORD flags;
    HRESULT hr;

    SetThreadDescription( GetCurrentThread(), L"wine_mediacapture_record" );
    CoInitializeEx( NULL, COINIT_MULTITHREADED );
    if (!(buffer = malloc( chunk * 4 ))) goto done;

    for (;;)
    {
        BOOL stopping = !WaitForSingleObject( recording->stop, 20 );

        while (SUCCEEDED(IAudioCaptureClient_GetNextPacketSize( recording->capture, &frames )) && frames)
        {
            if (FAILED(hr = IAudioCaptureClient_GetBuffer( recording->capture, &data, &frames, &flags, NULL, NULL )))
                break;
            for (i = 0; i < frames; )
            {
                UINT32 count = min( frames - i, (chunk * 4 - size) / recording->format.nBlockAlign );

                if (!count) break;
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) memset( buffer + size, 0, count * recording->format.nBlockAlign );
                else memcpy( buffer + size, data + i * recording->format.nBlockAlign, count * recording->format.nBlockAlign );
                size += count * recording->format.nBlockAlign;
                i += count;
                if (size >= chunk * 4) break;
            }
            IAudioCaptureClient_ReleaseBuffer( recording->capture, frames );
            if (size >= chunk) break;
        }

        if (size >= chunk || (stopping && size))
        {
            if (FAILED(hr = stream_write( recording->output, buffer, size )))
            {
                WARN( "Writing %u bytes failed, hr %#lx.\n", size, hr );
                break;
            }
            recording->data_size += size;
            size = 0;
        }
        if (stopping) break;
    }
    free( buffer );

done:
    IAudioClient_Stop( recording->client );
    CoUninitialize();
    return 0;
}

static HRESULT open_microphone( HSTRING device_id, MediaCategory category, IMMDevice **device )
{
    IMMDeviceEnumerator *enumerator;
    const WCHAR *id = WindowsGetStringRawBuffer( device_id, NULL ), *start, *end;
    WCHAR endpoint[128];
    HRESULT hr = E_FAIL;

    *device = NULL;
    if (FAILED(hr = CoCreateInstance( &CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
            &IID_IMMDeviceEnumerator, (void **)&enumerator )))
        return hr;
    hr = E_FAIL;
    /* Windows.Devices ids name the endpoint: \\?\SWD#MMDEVAPI#{0.0.1.00000000}.{guid}#{interface} */
    if ((start = wcsstr( id, L"MMDEVAPI#" )))
    {
        start += 9;
        if (!(end = wcschr( start, '#' ))) end = start + wcslen( start );
        lstrcpynW( endpoint, start, min( end - start + 1, ARRAY_SIZE(endpoint) ) );
        hr = IMMDeviceEnumerator_GetDevice( enumerator, endpoint, device );
    }
    else if (*id) hr = IMMDeviceEnumerator_GetDevice( enumerator, id, device );
    if (FAILED(hr))
        hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint( enumerator, eCapture,
                category == MediaCategory_Communications ? eCommunications : eConsole, device );
    IMMDeviceEnumerator_Release( enumerator );
    return hr;
}

/* The audio format of a profile: PCM, as Office asks for. */
static HRESULT profile_format( IInspectable *profile_object, WAVEFORMATEX *format )
{
    IMediaEncodingProperties *properties;
    IAudioEncodingProperties *audio;
    IMediaEncodingProfile *profile;
    UINT32 rate = 0, channels = 0, bits = 0;
    HSTRING subtype = NULL;
    HRESULT hr;

    if (FAILED(hr = IInspectable_QueryInterface( profile_object, &IID_IMediaEncodingProfile, (void **)&profile ))) return hr;
    hr = IMediaEncodingProfile_get_Audio( profile, &audio );
    IMediaEncodingProfile_Release( profile );
    if (FAILED(hr) || !audio) return FAILED(hr) ? hr : E_INVALIDARG;

    IAudioEncodingProperties_get_SampleRate( audio, &rate );
    IAudioEncodingProperties_get_ChannelCount( audio, &channels );
    IAudioEncodingProperties_get_BitsPerSample( audio, &bits );
    if (SUCCEEDED(IAudioEncodingProperties_QueryInterface( audio, &IID_IMediaEncodingProperties, (void **)&properties )))
    {
        IMediaEncodingProperties_get_Subtype( properties, &subtype );
        IMediaEncodingProperties_Release( properties );
    }
    IAudioEncodingProperties_Release( audio );

    if (wcsicmp( WindowsGetStringRawBuffer( subtype, NULL ), L"PCM" ))
    {
        FIXME( "Recording %s is not implemented.\n", debugstr_hstring( subtype ) );
        WindowsDeleteString( subtype );
        return E_NOTIMPL;
    }
    WindowsDeleteString( subtype );

    format->wFormatTag = WAVE_FORMAT_PCM;
    format->nChannels = channels ? channels : 1;
    format->nSamplesPerSec = rate ? rate : 16000;
    format->wBitsPerSample = bits ? bits : 16;
    format->nBlockAlign = format->nChannels * format->wBitsPerSample / 8;
    format->nAvgBytesPerSec = format->nSamplesPerSec * format->nBlockAlign;
    format->cbSize = 0;
    return S_OK;
}

static HRESULT start_record_async( IUnknown *invoker, IUnknown *param, PROPVARIANT *result, BOOL called_async )
{
    struct capture *impl = impl_from_IMediaCapture( (IMediaCapture *)invoker );
    struct recording *recording;
    IMMDevice *device;
    BYTE header[44];
    HRESULT hr;

    if (!called_async) return STATUS_PENDING;

    EnterCriticalSection( &impl->cs );
    recording = impl->recording;
    LeaveCriticalSection( &impl->cs );

    if (FAILED(hr = open_microphone( impl->audio_device_id, impl->category, &device )))
    {
        WARN( "No microphone %s, hr %#lx.\n", debugstr_hstring( impl->audio_device_id ), hr );
        goto failed;
    }
    hr = IMMDevice_Activate( device, &IID_IAudioClient, CLSCTX_INPROC_SERVER, NULL, (void **)&recording->client );
    IMMDevice_Release( device );
    if (FAILED(hr))
    {
        WARN( "No audio client, hr %#lx.\n", hr );
        goto failed;
    }
    if (FAILED(hr = IAudioClient_Initialize( recording->client, AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            20000000, 0, &recording->format, NULL )))
    {
        WARN( "The microphone does not take %lu Hz, %u channels, %u bits, hr %#lx.\n", recording->format.nSamplesPerSec,
                recording->format.nChannels, recording->format.wBitsPerSample, hr );
        goto failed;
    }
    if (FAILED(hr = IAudioClient_GetService( recording->client, &IID_IAudioCaptureClient, (void **)&recording->capture )))
    {
        WARN( "No capture client, hr %#lx.\n", hr );
        goto failed;
    }

    wav_header( &recording->format, ~0u, header );
    if (FAILED(hr = stream_write( recording->output, header, sizeof(header) )))
    {
        WARN( "Writing the header failed, hr %#lx.\n", hr );
        goto failed;
    }
    recording->header_written = TRUE;

    if (FAILED(hr = IAudioClient_Start( recording->client ))) goto failed;
    if (!(recording->thread = CreateThread( NULL, 0, recording_thread, recording, 0, NULL )))
    {
        hr = HRESULT_FROM_WIN32( GetLastError() );
        IAudioClient_Stop( recording->client );
        goto failed;
    }
    TRACE( "Recording %lu Hz, %u channels, %u bits.\n", recording->format.nSamplesPerSec,
            recording->format.nChannels, recording->format.wBitsPerSample );
    return S_OK;

failed:
    WARN( "Recording failed to start, hr %#lx.\n", hr );
    EnterCriticalSection( &impl->cs );
    if (impl->recording == recording) impl->recording = NULL;
    LeaveCriticalSection( &impl->cs );
    recording_destroy( recording );
    return hr;
}

static HRESULT WINAPI capture_StartRecordToStreamAsync( IMediaCapture *iface, IInspectable *profile,
        IRandomAccessStream *stream, IAsyncAction **operation )
{
    struct capture *impl = impl_from_IMediaCapture( iface );
    struct recording *recording;
    HRESULT hr;

    TRACE( "iface %p, profile %p, stream %p, operation %p.\n", iface, profile, stream, operation );

    *operation = NULL;
    if (!profile || !stream) return E_POINTER;
    if (!(recording = calloc( 1, sizeof(*recording) ))) return E_OUTOFMEMORY;
    if (TRACE_ON(media))
    {
        HSTRING name = NULL;
        IRandomAccessStream_GetRuntimeClassName( stream, &name );
        TRACE( "Recording to %s.\n", debugstr_hstring( name ) );
        WindowsDeleteString( name );
    }
    if (FAILED(hr = profile_format( profile, &recording->format ))
            || FAILED(hr = IRandomAccessStream_QueryInterface( stream, &IID_IOutputStream, (void **)&recording->output )))
    {
        free( recording );
        return hr;
    }
    IRandomAccessStream_AddRef( (recording->stream = stream) );
    if (!(recording->stop = CreateEventW( NULL, TRUE, FALSE, NULL )))
    {
        recording_destroy( recording );
        return HRESULT_FROM_WIN32( GetLastError() );
    }

    EnterCriticalSection( &impl->cs );
    if (!impl->initialized) hr = E_ILLEGAL_METHOD_CALL;
    else if (impl->recording) hr = E_ILLEGAL_STATE_CHANGE;
    else impl->recording = recording;
    LeaveCriticalSection( &impl->cs );
    if (FAILED(hr))
    {
        recording_destroy( recording );
        return hr;
    }
    return async_action_create( (IUnknown *)iface, NULL, start_record_async, operation );
}

static HRESULT WINAPI capture_StartRecordToCustomSinkAsync( IMediaCapture *iface, IInspectable *profile,
        IInspectable *sink, IAsyncAction **operation )
{
    FIXME( "iface %p, profile %p, sink %p, operation %p stub!\n", iface, profile, sink, operation );
    *operation = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI capture_StartRecordToCustomSinkIdAsync( IMediaCapture *iface, IInspectable *profile,
        HSTRING id, IInspectable *settings, IAsyncAction **operation )
{
    FIXME( "iface %p, profile %p, id %s, settings %p, operation %p stub!\n", iface, profile,
            debugstr_hstring( id ), settings, operation );
    *operation = NULL;
    return E_NOTIMPL;
}

static HRESULT stop_record_async( IUnknown *invoker, IUnknown *param, PROPVARIANT *result, BOOL called_async )
{
    struct capture *impl = impl_from_IMediaCapture( (IMediaCapture *)invoker );
    struct recording *recording;
    IAsyncOperation_boolean *flush;
    BYTE header[44];

    if (!called_async) return STATUS_PENDING;

    EnterCriticalSection( &impl->cs );
    recording = impl->recording;
    impl->recording = NULL;
    LeaveCriticalSection( &impl->cs );
    if (!recording) return S_OK;

    SetEvent( recording->stop );
    if (recording->thread) WaitForSingleObject( recording->thread, INFINITE );

    /* The sizes, where the stream lets them be written. */
    if (recording->header_written && recording->data_size < 0xffffffd0
            && SUCCEEDED(IRandomAccessStream_Seek( recording->stream, 0 )))
    {
        wav_header( &recording->format, recording->data_size, header );
        stream_write( recording->output, header, sizeof(header) );
        IRandomAccessStream_Seek( recording->stream, 44 + recording->data_size );
    }
    if (SUCCEEDED(IOutputStream_FlushAsync( recording->output, &flush )))
    {
        wait_flush( flush );
        IAsyncOperation_boolean_Release( flush );
    }
    TRACE( "Recorded %I64u bytes.\n", recording->data_size );
    recording_destroy( recording );
    return S_OK;
}

static HRESULT WINAPI capture_StopRecordAsync( IMediaCapture *iface, IAsyncAction **operation )
{
    TRACE( "iface %p, operation %p.\n", iface, operation );
    return async_action_create( (IUnknown *)iface, NULL, stop_record_async, operation );
}

static HRESULT WINAPI capture_CapturePhotoToStorageFileAsync( IMediaCapture *iface, IInspectable *type,
        IInspectable *file, IAsyncAction **operation )
{
    FIXME( "iface %p stub!\n", iface );
    *operation = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI capture_CapturePhotoToStreamAsync( IMediaCapture *iface, IInspectable *type,
        IRandomAccessStream *stream, IAsyncAction **operation )
{
    FIXME( "iface %p stub!\n", iface );
    *operation = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI capture_AddEffectAsync( IMediaCapture *iface, MediaStreamType type, HSTRING id,
        IInspectable *settings, IAsyncAction **operation )
{
    FIXME( "iface %p, type %d, id %s stub!\n", iface, type, debugstr_hstring( id ) );
    *operation = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI capture_ClearEffectsAsync( IMediaCapture *iface, MediaStreamType type, IAsyncAction **operation )
{
    FIXME( "iface %p, type %d stub!\n", iface, type );
    *operation = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI capture_SetEncoderProperty( IMediaCapture *iface, MediaStreamType type, GUID property,
        IInspectable *value )
{
    FIXME( "iface %p, type %d, property %s stub!\n", iface, type, debugstr_guid( &property ) );
    return S_OK;
}

static HRESULT WINAPI capture_GetEncoderProperty( IMediaCapture *iface, MediaStreamType type, GUID property,
        IInspectable **value )
{
    FIXME( "iface %p, type %d, property %s stub!\n", iface, type, debugstr_guid( &property ) );
    *value = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI capture_add_Failed( IMediaCapture *iface, IMediaCaptureFailedEventHandler *handler,
        EventRegistrationToken *token )
{
    FIXME( "iface %p, handler %p, token %p stub!\n", iface, handler, token );
    token->value = 1;
    return S_OK;
}

static HRESULT WINAPI capture_remove_Failed( IMediaCapture *iface, EventRegistrationToken token )
{
    TRACE( "iface %p.\n", iface );
    return S_OK;
}

static HRESULT WINAPI capture_add_RecordLimitationExceeded( IMediaCapture *iface,
        IRecordLimitationExceededEventHandler *handler, EventRegistrationToken *token )
{
    FIXME( "iface %p, handler %p, token %p stub!\n", iface, handler, token );
    token->value = 2;
    return S_OK;
}

static HRESULT WINAPI capture_remove_RecordLimitationExceeded( IMediaCapture *iface, EventRegistrationToken token )
{
    TRACE( "iface %p.\n", iface );
    return S_OK;
}

static HRESULT WINAPI capture_get_MediaCaptureSettings( IMediaCapture *iface, IInspectable **value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    *value = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI capture_get_AudioDeviceController( IMediaCapture *iface, IInspectable **value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    *value = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI capture_get_VideoDeviceController( IMediaCapture *iface, IInspectable **value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    *value = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI capture_SetPreviewMirroring( IMediaCapture *iface, boolean value ) { return S_OK; }
static HRESULT WINAPI capture_GetPreviewMirroring( IMediaCapture *iface, boolean *value ) { *value = FALSE; return S_OK; }
static HRESULT WINAPI capture_SetPreviewRotation( IMediaCapture *iface, VideoRotation value ) { return S_OK; }
static HRESULT WINAPI capture_GetPreviewRotation( IMediaCapture *iface, VideoRotation *value ) { *value = VideoRotation_None; return S_OK; }
static HRESULT WINAPI capture_SetRecordRotation( IMediaCapture *iface, VideoRotation value ) { return S_OK; }
static HRESULT WINAPI capture_GetRecordRotation( IMediaCapture *iface, VideoRotation *value ) { *value = VideoRotation_None; return S_OK; }

static const struct IMediaCaptureVtbl capture_vtbl =
{
    capture_QueryInterface,
    capture_AddRef,
    capture_Release,
    capture_GetIids,
    capture_GetRuntimeClassName,
    capture_GetTrustLevel,
    capture_InitializeAsync,
    capture_InitializeWithSettingsAsync,
    capture_StartRecordToStorageFileAsync,
    capture_StartRecordToStreamAsync,
    capture_StartRecordToCustomSinkAsync,
    capture_StartRecordToCustomSinkIdAsync,
    capture_StopRecordAsync,
    capture_CapturePhotoToStorageFileAsync,
    capture_CapturePhotoToStreamAsync,
    capture_AddEffectAsync,
    capture_ClearEffectsAsync,
    capture_SetEncoderProperty,
    capture_GetEncoderProperty,
    capture_add_Failed,
    capture_remove_Failed,
    capture_add_RecordLimitationExceeded,
    capture_remove_RecordLimitationExceeded,
    capture_get_MediaCaptureSettings,
    capture_get_AudioDeviceController,
    capture_get_VideoDeviceController,
    capture_SetPreviewMirroring,
    capture_GetPreviewMirroring,
    capture_SetPreviewRotation,
    capture_GetPreviewRotation,
    capture_SetRecordRotation,
    capture_GetRecordRotation,
};

DEFINE_IINSPECTABLE( capture_closable, IClosable, struct capture, IMediaCapture_iface )

static HRESULT WINAPI capture_closable_Close( IClosable *iface )
{
    TRACE( "iface %p.\n", iface );
    return S_OK;
}

static const struct IClosableVtbl capture_closable_vtbl =
{
    capture_closable_QueryInterface,
    capture_closable_AddRef,
    capture_closable_Release,
    capture_closable_GetIids,
    capture_closable_GetRuntimeClassName,
    capture_closable_GetTrustLevel,
    capture_closable_Close,
};

static HRESULT capture_create( IInspectable **out )
{
    struct capture *impl;

    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->IMediaCapture_iface.lpVtbl = &capture_vtbl;
    impl->IClosable_iface.lpVtbl = &capture_closable_vtbl;
    impl->ref = 1;
    InitializeCriticalSectionEx( &impl->cs, 0, RTL_CRITICAL_SECTION_FLAG_FORCE_DEBUG_INFO );
    impl->cs.DebugInfo->Spare[0] = (DWORD_PTR)(__FILE__ ": capture.cs");
    TRACE( "Created MediaCapture %p.\n", impl );
    *out = (IInspectable *)&impl->IMediaCapture_iface;
    return S_OK;
}

/* Factories */

struct factory
{
    IActivationFactory IActivationFactory_iface;
    HRESULT (*create)( IInspectable **out );
};

static inline struct factory *impl_from_IActivationFactory( IActivationFactory *iface )
{
    return CONTAINING_RECORD( iface, struct factory, IActivationFactory_iface );
}

static HRESULT WINAPI factory_QueryInterface( IActivationFactory *iface, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IActivationFactory ))
    {
        IInspectable_AddRef( (*out = iface) );
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI factory_AddRef( IActivationFactory *iface ) { return 2; }
static ULONG WINAPI factory_Release( IActivationFactory *iface ) { return 1; }

static HRESULT WINAPI factory_GetIids( IActivationFactory *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI factory_GetRuntimeClassName( IActivationFactory *iface, HSTRING *class_name )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI factory_GetTrustLevel( IActivationFactory *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI factory_ActivateInstance( IActivationFactory *iface, IInspectable **instance )
{
    TRACE( "iface %p, instance %p.\n", iface, instance );
    return impl_from_IActivationFactory( iface )->create( instance );
}

static const struct IActivationFactoryVtbl factory_vtbl =
{
    factory_QueryInterface,
    factory_AddRef,
    factory_Release,
    factory_GetIids,
    factory_GetRuntimeClassName,
    factory_GetTrustLevel,
    factory_ActivateInstance,
};

static struct factory settings_factory = {{&factory_vtbl}, settings_create};
static struct factory capture_factory = {{&factory_vtbl}, capture_create};

IActivationFactory *media_capture_settings_factory = &settings_factory.IActivationFactory_iface;
IActivationFactory *media_capture_factory = &capture_factory.IActivationFactory_iface;
