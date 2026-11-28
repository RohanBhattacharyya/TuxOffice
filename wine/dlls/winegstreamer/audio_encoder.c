/* AAC Encoder Transform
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

/* Encodes 16-bit PCM to raw AAC-LC as the Microsoft AAC encoder does: the
 * output type is set first and the input type must match its rate and
 * channels. PowerPoint records narration through it. */

#include "gst_private.h"

#include "mfapi.h"
#include "mferror.h"
#include "mfobjects.h"
#include "mftransform.h"
#include "mmreg.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(mfplat);
WINE_DECLARE_DEBUG_CHANNEL(winediag);

static const UINT32 aac_rates[] = {44100, 48000};
static const UINT32 aac_channels[] = {1, 2};
static const UINT32 aac_byte_rates[] = {12000, 16000, 20000, 24000};

struct audio_encoder
{
    IMFTransform IMFTransform_iface;
    LONG refcount;

    IMFMediaType *input_type;
    IMFMediaType *output_type;
    MFT_OUTPUT_STREAM_INFO output_info;

    wg_transform_t wg_transform;
    struct wg_transform_attrs wg_transform_attrs;
    struct wg_sample_queue *wg_sample_queue;
};

static inline struct audio_encoder *impl_from_IMFTransform(IMFTransform *iface)
{
    return CONTAINING_RECORD(iface, struct audio_encoder, IMFTransform_iface);
}

static BOOL in_list(UINT32 value, const UINT32 *list, unsigned int count)
{
    unsigned int i;
    for (i = 0; i < count; ++i) if (list[i] == value) return TRUE;
    return FALSE;
}

/* HEAACWAVEINFO after its WAVEFORMATEX, then the AudioSpecificConfig of AAC-LC. */
static void aac_user_data(UINT32 rate, UINT32 channels, BYTE data[14])
{
    static const UINT32 rates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000};
    unsigned int index;
    UINT16 config;

    for (index = 0; index < ARRAY_SIZE(rates) - 1; ++index) if (rates[index] == rate) break;
    config = 2 << 11 | index << 7 | channels << 3;
    memset(data, 0, 14);
    data[2] = 0x29; /* wAudioProfileLevelIndication */
    data[12] = config >> 8;
    data[13] = config & 0xff;
}

static HRESULT create_output_type(UINT32 rate, UINT32 channels, UINT32 byte_rate, IMFMediaType **out)
{
    IMFMediaType *type;
    BYTE user_data[14];
    HRESULT hr;

    if (FAILED(hr = MFCreateMediaType(&type))) return hr;
    aac_user_data(rate, channels, user_data);
    IMFMediaType_SetGUID(type, &MF_MT_AM_FORMAT_TYPE, &FORMAT_WaveFormatEx);
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFAudioFormat_AAC);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, channels);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 1);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, byte_rate);
    IMFMediaType_SetUINT32(type, &MF_MT_AVG_BITRATE, byte_rate * 8);
    IMFMediaType_SetUINT32(type, &MF_MT_COMPRESSED, 1);
    IMFMediaType_SetUINT32(type, &MF_MT_FIXED_SIZE_SAMPLES, 0);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_PREFER_WAVEFORMATEX, 1);
    IMFMediaType_SetUINT32(type, &MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);
    IMFMediaType_SetUINT32(type, &MF_MT_AAC_PAYLOAD_TYPE, 0);
    IMFMediaType_SetBlob(type, &MF_MT_USER_DATA, user_data, sizeof(user_data));
    *out = type;
    return S_OK;
}

