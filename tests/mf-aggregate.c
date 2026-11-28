/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* MFCreateAggregateSource: PowerPoint records a slide show from a camera and a
 * microphone through one aggregate source; without it, it crashed.
 *
 * usage: mf-aggregate.exe FILE1 FILE2   aggregate two media files
 *        mf-aggregate.exe --devices     aggregate the first camera and microphone
 *
 * Reads samples from every stream through a source reader and prints PASS or
 * FAIL lines. Uses Media Foundation only. */
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdio.h>

static HRESULT (WINAPI *pMFCreateAggregateSource)(IMFCollection *sources, IMFMediaSource **source);

static int failures;

static void check(const char *what, BOOL ok, HRESULT hr)
{
    printf("%s %s (hr %#lx)\n", ok ? "PASS" : "FAIL", what, hr);
    if (!ok) failures++;
}

static HRESULT file_source(const WCHAR *path, IMFMediaSource **source)
{
    MF_OBJECT_TYPE type;
    IMFSourceResolver *resolver;
    IUnknown *object;
    HRESULT hr;

    if (FAILED(hr = MFCreateSourceResolver(&resolver))) return hr;
    hr = IMFSourceResolver_CreateObjectFromURL(resolver, path, MF_RESOLUTION_MEDIASOURCE, NULL, &type, &object);
    IMFSourceResolver_Release(resolver);
    if (FAILED(hr)) return hr;
    hr = IUnknown_QueryInterface(object, &IID_IMFMediaSource, (void **)source);
    IUnknown_Release(object);
    return hr;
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

int main(int argc, char **argv)
{
    IMFMediaSource *sources[2] = {0}, *aggregate = NULL;
    IMFPresentationDescriptor *pd;
    IMFStreamDescriptor *sd;
    IMFSourceReader *reader;
    IMFCollection *collection;
    DWORD count = 0, i, j, id, ids[16], expected = 0, inner;
    int samples[16] = {0};
    BOOL selected, unique = TRUE;
    WCHAR path[MAX_PATH];
    HRESULT hr;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);

    if (argc == 2 && !strcmp(argv[1], "--devices"))
    {
        hr = device_source(&MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID, &sources[0]);
        check("camera source", SUCCEEDED(hr), hr);
        hr = device_source(&MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_GUID, &sources[1]);
        check("microphone source", SUCCEEDED(hr), hr);
    }
    else if (argc == 3)
    {
        for (i = 0; i < 2; ++i)
        {
            MultiByteToWideChar(CP_ACP, 0, argv[i + 1], -1, path, MAX_PATH);
            hr = file_source(path, &sources[i]);
            check(i ? "second source" : "first source", SUCCEEDED(hr), hr);
        }
    }
    else return 2;
    if (!sources[0] || !sources[1]) return 1;

    for (i = 0; i < 2; ++i)
    {
        if (SUCCEEDED(IMFMediaSource_CreatePresentationDescriptor(sources[i], &pd)))
        {
            IMFPresentationDescriptor_GetStreamDescriptorCount(pd, &inner);
            expected += inner;
            IMFPresentationDescriptor_Release(pd);
        }
    }

    pMFCreateAggregateSource = (void *)GetProcAddress(LoadLibraryA("mf.dll"), "MFCreateAggregateSource");
    check("mf.dll exports MFCreateAggregateSource", pMFCreateAggregateSource != NULL, S_OK);
    if (!pMFCreateAggregateSource) return 1;
    MFCreateCollection(&collection);
    IMFCollection_AddElement(collection, (IUnknown *)sources[0]);
    IMFCollection_AddElement(collection, (IUnknown *)sources[1]);
    hr = pMFCreateAggregateSource(collection, &aggregate);
    check("MFCreateAggregateSource", SUCCEEDED(hr) && aggregate, hr);
    if (!aggregate) return 1;

    hr = IMFMediaSource_CreatePresentationDescriptor(aggregate, &pd);
    check("presentation descriptor", SUCCEEDED(hr), hr);
    IMFPresentationDescriptor_GetStreamDescriptorCount(pd, &count);
    check("lists every stream of both sources", count == expected && count <= 16, count);
    for (i = 0; i < count && i < 16; ++i)
    {
        IMFPresentationDescriptor_GetStreamDescriptorByIndex(pd, i, &selected, &sd);
        IMFStreamDescriptor_GetStreamIdentifier(sd, &ids[i]);
        for (j = 0; j < i; ++j) if (ids[j] == ids[i]) unique = FALSE;
        IMFStreamDescriptor_Release(sd);
    }
    check("stream identifiers are unique", unique, S_OK);
    IMFPresentationDescriptor_Release(pd);

    hr = MFCreateSourceReaderFromMediaSource(aggregate, NULL, &reader);
    check("source reader", SUCCEEDED(hr), hr);
    if (FAILED(hr)) return 1;
    for (i = 0; i < count; ++i) IMFSourceReader_SetStreamSelection(reader, i, TRUE);

    /* Read until each stream gave a few samples or two seconds of attempts passed. */
    for (j = 0; j < 400; ++j)
    {
        DWORD index, flags;
        LONGLONG time;
        IMFSample *sample = NULL;
        BOOL done = TRUE;

        hr = IMFSourceReader_ReadSample(reader, MF_SOURCE_READER_ANY_STREAM, 0, &index, &flags, &time, &sample);
        if (FAILED(hr))
        {
            check("ReadSample", FALSE, hr);
            break;
        }
        if (sample)
        {
            if (index < 16) samples[index]++;
            IMFSample_Release(sample);
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM && index < 16 && !samples[index]) samples[index] = -1;
        for (i = 0; i < count; ++i) if (samples[i] >= 0 && samples[i] < 3) done = FALSE;
        if (done) break;
    }
    for (i = 0; i < count; ++i)
    {
        char what[64];
        sprintf(what, "stream %lu (id %lu) delivered samples: %d", i, ids[i], samples[i]);
        check(what, samples[i] > 0, S_OK);
    }

    IMFSourceReader_Release(reader);
    IMFMediaSource_Shutdown(aggregate);
    IMFMediaSource_Release(aggregate);
    for (i = 0; i < 2; ++i) IMFMediaSource_Release(sources[i]);
    IMFCollection_Release(collection);
    MFShutdown();
    puts(failures ? "mf aggregate: FAILED" : "mf aggregate: passed");
    return failures ? 1 : 0;
}
