/* Windows.Media.MediaProperties: AudioEncodingProperties, ContainerEncodingProperties, MediaEncodingProfile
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

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(media);

/* Encoding properties: audio ones, or a container's (with only a subtype). */
struct encoding_properties
{
    IAudioEncodingProperties IAudioEncodingProperties_iface;
    IContainerEncodingProperties IContainerEncodingProperties_iface;
    IMediaEncodingProperties IMediaEncodingProperties_iface;
    LONG ref;
    BOOL container;
    WCHAR type[16], subtype[32];
    UINT32 bitrate, channels, sample_rate, bits_per_sample;
};

static inline struct encoding_properties *impl_from_IAudioEncodingProperties( IAudioEncodingProperties *iface )
{
    return CONTAINING_RECORD( iface, struct encoding_properties, IAudioEncodingProperties_iface );
}

static HRESULT WINAPI audio_props_QueryInterface( IAudioEncodingProperties *iface, REFIID iid, void **out )
{
    struct encoding_properties *impl = impl_from_IAudioEncodingProperties( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject ))
        *out = impl->container ? (void *)&impl->IContainerEncodingProperties_iface : (void *)&impl->IAudioEncodingProperties_iface;
    else if (!impl->container && IsEqualGUID( iid, &IID_IAudioEncodingProperties ))
        *out = &impl->IAudioEncodingProperties_iface;
    else if (impl->container && IsEqualGUID( iid, &IID_IContainerEncodingProperties ))
        *out = &impl->IContainerEncodingProperties_iface;
    else if (IsEqualGUID( iid, &IID_IMediaEncodingProperties ))
        *out = &impl->IMediaEncodingProperties_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IInspectable_AddRef( (IInspectable *)*out );
    return S_OK;
}

static ULONG WINAPI audio_props_AddRef( IAudioEncodingProperties *iface )
{
    return InterlockedIncrement( &impl_from_IAudioEncodingProperties( iface )->ref );
}

static ULONG WINAPI audio_props_Release( IAudioEncodingProperties *iface )
{
    struct encoding_properties *impl = impl_from_IAudioEncodingProperties( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );
    if (!ref) free( impl );
    return ref;
}