static HRESULT create_input_type(UINT32 rate, UINT32 channels, IMFMediaType **out)
{
    IMFMediaType *type;
    HRESULT hr;

    if (FAILED(hr = MFCreateMediaType(&type))) return hr;
    IMFMediaType_SetGUID(type, &MF_MT_AM_FORMAT_TYPE, &FORMAT_WaveFormatEx);
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, channels);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, channels * 2);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * channels * 2);
    IMFMediaType_SetUINT32(type, &MF_MT_AVG_BITRATE, rate * channels * 16);
    IMFMediaType_SetUINT32(type, &MF_MT_COMPRESSED, 0);
    IMFMediaType_SetUINT32(type, &MF_MT_FIXED_SIZE_SAMPLES, 1);
    IMFMediaType_SetUINT32(type, &MF_MT_ALL_SAMPLES_INDEPENDENT, 1);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_PREFER_WAVEFORMATEX, 1);
    *out = type;
    return S_OK;
}

static void encoder_destroy_transform(struct audio_encoder *encoder)
{
    if (encoder->wg_transform)
    {
        wg_transform_destroy(encoder->wg_transform);
        encoder->wg_transform = 0;
    }
}

static HRESULT encoder_create_transform(struct audio_encoder *encoder)
{
    IMFMediaType *output_type;
    BYTE user_data[14];
    UINT32 rate, channels;
    HRESULT hr;

    encoder_destroy_transform(encoder);

    /* The encoder writes its own codec data; asking GStreamer for ours would
     * only keep the caps from matching. Keep the HEAACWAVEINFO fields alone. */
    if (FAILED(hr = MFCreateMediaType(&output_type))) return hr;
    IMFMediaType_CopyAllItems(encoder->output_type, (IMFAttributes *)output_type);
    IMFMediaType_GetUINT32(output_type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    IMFMediaType_GetUINT32(output_type, &MF_MT_AUDIO_NUM_CHANNELS, &channels);
    aac_user_data(rate, channels, user_data);
    IMFMediaType_SetBlob(output_type, &MF_MT_USER_DATA, user_data, 12);
    hr = wg_transform_create_mf(encoder->input_type, output_type, &encoder->wg_transform_attrs,
            &encoder->wg_transform);
    IMFMediaType_Release(output_type);
    return hr;
}

static HRESULT WINAPI transform_QueryInterface(IMFTransform *iface, REFIID iid, void **out)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);

    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    if (IsEqualGUID(iid, &IID_IMFTransform) || IsEqualGUID(iid, &IID_IUnknown))
    {
        *out = &encoder->IMFTransform_iface;
        IUnknown_AddRef((IUnknown *)*out);
        return S_OK;
    }
    *out = NULL;
    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(iid));
    return E_NOINTERFACE;
}

static ULONG WINAPI transform_AddRef(IMFTransform *iface)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);
    ULONG refcount = InterlockedIncrement(&encoder->refcount);
    TRACE("iface %p increasing refcount to %lu.\n", encoder, refcount);
    return refcount;
}

static ULONG WINAPI transform_Release(IMFTransform *iface)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);
    ULONG refcount = InterlockedDecrement(&encoder->refcount);

    TRACE("iface %p decreasing refcount to %lu.\n", encoder, refcount);

    if (!refcount)
    {
        if (encoder->input_type) IMFMediaType_Release(encoder->input_type);
        if (encoder->output_type) IMFMediaType_Release(encoder->output_type);
        encoder_destroy_transform(encoder);
        wg_sample_queue_destroy(encoder->wg_sample_queue);
        free(encoder);
    }
    return refcount;
}

static HRESULT WINAPI transform_GetStreamLimits(IMFTransform *iface, DWORD *input_minimum,
        DWORD *input_maximum, DWORD *output_minimum, DWORD *output_maximum)
{
    TRACE("iface %p.\n", iface);
    *input_minimum = *input_maximum = *output_minimum = *output_maximum = 1;
    return S_OK;
}

static HRESULT WINAPI transform_GetStreamCount(IMFTransform *iface, DWORD *inputs, DWORD *outputs)
{
    TRACE("iface %p, inputs %p, outputs %p.\n", iface, inputs, outputs);
    *inputs = *outputs = 1;
    return S_OK;
}

