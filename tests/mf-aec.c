/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Drive the Voice Capture DSP (CWMAudioAEC) as PowerPoint's screen recorder
 * does: filter mode with noise suppression and gain control, 48 kHz stereo
 * float in, 16 kHz mono 16-bit out, one 20 ms input buffer (its time flagged
 * but zero) and then one read into a 20 ms output buffer, for three seconds.
 * Every input must be accepted and all the audio must come out.
 *
 * Build: winegcc -b x86_64-windows -mconsole -o mf-aec.exe mf-aec.c -lole32 -lmsdmo -ldmoguids -luuid
 */
#define COBJMACROS
#include <windows.h>
#include <mmreg.h>
#include <dmo.h>
#include <propsys.h>
#include <stdio.h>
#include <initguid.h>
#include <uuids.h>

DEFINE_GUID(CLSID_AEC, 0x745057c7, 0xf353, 0x4f2d, 0xa7, 0xee, 0x58, 0x43, 0x44, 0x77, 0x73, 0x0e);
static const PROPERTYKEY key_source_mode = {{0x6f52c567, 0x0360, 0x4bd2, {0x96, 0x17, 0xcc, 0xbf, 0x14, 0x21, 0xc9, 0x39}}, 3};
static const PROPERTYKEY key_system_mode = {{0x6f52c567, 0x0360, 0x4bd2, {0x96, 0x17, 0xcc, 0xbf, 0x14, 0x21, 0xc9, 0x39}}, 2};
#define SINGLE_CHANNEL_NSAGC 5

struct buffer
{
    IMediaBuffer IMediaBuffer_iface;
    LONG ref;
    DWORD length, max;
    BYTE data[0x10000];
};

static struct buffer *impl(IMediaBuffer *iface) { return CONTAINING_RECORD(iface, struct buffer, IMediaBuffer_iface); }
static HRESULT WINAPI buffer_QueryInterface(IMediaBuffer *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IMediaBuffer))
    {
        IMediaBuffer_AddRef((IMediaBuffer *)(*out = iface));
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI buffer_AddRef(IMediaBuffer *iface) { return InterlockedIncrement(&impl(iface)->ref); }
static ULONG WINAPI buffer_Release(IMediaBuffer *iface) { return InterlockedDecrement(&impl(iface)->ref); }
static HRESULT WINAPI buffer_SetLength(IMediaBuffer *iface, DWORD length)
{
    if (length > impl(iface)->max) return E_INVALIDARG;
    impl(iface)->length = length;
    return S_OK;
}
static HRESULT WINAPI buffer_GetMaxLength(IMediaBuffer *iface, DWORD *max) { *max = impl(iface)->max; return S_OK; }
static HRESULT WINAPI buffer_GetBufferAndLength(IMediaBuffer *iface, BYTE **data, DWORD *length)
{
    if (data) *data = impl(iface)->data;
    if (length) *length = impl(iface)->length;
    return S_OK;
}
static IMediaBufferVtbl buffer_vtbl =
{
    buffer_QueryInterface, buffer_AddRef, buffer_Release,
    buffer_SetLength, buffer_GetMaxLength, buffer_GetBufferAndLength,
};

static void set_type(DMO_MEDIA_TYPE *mt, WAVEFORMATEX *wfx, const GUID *subtype)
{
    memset(mt, 0, sizeof(*mt));
    mt->majortype = MEDIATYPE_Audio;
    mt->subtype = *subtype;
    mt->formattype = FORMAT_WaveFormatEx;
    mt->bFixedSizeSamples = TRUE;
    mt->lSampleSize = wfx->nBlockAlign;
    mt->cbFormat = sizeof(*wfx);
    mt->pbFormat = (BYTE *)wfx;
}

int main(void)
{
    WAVEFORMATEX in = {WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 48000 * 8, 8, 32, 0};
    WAVEFORMATEX out = {WAVE_FORMAT_PCM, 1, 16000, 32000, 2, 16, 0};
    static struct buffer input = {{&buffer_vtbl}, 1}, output = {{&buffer_vtbl}, 1};
    REFERENCE_TIME produced = 0;
    DWORD size, alignment, status, i, n, refused = 0;
    IPropertyStore *props;
    IMediaObject *dmo;
    DMO_MEDIA_TYPE mt;
    PROPVARIANT var;
    HRESULT hr;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr = CoCreateInstance(&CLSID_AEC, NULL, CLSCTX_INPROC_SERVER, &IID_IMediaObject, (void **)&dmo)))
    {
        printf("FAIL: CWMAudioAEC not available: %#lx\n", hr);
        return 1;
    }
    IMediaObject_QueryInterface(dmo, &IID_IPropertyStore, (void **)&props);
    PropVariantInit(&var);
    var.vt = VT_BOOL;
    var.boolVal = VARIANT_FALSE;
    IPropertyStore_SetValue(props, &key_source_mode, &var);
    var.vt = VT_I4;
    var.lVal = SINGLE_CHANNEL_NSAGC;
    IPropertyStore_SetValue(props, &key_system_mode, &var);

    set_type(&mt, &in, &MEDIASUBTYPE_IEEE_FLOAT);
    if (FAILED(hr = IMediaObject_SetInputType(dmo, 0, &mt, 0))) { printf("FAIL: SetInputType %#lx\n", hr); return 1; }
    set_type(&mt, &out, &MEDIASUBTYPE_PCM);
    if (FAILED(hr = IMediaObject_SetOutputType(dmo, 0, &mt, 0))) { printf("FAIL: SetOutputType %#lx\n", hr); return 1; }
    IMediaObject_GetOutputSizeInfo(dmo, 0, &size, &alignment);
    /* The recorder's output buffers hold just what one input buffer makes. */
    output.max = 640;
    input.max = sizeof(input.data);
    IMediaObject_AllocateStreamingResources(dmo);

    for (i = 0; i < 150; i++)
    {
        DMO_OUTPUT_DATA_BUFFER data = {&output.IMediaBuffer_iface};
        float *samples = (float *)input.data;

        for (n = 0; n < 960 * 2; n++) samples[n] = 0.25f * ((n / 2 + i * 960) % 109 < 55 ? 1 : -1);
        input.length = 960 * 8;
        /* The recorder flags times on its buffers but leaves them zero. */
        hr = IMediaObject_ProcessInput(dmo, 0, &input.IMediaBuffer_iface,
                                       DMO_INPUT_DATA_BUFFERF_TIME | DMO_INPUT_DATA_BUFFERF_TIMELENGTH, 0, 0);
        if (hr != S_OK) refused++;

        output.length = 0;
        hr = IMediaObject_ProcessOutput(dmo, 0, 1, &data, &status);
        if (hr == S_OK && output.length)
        {
            produced += (REFERENCE_TIME)output.length * 10000000 / out.nAvgBytesPerSec;
        }
    }

    printf("inputs refused %lu of 150, output %.3f s of 3.000 s\n", refused, produced / 1e7);
    IMediaObject_FreeStreamingResources(dmo);
    IPropertyStore_Release(props);
    IMediaObject_Release(dmo);
    /* The resampler may keep a few milliseconds until it is drained. */
    if (refused || produced < 29000000 || produced > 30100000)
    {
        printf("FAIL\n");
        return 1;
    }
    printf("PASS\n");
    return 0;
}
