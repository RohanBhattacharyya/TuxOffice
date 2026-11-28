/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Records the way PowerPoint's Record tab does: the first camera and microphone
 * through one aggregate source, written by a sink writer to an MP4 file with
 * H.264 video and AAC audio. Without an AAC encoder the recording was dropped
 * when it stopped.
 *
 * usage: mf-record.exe OUTPUT.mp4|OUTPUT.m4a [SECONDS [AAC_RATE]]
 *        AAC_RATE 44100 resamples the 48 kHz microphone, as PowerPoint does.
 *
 * Prints PASS or FAIL lines. Uses Media Foundation only. */
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdio.h>
#include <stdlib.h>

static int failures;

static void check(const char *what, BOOL ok, HRESULT hr)
{
    printf("%s %s (hr %#lx)\n", ok ? "PASS" : "FAIL", what, hr);
    if (!ok) failures++;
}

static HRESULT device_source(const GUID *kind, IMFMediaSource **source)
{
    IMFAttributes *attributes;
    IMFActivate **devices = NULL;
    UINT32 count = 0, i;
    HRESULT hr;

    MFCreateAttributes(&attributes, 1);
    IMFAttributes_SetGUID(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, kind);
    hr = MFEnumDeviceSources(attributes, &devices, &count);
    IMFAttributes_Release(attributes);
    if (FAILED(hr)) return hr;
    if (!count) return MF_E_NOT_FOUND;
    hr = IMFActivate_ActivateObject(devices[0], &IID_IMFMediaSource, (void **)source);
    for (i = 0; i < count; ++i) IMFActivate_Release(devices[i]);
    CoTaskMemFree(devices);
    return hr;
}

/* An AAC type from the encoders, as PowerPoint picks one. */
static HRESULT aac_type(UINT32 rate, UINT32 channels, IMFMediaType **out)
{
    IMFCollection *types;
    DWORD count = 0, i;
    IUnknown *element;
    UINT32 value;
    HRESULT hr;

    *out = NULL;
    if (FAILED(hr = MFTranscodeGetAudioOutputAvailableTypes(&MFAudioFormat_AAC, MFT_ENUM_FLAG_ALL, NULL, &types)))
        return hr;
    IMFCollection_GetElementCount(types, &count);
    printf("AAC encoder offers %lu types\n", count);
    for (i = 0; i < count && !*out; ++i)
    {
        IMFMediaType *type;

        IMFCollection_GetElement(types, i, &element);
        IUnknown_QueryInterface(element, &IID_IMFMediaType, (void **)&type);
        IUnknown_Release(element);
        if (SUCCEEDED(IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &value)) && value == rate
                && SUCCEEDED(IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &value)) && value == channels)
            *out = type;
        else
            IMFMediaType_Release(type);
    }
    IMFCollection_Release(types);
    return *out ? S_OK : MF_E_NOT_FOUND;
}