static HRESULT WINAPI transform_GetStreamIDs(IMFTransform *iface, DWORD input_size, DWORD *inputs,
        DWORD output_size, DWORD *outputs)
{
    TRACE("iface %p.\n", iface);
    return E_NOTIMPL;
}

static HRESULT WINAPI transform_GetInputStreamInfo(IMFTransform *iface, DWORD id, MFT_INPUT_STREAM_INFO *info)
{
    TRACE("iface %p, id %#lx, info %p.\n", iface, id, info);
    memset(info, 0, sizeof(*info));
    return S_OK;
}

static HRESULT WINAPI transform_GetOutputStreamInfo(IMFTransform *iface, DWORD id, MFT_OUTPUT_STREAM_INFO *info)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);

    TRACE("iface %p, id %#lx, info %p.\n", iface, id, info);
    *info = encoder->output_info;
    return S_OK;
}

static HRESULT WINAPI transform_GetAttributes(IMFTransform *iface, IMFAttributes **attributes)
{
    TRACE("iface %p, attributes %p.\n", iface, attributes);
    return E_NOTIMPL;
}

static HRESULT WINAPI transform_GetInputStreamAttributes(IMFTransform *iface, DWORD id, IMFAttributes **attributes)
{
    TRACE("iface %p, id %#lx, attributes %p.\n", iface, id, attributes);
    return E_NOTIMPL;
}

static HRESULT WINAPI transform_GetOutputStreamAttributes(IMFTransform *iface, DWORD id, IMFAttributes **attributes)
{
    TRACE("iface %p, id %#lx, attributes %p.\n", iface, id, attributes);
    return E_NOTIMPL;
}

static HRESULT WINAPI transform_DeleteInputStream(IMFTransform *iface, DWORD id)
{
    TRACE("iface %p, id %#lx.\n", iface, id);
    return E_NOTIMPL;
}

static HRESULT WINAPI transform_AddInputStreams(IMFTransform *iface, DWORD streams, DWORD *ids)
{
    TRACE("iface %p, streams %lu, ids %p.\n", iface, streams, ids);
    return E_NOTIMPL;
}

static HRESULT WINAPI transform_GetInputAvailableType(IMFTransform *iface, DWORD id, DWORD index,
        IMFMediaType **type)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);
    UINT32 rate, channels;

    TRACE("iface %p, id %#lx, index %#lx, type %p.\n", iface, id, index, type);

    *type = NULL;
    if (!encoder->output_type) return MF_E_TRANSFORM_TYPE_NOT_SET;
    if (index) return MF_E_NO_MORE_TYPES;
    IMFMediaType_GetUINT32(encoder->output_type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    IMFMediaType_GetUINT32(encoder->output_type, &MF_MT_AUDIO_NUM_CHANNELS, &channels);
    return create_input_type(rate, channels, type);
}

static HRESULT WINAPI transform_GetOutputAvailableType(IMFTransform *iface, DWORD id,
        DWORD index, IMFMediaType **type)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);
    UINT32 rate, channels, count = ARRAY_SIZE(aac_byte_rates);

    TRACE("iface %p, id %#lx, index %#lx, type %p.\n", iface, id, index, type);

    *type = NULL;
    /* With an input type, only the bit rate is left to choose. */
    if (encoder->input_type)
    {
        IMFMediaType_GetUINT32(encoder->input_type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        IMFMediaType_GetUINT32(encoder->input_type, &MF_MT_AUDIO_NUM_CHANNELS, &channels);
        if (index >= count) return MF_E_NO_MORE_TYPES;
        return create_output_type(rate, channels, aac_byte_rates[index], type);
    }
    if (index >= ARRAY_SIZE(aac_rates) * ARRAY_SIZE(aac_channels) * count) return MF_E_NO_MORE_TYPES;
    return create_output_type(aac_rates[index / count / ARRAY_SIZE(aac_channels)],
            aac_channels[index / count % ARRAY_SIZE(aac_channels)], aac_byte_rates[index % count], type);
}