static HRESULT WINAPI audio_props_GetIids( IAudioEncodingProperties *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI audio_props_GetRuntimeClassName( IAudioEncodingProperties *iface, HSTRING *class_name )
{
    struct encoding_properties *impl = impl_from_IAudioEncodingProperties( iface );
    const WCHAR *name = impl->container ? L"Windows.Media.MediaProperties.ContainerEncodingProperties"
            : L"Windows.Media.MediaProperties.AudioEncodingProperties";
    return WindowsCreateString( name, wcslen( name ), class_name );
}

static HRESULT WINAPI audio_props_GetTrustLevel( IAudioEncodingProperties *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

#define DEFINE_UINT_PROPERTY( name, field )                                                         \
static HRESULT WINAPI audio_props_put_##name( IAudioEncodingProperties *iface, UINT32 value )       \
{                                                                                                   \
    TRACE( "iface %p, value %u.\n", iface, value );                                                 \
    impl_from_IAudioEncodingProperties( iface )->field = value;                                     \
    return S_OK;                                                                                    \
}                                                                                                   \
static HRESULT WINAPI audio_props_get_##name( IAudioEncodingProperties *iface, UINT32 *value )      \
{                                                                                                   \
    *value = impl_from_IAudioEncodingProperties( iface )->field;                                    \
    return S_OK;                                                                                    \
}
DEFINE_UINT_PROPERTY( Bitrate, bitrate )
DEFINE_UINT_PROPERTY( ChannelCount, channels )
DEFINE_UINT_PROPERTY( SampleRate, sample_rate )
DEFINE_UINT_PROPERTY( BitsPerSample, bits_per_sample )

static const struct IAudioEncodingPropertiesVtbl audio_props_vtbl =
{
    audio_props_QueryInterface,
    audio_props_AddRef,
    audio_props_Release,
    audio_props_GetIids,
    audio_props_GetRuntimeClassName,
    audio_props_GetTrustLevel,
    audio_props_put_Bitrate,
    audio_props_get_Bitrate,
    audio_props_put_ChannelCount,
    audio_props_get_ChannelCount,
    audio_props_put_SampleRate,
    audio_props_get_SampleRate,
    audio_props_put_BitsPerSample,
    audio_props_get_BitsPerSample,
};

DEFINE_IINSPECTABLE( container_props, IContainerEncodingProperties, struct encoding_properties, IAudioEncodingProperties_iface )

static const struct IContainerEncodingPropertiesVtbl container_props_vtbl =
{
    container_props_QueryInterface,
    container_props_AddRef,
    container_props_Release,
    container_props_GetIids,
    container_props_GetRuntimeClassName,
    container_props_GetTrustLevel,
};

DEFINE_IINSPECTABLE( media_props, IMediaEncodingProperties, struct encoding_properties, IAudioEncodingProperties_iface )

static HRESULT WINAPI media_props_get_Properties( IMediaEncodingProperties *iface, IMap_GUID_IInspectable **value )
{
    FIXME( "iface %p, value %p stub!\n", iface, value );
    *value = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI media_props_get_Type( IMediaEncodingProperties *iface, HSTRING *value )
{
    struct encoding_properties *impl = impl_from_IMediaEncodingProperties( iface );
    return WindowsCreateString( impl->type, wcslen( impl->type ), value );
}

static HRESULT WINAPI media_props_put_Subtype( IMediaEncodingProperties *iface, HSTRING value )
{
    struct encoding_properties *impl = impl_from_IMediaEncodingProperties( iface );
    const WCHAR *str = WindowsGetStringRawBuffer( value, NULL );

    TRACE( "iface %p, value %s.\n", iface, debugstr_w( str ) );
    lstrcpynW( impl->subtype, str, ARRAY_SIZE(impl->subtype) );
    return S_OK;
}

static HRESULT WINAPI media_props_get_Subtype( IMediaEncodingProperties *iface, HSTRING *value )
{
    struct encoding_properties *impl = impl_from_IMediaEncodingProperties( iface );
    return WindowsCreateString( impl->subtype, wcslen( impl->subtype ), value );
}

static const struct IMediaEncodingPropertiesVtbl media_props_vtbl =
{
    media_props_QueryInterface,
    media_props_AddRef,
    media_props_Release,
    media_props_GetIids,
    media_props_GetRuntimeClassName,
    media_props_GetTrustLevel,
    media_props_get_Properties,
    media_props_get_Type,
    media_props_put_Subtype,
    media_props_get_Subtype,
};

static struct encoding_properties *encoding_properties_alloc( BOOL container, const WCHAR *subtype )
{
    struct encoding_properties *impl;

    if (!(impl = calloc( 1, sizeof(*impl) ))) return NULL;
    impl->IAudioEncodingProperties_iface.lpVtbl = &audio_props_vtbl;
    impl->IContainerEncodingProperties_iface.lpVtbl = &container_props_vtbl;
    impl->IMediaEncodingProperties_iface.lpVtbl = &media_props_vtbl;
    impl->ref = 1;
    impl->container = container;
    wcscpy( impl->type, container ? L"Container" : L"Audio" );
    lstrcpynW( impl->subtype, subtype, ARRAY_SIZE(impl->subtype) );
    return impl;
}

HRESULT audio_encoding_properties_create( const WCHAR *subtype, UINT32 sample_rate, UINT32 channels,
        UINT32 bits_per_sample, UINT32 bitrate, IAudioEncodingProperties **out )
{
    struct encoding_properties *impl;

    if (!(impl = encoding_properties_alloc( FALSE, subtype ))) return E_OUTOFMEMORY;
    impl->sample_rate = sample_rate;
    impl->channels = channels;
    impl->bits_per_sample = bits_per_sample;
    impl->bitrate = bitrate;
    *out = &impl->IAudioEncodingProperties_iface;
    return S_OK;
}

static HRESULT container_encoding_properties_create( const WCHAR *subtype, IContainerEncodingProperties **out )
{
    struct encoding_properties *impl;

    if (!(impl = encoding_properties_alloc( TRUE, subtype ))) return E_OUTOFMEMORY;
    *out = &impl->IContainerEncodingProperties_iface;
    return S_OK;
}

/* AudioEncodingProperties statics */

struct audio_props_statics
{
    IActivationFactory IActivationFactory_iface;
    IAudioEncodingPropertiesStatics IAudioEncodingPropertiesStatics_iface;
};

static inline struct audio_props_statics *audio_statics_from_IActivationFactory( IActivationFactory *iface )
{
    return CONTAINING_RECORD( iface, struct audio_props_statics, IActivationFactory_iface );
}

static HRESULT WINAPI audio_factory_QueryInterface( IActivationFactory *iface, REFIID iid, void **out )
{
    struct audio_props_statics *impl = audio_statics_from_IActivationFactory( iface );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IActivationFactory ))
        *out = &impl->IActivationFactory_iface;
    else if (IsEqualGUID( iid, &IID_IAudioEncodingPropertiesStatics ))
        *out = &impl->IAudioEncodingPropertiesStatics_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IInspectable_AddRef( (IInspectable *)*out );
    return S_OK;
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

static HRESULT WINAPI audio_factory_ActivateInstance( IActivationFactory *iface, IInspectable **instance )
{
    TRACE( "iface %p, instance %p.\n", iface, instance );
    return audio_encoding_properties_create( L"", 0, 0, 0, 0, (IAudioEncodingProperties **)instance );
}

static const struct IActivationFactoryVtbl audio_factory_vtbl =
{
    audio_factory_QueryInterface,
    factory_AddRef,
    factory_Release,
    factory_GetIids,
    factory_GetRuntimeClassName,
    factory_GetTrustLevel,
    audio_factory_ActivateInstance,
};

DEFINE_IINSPECTABLE( audio_statics, IAudioEncodingPropertiesStatics, struct audio_props_statics, IActivationFactory_iface )

static HRESULT WINAPI audio_statics_CreateAac( IAudioEncodingPropertiesStatics *iface, UINT32 sample_rate,
        UINT32 channels, UINT32 bitrate, IAudioEncodingProperties **value )
{
    TRACE( "iface %p, sample_rate %u, channels %u, bitrate %u.\n", iface, sample_rate, channels, bitrate );
    return audio_encoding_properties_create( L"AAC", sample_rate, channels, 16, bitrate, value );
}

static HRESULT WINAPI audio_statics_CreateAacAdts( IAudioEncodingPropertiesStatics *iface, UINT32 sample_rate,
        UINT32 channels, UINT32 bitrate, IAudioEncodingProperties **value )
{
    TRACE( "iface %p, sample_rate %u, channels %u, bitrate %u.\n", iface, sample_rate, channels, bitrate );
    return audio_encoding_properties_create( L"AACADTS", sample_rate, channels, 16, bitrate, value );
}

static HRESULT WINAPI audio_statics_CreateMp3( IAudioEncodingPropertiesStatics *iface, UINT32 sample_rate,
        UINT32 channels, UINT32 bitrate, IAudioEncodingProperties **value )
{
    TRACE( "iface %p, sample_rate %u, channels %u, bitrate %u.\n", iface, sample_rate, channels, bitrate );
    return audio_encoding_properties_create( L"MP3", sample_rate, channels, 16, bitrate, value );
}

static HRESULT WINAPI audio_statics_CreatePcm( IAudioEncodingPropertiesStatics *iface, UINT32 sample_rate,
        UINT32 channels, UINT32 bits_per_sample, IAudioEncodingProperties **value )
{
    TRACE( "iface %p, sample_rate %u, channels %u, bits_per_sample %u.\n", iface, sample_rate, channels, bits_per_sample );
    return audio_encoding_properties_create( L"PCM", sample_rate, channels, bits_per_sample,
            sample_rate * channels * bits_per_sample, value );
}

static HRESULT WINAPI audio_statics_CreateWma( IAudioEncodingPropertiesStatics *iface, UINT32 sample_rate,
        UINT32 channels, UINT32 bitrate, IAudioEncodingProperties **value )
{
    TRACE( "iface %p, sample_rate %u, channels %u, bitrate %u.\n", iface, sample_rate, channels, bitrate );
    return audio_encoding_properties_create( L"WMA8", sample_rate, channels, 16, bitrate, value );
}

static const struct IAudioEncodingPropertiesStaticsVtbl audio_statics_vtbl =
{
    audio_statics_QueryInterface,
    audio_statics_AddRef,
    audio_statics_Release,
    audio_statics_GetIids,
    audio_statics_GetRuntimeClassName,
    audio_statics_GetTrustLevel,
    audio_statics_CreateAac,
    audio_statics_CreateAacAdts,
    audio_statics_CreateMp3,
    audio_statics_CreatePcm,
    audio_statics_CreateWma,
};

static struct audio_props_statics audio_props_statics =
{
    {&audio_factory_vtbl},
    {&audio_statics_vtbl},
};

IActivationFactory *audio_encoding_properties_factory = &audio_props_statics.IActivationFactory_iface;

/* MediaEncodingProfile */

struct profile
{
    IMediaEncodingProfile IMediaEncodingProfile_iface;
    LONG ref;
    IAudioEncodingProperties *audio;
    IVideoEncodingProperties *video;
    IContainerEncodingProperties *container;
};

static inline struct profile *impl_from_IMediaEncodingProfile( IMediaEncodingProfile *iface )
{
    return CONTAINING_RECORD( iface, struct profile, IMediaEncodingProfile_iface );
}

static HRESULT WINAPI profile_QueryInterface( IMediaEncodingProfile *iface, REFIID iid, void **out )
{
    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IMediaEncodingProfile ))
    {
        IInspectable_AddRef( (*out = iface) );
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI profile_AddRef( IMediaEncodingProfile *iface )
{
    return InterlockedIncrement( &impl_from_IMediaEncodingProfile( iface )->ref );
}

static ULONG WINAPI profile_Release( IMediaEncodingProfile *iface )
{
    struct profile *impl = impl_from_IMediaEncodingProfile( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        if (impl->audio) IAudioEncodingProperties_Release( impl->audio );
        if (impl->video) IVideoEncodingProperties_Release( impl->video );
        if (impl->container) IContainerEncodingProperties_Release( impl->container );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI profile_GetIids( IMediaEncodingProfile *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p stub!\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI profile_GetRuntimeClassName( IMediaEncodingProfile *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Media.MediaProperties.MediaEncodingProfile";
    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI profile_GetTrustLevel( IMediaEncodingProfile *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

#define DEFINE_PROFILE_PROPERTY( name, field, type )                                                \
static HRESULT WINAPI profile_put_##name( IMediaEncodingProfile *iface, type *value )               \
{                                                                                                   \
    struct profile *impl = impl_from_IMediaEncodingProfile( iface );                                \
    TRACE( "iface %p, value %p.\n", iface, value );                                                 \
    if (value) type##_AddRef( value );                                                              \
    if (impl->field) type##_Release( impl->field );                                                 \
    impl->field = value;                                                                            \
    return S_OK;                                                                                    \
}                                                                                                   \
static HRESULT WINAPI profile_get_##name( IMediaEncodingProfile *iface, type **value )              \
{                                                                                                   \
    struct profile *impl = impl_from_IMediaEncodingProfile( iface );                                \
    if ((*value = impl->field)) type##_AddRef( *value );                                            \
    return S_OK;                                                                                    \
}
DEFINE_PROFILE_PROPERTY( Audio, audio, IAudioEncodingProperties )
DEFINE_PROFILE_PROPERTY( Video, video, IVideoEncodingProperties )
DEFINE_PROFILE_PROPERTY( Container, container, IContainerEncodingProperties )

static const struct IMediaEncodingProfileVtbl profile_vtbl =
{
    profile_QueryInterface,
    profile_AddRef,
    profile_Release,
    profile_GetIids,
    profile_GetRuntimeClassName,
    profile_GetTrustLevel,
    profile_put_Audio,
    profile_get_Audio,
    profile_put_Video,
    profile_get_Video,
    profile_put_Container,
    profile_get_Container,
};

static HRESULT profile_create( const WCHAR *container, const WCHAR *audio_subtype, UINT32 sample_rate,
        UINT32 channels, UINT32 bits_per_sample, UINT32 bitrate, IMediaEncodingProfile **out )
{
    struct profile *impl;
    HRESULT hr = S_OK;

    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->IMediaEncodingProfile_iface.lpVtbl = &profile_vtbl;
    impl->ref = 1;
    if (audio_subtype)
        hr = audio_encoding_properties_create( audio_subtype, sample_rate, channels, bits_per_sample, bitrate, &impl->audio );
    if (SUCCEEDED(hr) && container)
        hr = container_encoding_properties_create( container, &impl->container );
    if (FAILED(hr))
    {
        profile_Release( &impl->IMediaEncodingProfile_iface );
        return hr;
    }
    *out = &impl->IMediaEncodingProfile_iface;
    return S_OK;
}

/* MediaEncodingProfile statics */

struct profile_statics
{
    IActivationFactory IActivationFactory_iface;
    IMediaEncodingProfileStatics IMediaEncodingProfileStatics_iface;
    IMediaEncodingProfileStatics2 IMediaEncodingProfileStatics2_iface;
};

static inline struct profile_statics *profile_statics_from_IActivationFactory( IActivationFactory *iface )
{
    return CONTAINING_RECORD( iface, struct profile_statics, IActivationFactory_iface );
}

static HRESULT WINAPI profile_factory_QueryInterface( IActivationFactory *iface, REFIID iid, void **out )
{
    struct profile_statics *impl = profile_statics_from_IActivationFactory( iface );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IActivationFactory ))
        *out = &impl->IActivationFactory_iface;
    else if (IsEqualGUID( iid, &IID_IMediaEncodingProfileStatics ))
        *out = &impl->IMediaEncodingProfileStatics_iface;
    else if (IsEqualGUID( iid, &IID_IMediaEncodingProfileStatics2 ))
        *out = &impl->IMediaEncodingProfileStatics2_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IInspectable_AddRef( (IInspectable *)*out );
    return S_OK;
}

static HRESULT WINAPI profile_factory_ActivateInstance( IActivationFactory *iface, IInspectable **instance )
{
    TRACE( "iface %p, instance %p.\n", iface, instance );
    return profile_create( NULL, NULL, 0, 0, 0, 0, (IMediaEncodingProfile **)instance );
}

static const struct IActivationFactoryVtbl profile_factory_vtbl =
{
    profile_factory_QueryInterface,
    factory_AddRef,
    factory_Release,
    factory_GetIids,
    factory_GetRuntimeClassName,
    factory_GetTrustLevel,
    profile_factory_ActivateInstance,
};

/* Audio formats by quality, as Windows gives them. */
static UINT32 quality_rate( AudioEncodingQuality quality )
{
    return quality == AudioEncodingQuality_Low ? 22050 : 44100;
}

static UINT32 quality_channels( AudioEncodingQuality quality )
{
    return quality == AudioEncodingQuality_Low ? 1 : 2;
}

static UINT32 quality_bitrate( AudioEncodingQuality quality )
{
    switch (quality)
    {
    case AudioEncodingQuality_Low: return 96000;
    case AudioEncodingQuality_Medium: return 128000;
    default: return 192000;
    }
}

DEFINE_IINSPECTABLE( profile_statics, IMediaEncodingProfileStatics, struct profile_statics, IActivationFactory_iface )

static HRESULT WINAPI profile_statics_CreateM4a( IMediaEncodingProfileStatics *iface, AudioEncodingQuality quality,
        IMediaEncodingProfile **value )
{
    TRACE( "iface %p, quality %d.\n", iface, quality );
    return profile_create( L"MPEG4", L"AAC", quality_rate( quality ), quality_channels( quality ), 16,
            quality_bitrate( quality ), value );
}

static HRESULT WINAPI profile_statics_CreateMp3( IMediaEncodingProfileStatics *iface, AudioEncodingQuality quality,
        IMediaEncodingProfile **value )
{
    TRACE( "iface %p, quality %d.\n", iface, quality );
    return profile_create( L"MP3", L"MP3", quality_rate( quality ), quality_channels( quality ), 16,
            quality_bitrate( quality ), value );
}

static HRESULT WINAPI profile_statics_CreateWma( IMediaEncodingProfileStatics *iface, AudioEncodingQuality quality,
        IMediaEncodingProfile **value )
{
    TRACE( "iface %p, quality %d.\n", iface, quality );
    return profile_create( L"ASF", L"WMA8", quality_rate( quality ), quality_channels( quality ), 16,
            quality_bitrate( quality ), value );
}

static HRESULT WINAPI profile_statics_CreateMp4( IMediaEncodingProfileStatics *iface, VideoEncodingQuality quality,
        IMediaEncodingProfile **value )
{
    FIXME( "iface %p, quality %d: no video properties.\n", iface, quality );
    return profile_create( L"MPEG4", L"AAC", 48000, 2, 16, 192000, value );
}

static HRESULT WINAPI profile_statics_CreateWmv( IMediaEncodingProfileStatics *iface, VideoEncodingQuality quality,
        IMediaEncodingProfile **value )
{
    FIXME( "iface %p, quality %d: no video properties.\n", iface, quality );
    return profile_create( L"ASF", L"WMA8", 48000, 2, 16, 192000, value );
}

static HRESULT WINAPI profile_statics_CreateFromFileAsync( IMediaEncodingProfileStatics *iface, IInspectable *file,
        IInspectable **operation )
{
    FIXME( "iface %p, file %p, operation %p stub!\n", iface, file, operation );
    *operation = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI profile_statics_CreateFromStreamAsync( IMediaEncodingProfileStatics *iface, IInspectable *stream,
        IInspectable **operation )
{
    FIXME( "iface %p, stream %p, operation %p stub!\n", iface, stream, operation );
    *operation = NULL;
    return E_NOTIMPL;
}

static const struct IMediaEncodingProfileStaticsVtbl profile_statics_vtbl =
{
    profile_statics_QueryInterface,
    profile_statics_AddRef,
    profile_statics_Release,
    profile_statics_GetIids,
    profile_statics_GetRuntimeClassName,
    profile_statics_GetTrustLevel,
    profile_statics_CreateM4a,
    profile_statics_CreateMp3,
    profile_statics_CreateWma,
    profile_statics_CreateMp4,
    profile_statics_CreateWmv,
    profile_statics_CreateFromFileAsync,
    profile_statics_CreateFromStreamAsync,
};

DEFINE_IINSPECTABLE( profile_statics2, IMediaEncodingProfileStatics2, struct profile_statics, IActivationFactory_iface )

static HRESULT WINAPI profile_statics2_CreateWav( IMediaEncodingProfileStatics2 *iface, AudioEncodingQuality quality,
        IMediaEncodingProfile **value )
{
    UINT32 rate = quality_rate( quality ), channels = quality_channels( quality );

    TRACE( "iface %p, quality %d.\n", iface, quality );
    return profile_create( L"WAVE", L"PCM", rate, channels, 16, rate * channels * 16, value );
}

static HRESULT WINAPI profile_statics2_CreateAvi( IMediaEncodingProfileStatics2 *iface, VideoEncodingQuality quality,
        IMediaEncodingProfile **value )
{
    FIXME( "iface %p, quality %d: no video properties.\n", iface, quality );
    return profile_create( L"AVI", L"PCM", 48000, 2, 16, 48000 * 2 * 16, value );
}

static const struct IMediaEncodingProfileStatics2Vtbl profile_statics2_vtbl =
{
    profile_statics2_QueryInterface,
    profile_statics2_AddRef,
    profile_statics2_Release,
    profile_statics2_GetIids,
    profile_statics2_GetRuntimeClassName,
    profile_statics2_GetTrustLevel,
    profile_statics2_CreateWav,
    profile_statics2_CreateAvi,
};

static struct profile_statics profile_statics =
{
    {&profile_factory_vtbl},
    {&profile_statics_vtbl},
    {&profile_statics2_vtbl},
};

IActivationFactory *media_encoding_profile_factory = &profile_statics.IActivationFactory_iface;