int main(int argc, char **argv)
{
    static HRESULT (WINAPI *pMFCreateAggregateSource)(IMFCollection *, IMFMediaSource **);
    IMFMediaSource *camera = NULL, *mic = NULL, *aggregate = NULL;
    IMFMediaType *native, *video_out, *audio_out = NULL;
    DWORD video_index = ~0u, audio_index = ~0u, sink_video, sink_audio, i, count;
    IMFPresentationDescriptor *pd;
    IMFSourceReader *reader, *check_reader;
    IMFSinkWriter *writer;
    IMFCollection *collection;
    LONGLONG start = -1, last = 0, duration;
    UINT32 width, height, rate = 0, channels = 0, num, den;
    int written[2] = {0}, seconds = argc > 2 ? atoi(argv[2]) : 3, read[2] = {0};
    WCHAR path[MAX_PATH];
    HRESULT hr;
    UINT64 packed, finalize_start;
    HANDLE file;
    GUID major;

    if (argc < 2) return 2;
    MultiByteToWideChar(CP_ACP, 0, argv[1], -1, path, MAX_PATH);
    DeleteFileW(path);
    setvbuf(stdout, NULL, _IONBF, 0);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);

    hr = device_source(&MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID, &camera);
    check("camera source", SUCCEEDED(hr), hr);
    hr = device_source(&MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_GUID, &mic);
    check("microphone source", SUCCEEDED(hr), hr);
    if (!camera || !mic) return 1;

    pMFCreateAggregateSource = (void *)GetProcAddress(LoadLibraryA("mf.dll"), "MFCreateAggregateSource");
    check("mf.dll exports MFCreateAggregateSource", pMFCreateAggregateSource != NULL, S_OK);
    if (!pMFCreateAggregateSource) return 1;
    MFCreateCollection(&collection);
    IMFCollection_AddElement(collection, (IUnknown *)camera);
    IMFCollection_AddElement(collection, (IUnknown *)mic);
    hr = pMFCreateAggregateSource(collection, &aggregate);
    check("aggregate source", SUCCEEDED(hr), hr);
    if (FAILED(hr)) return 1;
    hr = MFCreateSourceReaderFromMediaSource(aggregate, NULL, &reader);
    check("source reader", SUCCEEDED(hr), hr);
    if (FAILED(hr)) return 1;

    IMFMediaSource_CreatePresentationDescriptor(aggregate, &pd);
    IMFPresentationDescriptor_GetStreamDescriptorCount(pd, &count);
    IMFPresentationDescriptor_Release(pd);
    for (i = 0; i < count; ++i)
    {
        if (FAILED(IMFSourceReader_GetNativeMediaType(reader, i, 0, &native))) continue;
        IMFMediaType_GetMajorType(native, &major);
        if (IsEqualGUID(&major, &MFMediaType_Video) && video_index == ~0u) video_index = i;
        if (IsEqualGUID(&major, &MFMediaType_Audio) && audio_index == ~0u) audio_index = i;
        IMFMediaType_Release(native);
    }
    check("aggregate has a video and an audio stream", video_index != ~0u && audio_index != ~0u, count);
    if (video_index == ~0u || audio_index == ~0u) return 1;

    hr = MFCreateSinkWriterFromURL(path, NULL, NULL, &writer);
    check("sink writer", SUCCEEDED(hr), hr);
    if (FAILED(hr)) return 1;

    /* Video: H.264 at the camera's size and rate. */
    IMFSourceReader_GetCurrentMediaType(reader, video_index, &native);
    IMFMediaType_GetUINT64(native, &MF_MT_FRAME_SIZE, &packed);
    width = packed >> 32, height = (UINT32)packed;
    if (FAILED(IMFMediaType_GetUINT64(native, &MF_MT_FRAME_RATE, &packed)) || !(UINT32)packed) packed = (UINT64)30 << 32 | 1;
    num = packed >> 32, den = (UINT32)packed;
    MFCreateMediaType(&video_out);
    IMFMediaType_SetGUID(video_out, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(video_out, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
    IMFMediaType_SetUINT32(video_out, &MF_MT_AVG_BITRATE, 2000000);
    IMFMediaType_SetUINT32(video_out, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT64(video_out, &MF_MT_FRAME_SIZE, (UINT64)width << 32 | height);
    IMFMediaType_SetUINT64(video_out, &MF_MT_FRAME_RATE, (UINT64)num << 32 | den);
    IMFMediaType_SetUINT64(video_out, &MF_MT_PIXEL_ASPECT_RATIO, (UINT64)1 << 32 | 1);
    hr = IMFSinkWriter_AddStream(writer, video_out, &sink_video);
    check("add H.264 stream", SUCCEEDED(hr), hr);
    hr = IMFSinkWriter_SetInputMediaType(writer, sink_video, native, NULL);
    check("camera format goes into the H.264 stream", SUCCEEDED(hr), hr);
    IMFMediaType_Release(native);

    /* Audio: AAC at the microphone's rate and channels, or the closest the encoder has. */
    IMFSourceReader_GetCurrentMediaType(reader, audio_index, &native);
    IMFMediaType_GetUINT32(native, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    IMFMediaType_GetUINT32(native, &MF_MT_AUDIO_NUM_CHANNELS, &channels);
    printf("microphone: %u Hz, %u channels\n", rate, channels);
    hr = aac_type(argc > 3 ? atoi(argv[3]) : rate == 44100 ? 44100 : 48000, channels == 1 ? 1 : 2, &audio_out);
    check("AAC output type", SUCCEEDED(hr), hr);
    if (FAILED(hr)) return 1;
    hr = IMFSinkWriter_AddStream(writer, audio_out, &sink_audio);
    check("add AAC stream", SUCCEEDED(hr), hr);
    hr = IMFSinkWriter_SetInputMediaType(writer, sink_audio, native, NULL);
    check("microphone format goes into the AAC stream", SUCCEEDED(hr), hr);
    IMFMediaType_Release(native);
    if (failures) return 1;

    hr = IMFSinkWriter_BeginWriting(writer);
    check("BeginWriting", SUCCEEDED(hr), hr);
    if (FAILED(hr)) return 1;

    while (last - (start < 0 ? 0 : start) < seconds * 10000000LL)
    {
        DWORD index, flags;
        LONGLONG time;
        IMFSample *sample = NULL;

        hr = IMFSourceReader_ReadSample(reader, MF_SOURCE_READER_ANY_STREAM, 0, &index, &flags, &time, &sample);
        if (FAILED(hr))
        {
            check("ReadSample", FALSE, hr);
            break;
        }
        if (!sample) continue;
        if (start < 0) start = time;
        /* A sample of the other stream from before the first one would get a negative time. */
        if (time < start)
        {
            IMFSample_Release(sample);
            continue;
        }
        last = time;
        IMFSample_SetSampleTime(sample, time - start);
        hr = IMFSinkWriter_WriteSample(writer, index == video_index ? sink_video : sink_audio, sample);
        IMFSample_Release(sample);
        if (FAILED(hr))
        {
            check("WriteSample", FALSE, hr);
            break;
        }
        if (written[0] + written[1] < 6)
            printf("sample from stream %lu at %.3f s, written at %.3f s\n", index, time / 1e7, (time - start) / 1e7);
        written[index == video_index ? 0 : 1]++;
    }
    printf("wrote %d video and %d audio samples\n", written[0], written[1]);
    finalize_start = GetTickCount64();
    hr = IMFSinkWriter_Finalize(writer);
    printf("Finalize took %.2f s\n", (GetTickCount64() - finalize_start) / 1000.0);
    check("Finalize", SUCCEEDED(hr), hr);
    /* PowerPoint drops a recording it waits on too long for. */
    check("Finalize is quick", GetTickCount64() - finalize_start < 2000, S_OK);
    /* PowerPoint's Record Audio opens the file while it still holds the writer. */
    file = CreateFileW(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    check("the file can be opened once finalized", file != INVALID_HANDLE_VALUE, GetLastError());
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    IMFSinkWriter_Release(writer);
    IMFSourceReader_Release(reader);
    IMFMediaSource_Shutdown(aggregate);
    IMFMediaSource_Release(aggregate);

    /* What was written plays back with both streams. */
    hr = MFCreateSourceReaderFromURL(path, NULL, &check_reader);
    check("recording opens", SUCCEEDED(hr), hr);
    if (SUCCEEDED(hr))
    {
        PROPVARIANT var;

        PropVariantInit(&var);
        IMFSourceReader_GetPresentationAttribute(check_reader, MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &var);
        duration = var.uhVal.QuadPart;
        printf("recording lasts %.2f s\n", duration / 1e7);
        check("recording lasts about as long as it ran", duration > (seconds - 1) * 10000000LL, S_OK);
        for (i = 0; i < 2; ++i)
        {
            DWORD stream = i ? MF_SOURCE_READER_FIRST_AUDIO_STREAM : MF_SOURCE_READER_FIRST_VIDEO_STREAM;
            int n;

            for (n = 0; n < 20; ++n)
            {
                DWORD index, flags;
                LONGLONG time;
                IMFSample *sample = NULL;

                if (FAILED(IMFSourceReader_ReadSample(check_reader, stream, 0, &index, &flags, &time, &sample))) break;
                if (sample) { read[i]++; IMFSample_Release(sample); }
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
            }
        }
        check("recording has decodable video", read[0] > 0, read[0]);
        check("recording has decodable audio", read[1] > 0, read[1]);
        IMFSourceReader_Release(check_reader);
    }

    MFShutdown();
    puts(failures ? "mf record: FAILED" : "mf record: passed");
    return failures ? 1 : 0;
}