static HRESULT WINAPI transform_SetInputType(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);
    UINT32 rate, channels, bits, out_rate, out_channels;
    GUID major, subtype;
    HRESULT hr;

    TRACE("iface %p, id %#lx, type %p, flags %#lx.\n", iface, id, type, flags);

    if (!type)
    {
        if (encoder->input_type) IMFMediaType_Release(encoder->input_type);
        encoder->input_type = NULL;
        encoder_destroy_transform(encoder);
        return S_OK;
    }

    if (FAILED(IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &major))
            || FAILED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype)))
        return MF_E_ATTRIBUTENOTFOUND;
    if (!IsEqualGUID(&major, &MFMediaType_Audio) || !IsEqualGUID(&subtype, &MFAudioFormat_PCM))
        return MF_E_INVALIDMEDIATYPE;
    if (FAILED(IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate))
            || FAILED(IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &channels))
            || FAILED(IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits)))
        return MF_E_ATTRIBUTENOTFOUND;
    if (bits != 16 || !in_list(rate, aac_rates, ARRAY_SIZE(aac_rates))
            || !in_list(channels, aac_channels, ARRAY_SIZE(aac_channels)))
        return MF_E_INVALIDMEDIATYPE;
    if (!encoder->output_type) return MF_E_TRANSFORM_TYPE_NOT_SET;
    IMFMediaType_GetUINT32(encoder->output_type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &out_rate);
    IMFMediaType_GetUINT32(encoder->output_type, &MF_MT_AUDIO_NUM_CHANNELS, &out_channels);
    /* The encoder neither resamples nor remixes. */
    if (rate != out_rate || channels != out_channels) return MF_E_INVALIDMEDIATYPE;

    if (flags & MFT_SET_TYPE_TEST_ONLY) return S_OK;

    if (encoder->input_type) IMFMediaType_Release(encoder->input_type);
    create_input_type(rate, channels, &encoder->input_type);
    if (FAILED(hr = encoder_create_transform(encoder)))
    {
        ERR("Failed to create the GStreamer transform, hr %#lx.\n", hr);
        IMFMediaType_Release(encoder->input_type);
        encoder->input_type = NULL;
    }
    return hr;
}

static HRESULT WINAPI transform_SetOutputType(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);
    UINT32 rate, channels, bits, byte_rate, payload;
    GUID major, subtype;

    TRACE("iface %p, id %#lx, type %p, flags %#lx.\n", iface, id, type, flags);

    if (!type)
    {
        if (encoder->output_type) IMFMediaType_Release(encoder->output_type);
        encoder->output_type = NULL;
        memset(&encoder->output_info, 0, sizeof(encoder->output_info));
        encoder_destroy_transform(encoder);
        return S_OK;
    }

    if (FAILED(IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &major))
            || FAILED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype)))
        return MF_E_ATTRIBUTENOTFOUND;
    if (!IsEqualGUID(&major, &MFMediaType_Audio) || !IsEqualGUID(&subtype, &MFAudioFormat_AAC))
        return MF_E_INVALIDMEDIATYPE;
    if (FAILED(IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate))
            || FAILED(IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &channels))
            || FAILED(IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits))
            || FAILED(IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &byte_rate)))
        return MF_E_ATTRIBUTENOTFOUND;
    if (bits != 16 || !in_list(rate, aac_rates, ARRAY_SIZE(aac_rates))
            || !in_list(channels, aac_channels, ARRAY_SIZE(aac_channels))
            || !in_list(byte_rate, aac_byte_rates, ARRAY_SIZE(aac_byte_rates)))
        return MF_E_INVALIDMEDIATYPE;
    if (SUCCEEDED(IMFMediaType_GetUINT32(type, &MF_MT_AAC_PAYLOAD_TYPE, &payload)) && payload)
        return MF_E_INVALIDMEDIATYPE;

    if (flags & MFT_SET_TYPE_TEST_ONLY) return S_OK;

    if (encoder->input_type) IMFMediaType_Release(encoder->input_type);
    encoder->input_type = NULL;
    encoder_destroy_transform(encoder);
    if (encoder->output_type) IMFMediaType_Release(encoder->output_type);
    create_output_type(rate, channels, byte_rate, &encoder->output_type);
    /* An AAC frame of 1024 samples, with room to spare. */
    encoder->output_info.cbSize = 0x600;
    return S_OK;
}

static HRESULT WINAPI transform_GetInputCurrentType(IMFTransform *iface, DWORD id, IMFMediaType **type)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);
    HRESULT hr;

    TRACE("iface %p, id %#lx, type %p.\n", iface, id, type);

    if (!encoder->input_type) return MF_E_TRANSFORM_TYPE_NOT_SET;
    if (FAILED(hr = MFCreateMediaType(type))) return hr;
    return IMFMediaType_CopyAllItems(encoder->input_type, (IMFAttributes *)*type);
}

static HRESULT WINAPI transform_GetOutputCurrentType(IMFTransform *iface, DWORD id, IMFMediaType **type)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);
    HRESULT hr;

    TRACE("iface %p, id %#lx, type %p.\n", iface, id, type);

    if (!encoder->output_type) return MF_E_TRANSFORM_TYPE_NOT_SET;
    if (FAILED(hr = MFCreateMediaType(type))) return hr;
    return IMFMediaType_CopyAllItems(encoder->output_type, (IMFAttributes *)*type);
}

static HRESULT WINAPI transform_GetInputStatus(IMFTransform *iface, DWORD id, DWORD *flags)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);

    TRACE("iface %p, id %#lx, flags %p.\n", iface, id, flags);

    if (!encoder->wg_transform) return MF_E_TRANSFORM_TYPE_NOT_SET;
    *flags = MFT_INPUT_STATUS_ACCEPT_DATA;
    return S_OK;
}

static HRESULT WINAPI transform_GetOutputStatus(IMFTransform *iface, DWORD *flags)
{
    TRACE("iface %p, flags %p.\n", iface, flags);
    return E_NOTIMPL;
}

static HRESULT WINAPI transform_SetOutputBounds(IMFTransform *iface, LONGLONG lower, LONGLONG upper)
{
    TRACE("iface %p, lower %I64d, upper %I64d.\n", iface, lower, upper);
    return E_NOTIMPL;
}

static HRESULT WINAPI transform_ProcessEvent(IMFTransform *iface, DWORD id, IMFMediaEvent *event)
{
    TRACE("iface %p, id %#lx, event %p.\n", iface, id, event);
    return E_NOTIMPL;
}

static HRESULT WINAPI transform_ProcessMessage(IMFTransform *iface, MFT_MESSAGE_TYPE message, ULONG_PTR param)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);

    TRACE("iface %p, message %#x, param %Ix.\n", iface, message, param);

    switch (message)
    {
    case MFT_MESSAGE_COMMAND_DRAIN:
        if (!encoder->wg_transform) return MF_E_TRANSFORM_TYPE_NOT_SET;
        return wg_transform_drain(encoder->wg_transform);

    case MFT_MESSAGE_COMMAND_FLUSH:
        if (!encoder->wg_transform) return MF_E_TRANSFORM_TYPE_NOT_SET;
        return wg_transform_flush(encoder->wg_transform);

    default:
        return S_OK;
    }
}

static HRESULT WINAPI transform_ProcessInput(IMFTransform *iface, DWORD id, IMFSample *sample, DWORD flags)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);

    TRACE("iface %p, id %#lx, sample %p, flags %#lx.\n", iface, id, sample, flags);

    if (!encoder->wg_transform) return MF_E_TRANSFORM_TYPE_NOT_SET;
    return wg_transform_push_mf(encoder->wg_transform, sample, encoder->wg_sample_queue);
}

static HRESULT WINAPI transform_ProcessOutput(IMFTransform *iface, DWORD flags, DWORD count,
        MFT_OUTPUT_DATA_BUFFER *samples, DWORD *status)
{
    struct audio_encoder *encoder = impl_from_IMFTransform(iface);
    HRESULT hr;

    TRACE("iface %p, flags %#lx, count %lu, samples %p, status %p.\n", iface, flags, count, samples, status);

    if (count != 1) return E_INVALIDARG;
    if (!encoder->wg_transform) return MF_E_TRANSFORM_TYPE_NOT_SET;
    if (!samples->pSample) return E_INVALIDARG;

    *status = samples->dwStatus = 0;
    if (SUCCEEDED(hr = wg_transform_read_mf(encoder->wg_transform, samples->pSample, 0, &samples->dwStatus, NULL)))
        wg_sample_queue_flush(encoder->wg_sample_queue, false);
    return hr;
}

static const IMFTransformVtbl transform_vtbl =
{
    transform_QueryInterface,
    transform_AddRef,
    transform_Release,
    transform_GetStreamLimits,
    transform_GetStreamCount,
    transform_GetStreamIDs,
    transform_GetInputStreamInfo,
    transform_GetOutputStreamInfo,
    transform_GetAttributes,
    transform_GetInputStreamAttributes,
    transform_GetOutputStreamAttributes,
    transform_DeleteInputStream,
    transform_AddInputStreams,
    transform_GetInputAvailableType,
    transform_GetOutputAvailableType,
    transform_SetInputType,
    transform_SetOutputType,
    transform_GetInputCurrentType,
    transform_GetOutputCurrentType,
    transform_GetInputStatus,
    transform_GetOutputStatus,
    transform_SetOutputBounds,
    transform_ProcessEvent,
    transform_ProcessMessage,
    transform_ProcessInput,
    transform_ProcessOutput,
};

HRESULT aac_encoder_create(REFIID riid, void **out)
{
    static const WAVEFORMATEX input_format =
    {
        .wFormatTag = WAVE_FORMAT_PCM, .nChannels = 2, .nSamplesPerSec = 44100, .wBitsPerSample = 16,
        .nBlockAlign = 4, .nAvgBytesPerSec = 44100 * 4,
    };
    static const HEAACWAVEINFO output_format =
    {
        .wfx =
        {
            .wFormatTag = WAVE_FORMAT_MPEG_HEAAC, .nChannels = 2, .nSamplesPerSec = 44100,
            .wBitsPerSample = 16, .nBlockAlign = 1, .nAvgBytesPerSec = 16000,
            .cbSize = sizeof(HEAACWAVEINFO) - sizeof(WAVEFORMATEX),
        },
        .wAudioProfileLevelIndication = 0x29,
    };
    struct audio_encoder *encoder;
    HRESULT hr;

    TRACE("riid %s, out %p.\n", debugstr_guid(riid), out);

    if (FAILED(hr = check_audio_transform_support(&input_format, &output_format.wfx)))
    {
        ERR_(winediag)("GStreamer doesn't support AAC encoding, please install appropriate plugins\n");
        return hr;
    }

    if (!(encoder = calloc(1, sizeof(*encoder)))) return E_OUTOFMEMORY;
    encoder->IMFTransform_iface.lpVtbl = &transform_vtbl;
    encoder->refcount = 1;
    encoder->wg_transform_attrs.input_queue_length = 15;
    if (FAILED(hr = wg_sample_queue_create(&encoder->wg_sample_queue)))
    {
        free(encoder);
        return hr;
    }

    TRACE("Created AAC encoder transform %p.\n", &encoder->IMFTransform_iface);
    hr = IMFTransform_QueryInterface(&encoder->IMFTransform_iface, riid, out);
    IMFTransform_Release(&encoder->IMFTransform_iface);
    return hr;
}
