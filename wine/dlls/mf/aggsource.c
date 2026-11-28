/*
 * Aggregated media source (MFCreateAggregateSource)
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

/* One source made of several: PowerPoint records a slide show from a camera
 * and a microphone through one source. Its presentation descriptor lists the
 * streams of all the sources; each stream gets an identifier of its own, as
 * two device sources both number their only stream 0. Streams are wrappers
 * that relay the underlying stream's events; Start, Stop and Pause go to every
 * source, and the aggregate reports a state change once all of them have. */

#define COBJMACROS

#include <stdarg.h>

#include "windef.h"
#include "winbase.h"
#include "mfapi.h"
#include "mfidl.h"
#include "mferror.h"
#include "mf_private.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(mfplat);

struct agg_source;

struct agg_stream
{
    IMFMediaStream IMFMediaStream_iface;
    IMFAsyncCallback events_callback;
    LONG refcount;
    struct agg_source *source;
    IMFMediaEventQueue *queue;
    IMFStreamDescriptor *descriptor;        /* ours, with our identifier */
    IMFStreamDescriptor *inner_descriptor;  /* the source's own */
    DWORD inner_id;
    unsigned int sub;
    IMFMediaStream *inner;
    BOOL created;
};

struct agg_sub
{
    IMFMediaSource *source;
    IMFPresentationDescriptor *descriptor;
};

struct agg_source
{
    IMFMediaSource IMFMediaSource_iface;
    IMFAsyncCallback events_callback;
    LONG refcount;
    CRITICAL_SECTION cs;
    IMFMediaEventQueue *queue;
    IMFPresentationDescriptor *descriptor;
    struct agg_sub *subs;
    unsigned int sub_count;
    struct agg_stream **streams;
    unsigned int stream_count;
    /* A state change waits for this many sources to report theirs. */
    unsigned int pending;
    MediaEventType pending_type;
    PROPVARIANT pending_value;
    unsigned int ended;
    BOOL shut_down;
};

static struct agg_source *impl_from_IMFMediaSource(IMFMediaSource *iface)
{
    return CONTAINING_RECORD(iface, struct agg_source, IMFMediaSource_iface);
}

static struct agg_source *impl_from_source_events_callback(IMFAsyncCallback *iface)
{
    return CONTAINING_RECORD(iface, struct agg_source, events_callback);
}

static struct agg_stream *impl_from_IMFMediaStream(IMFMediaStream *iface)
{
    return CONTAINING_RECORD(iface, struct agg_stream, IMFMediaStream_iface);
}

static struct agg_stream *impl_from_stream_events_callback(IMFAsyncCallback *iface)
{
    return CONTAINING_RECORD(iface, struct agg_stream, events_callback);
}

static HRESULT forward_event(IMFMediaEventQueue *queue, IMFMediaEvent *event)
{
    MediaEventType type;
    GUID ext_type;
    HRESULT status;
    PROPVARIANT value;
    HRESULT hr;

    PropVariantInit(&value);
    if (FAILED(hr = IMFMediaEvent_GetType(event, &type))) return hr;
    if (FAILED(IMFMediaEvent_GetExtendedType(event, &ext_type))) ext_type = GUID_NULL;
    if (FAILED(IMFMediaEvent_GetStatus(event, &status))) status = S_OK;
    IMFMediaEvent_GetValue(event, &value);
    hr = IMFMediaEventQueue_QueueEventParamVar(queue, type, &ext_type, status, &value);
    PropVariantClear(&value);
    return hr;
}

/* IMFMediaStream */

static HRESULT WINAPI agg_stream_QueryInterface(IMFMediaStream *iface, REFIID riid, void **out)
{
    TRACE("%p, %s, %p.\n", iface, debugstr_guid(riid), out);

    if (IsEqualIID(riid, &IID_IMFMediaStream) || IsEqualIID(riid, &IID_IMFMediaEventGenerator) ||
            IsEqualIID(riid, &IID_IUnknown))
    {
        *out = iface;
        IMFMediaStream_AddRef(iface);
        return S_OK;
    }
    WARN("Unsupported %s.\n", debugstr_guid(riid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI agg_stream_AddRef(IMFMediaStream *iface)
{
    struct agg_stream *stream = impl_from_IMFMediaStream(iface);
    ULONG refcount = InterlockedIncrement(&stream->refcount);
    TRACE("%p, refcount %lu.\n", iface, refcount);
    return refcount;
}

static ULONG WINAPI agg_stream_Release(IMFMediaStream *iface)
{
    struct agg_stream *stream = impl_from_IMFMediaStream(iface);
    ULONG refcount = InterlockedDecrement(&stream->refcount);

    TRACE("%p, refcount %lu.\n", iface, refcount);

    if (!refcount)
    {
        if (stream->inner) IMFMediaStream_Release(stream->inner);
        if (stream->queue) IMFMediaEventQueue_Release(stream->queue);
        if (stream->descriptor) IMFStreamDescriptor_Release(stream->descriptor);
        if (stream->inner_descriptor) IMFStreamDescriptor_Release(stream->inner_descriptor);
        free(stream);
    }
    return refcount;
}

static HRESULT WINAPI agg_stream_GetEvent(IMFMediaStream *iface, DWORD flags, IMFMediaEvent **event)
{
    return IMFMediaEventQueue_GetEvent(impl_from_IMFMediaStream(iface)->queue, flags, event);
}

static HRESULT WINAPI agg_stream_BeginGetEvent(IMFMediaStream *iface, IMFAsyncCallback *callback, IUnknown *state)
{
    return IMFMediaEventQueue_BeginGetEvent(impl_from_IMFMediaStream(iface)->queue, callback, state);
}

static HRESULT WINAPI agg_stream_EndGetEvent(IMFMediaStream *iface, IMFAsyncResult *result, IMFMediaEvent **event)
{
    return IMFMediaEventQueue_EndGetEvent(impl_from_IMFMediaStream(iface)->queue, result, event);
}

static HRESULT WINAPI agg_stream_QueueEvent(IMFMediaStream *iface, MediaEventType type, REFGUID ext_type,
        HRESULT hr, const PROPVARIANT *value)
{
    return IMFMediaEventQueue_QueueEventParamVar(impl_from_IMFMediaStream(iface)->queue, type, ext_type, hr, value);
}

static HRESULT WINAPI agg_stream_GetMediaSource(IMFMediaStream *iface, IMFMediaSource **source)
{
    struct agg_stream *stream = impl_from_IMFMediaStream(iface);

    TRACE("%p, %p.\n", iface, source);

    if (!source) return E_POINTER;
    if (!stream->source) return MF_E_SHUTDOWN;
    *source = &stream->source->IMFMediaSource_iface;
    IMFMediaSource_AddRef(*source);
    return S_OK;
}

static HRESULT WINAPI agg_stream_GetStreamDescriptor(IMFMediaStream *iface, IMFStreamDescriptor **descriptor)
{
    struct agg_stream *stream = impl_from_IMFMediaStream(iface);

    TRACE("%p, %p.\n", iface, descriptor);

    if (!descriptor) return E_POINTER;
    *descriptor = stream->descriptor;
    IMFStreamDescriptor_AddRef(*descriptor);
    return S_OK;
}

static HRESULT WINAPI agg_stream_RequestSample(IMFMediaStream *iface, IUnknown *token)
{
    struct agg_stream *stream = impl_from_IMFMediaStream(iface);
    IMFMediaStream *inner = NULL;
    HRESULT hr;

    TRACE("%p, %p.\n", iface, token);

    if (stream->source)
    {
        EnterCriticalSection(&stream->source->cs);
        if ((inner = stream->inner)) IMFMediaStream_AddRef(inner);
        LeaveCriticalSection(&stream->source->cs);
    }
    if (!inner) return MF_E_MEDIA_SOURCE_WRONGSTATE;
    hr = IMFMediaStream_RequestSample(inner, token);
    IMFMediaStream_Release(inner);
    return hr;
}

static const IMFMediaStreamVtbl agg_stream_vtbl =
{
    agg_stream_QueryInterface,
    agg_stream_AddRef,
    agg_stream_Release,
    agg_stream_GetEvent,
    agg_stream_BeginGetEvent,
    agg_stream_EndGetEvent,
    agg_stream_QueueEvent,
    agg_stream_GetMediaSource,
    agg_stream_GetStreamDescriptor,
    agg_stream_RequestSample,
};

/* Events of the underlying stream, relayed as the wrapper's. */

static HRESULT WINAPI events_callback_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IMFAsyncCallback) || IsEqualIID(riid, &IID_IUnknown))
    {
        *out = iface;
        IMFAsyncCallback_AddRef(iface);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static HRESULT WINAPI events_callback_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue)
{
    return E_NOTIMPL;
}

static ULONG WINAPI stream_events_AddRef(IMFAsyncCallback *iface)
{
    return IMFMediaStream_AddRef(&impl_from_stream_events_callback(iface)->IMFMediaStream_iface);
}

static ULONG WINAPI stream_events_Release(IMFAsyncCallback *iface)
{
    return IMFMediaStream_Release(&impl_from_stream_events_callback(iface)->IMFMediaStream_iface);
}

static HRESULT WINAPI stream_events_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result)
{
    struct agg_stream *stream = impl_from_stream_events_callback(iface);
    IMFMediaStream *inner = (IMFMediaStream *)IMFAsyncResult_GetStateNoAddRef(result);
    IMFMediaEvent *event;
    HRESULT hr;

    if (FAILED(hr = IMFMediaStream_EndGetEvent(inner, result, &event)))
    {
        TRACE("Stream %p stopped delivering events, hr %#lx.\n", inner, hr);
        return S_OK;
    }
    forward_event(stream->queue, event);
    IMFMediaEvent_Release(event);

    /* A stream that was replaced keeps no listener. */
    if (stream->source)
    {
        EnterCriticalSection(&stream->source->cs);
        if (stream->inner == inner && !stream->source->shut_down)
            IMFMediaStream_BeginGetEvent(inner, &stream->events_callback, (IUnknown *)inner);
        LeaveCriticalSection(&stream->source->cs);
    }
    return S_OK;
}

static const IMFAsyncCallbackVtbl stream_events_vtbl =
{
    events_callback_QueryInterface,
    stream_events_AddRef,
    stream_events_Release,
    events_callback_GetParameters,
    stream_events_Invoke,
};

/* IMFMediaSource */

static HRESULT WINAPI agg_source_QueryInterface(IMFMediaSource *iface, REFIID riid, void **out)
{
    TRACE("%p, %s, %p.\n", iface, debugstr_guid(riid), out);

    if (IsEqualIID(riid, &IID_IMFMediaSource) || IsEqualIID(riid, &IID_IMFMediaEventGenerator) ||
            IsEqualIID(riid, &IID_IUnknown))
    {
        *out = iface;
        IMFMediaSource_AddRef(iface);
        return S_OK;
    }
    WARN("Unsupported %s.\n", debugstr_guid(riid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI agg_source_AddRef(IMFMediaSource *iface)
{
    struct agg_source *source = impl_from_IMFMediaSource(iface);
    ULONG refcount = InterlockedIncrement(&source->refcount);
    TRACE("%p, refcount %lu.\n", iface, refcount);
    return refcount;
}

static void agg_source_release_streams(struct agg_source *source)
{
    unsigned int i;

    for (i = 0; i < source->stream_count; ++i)
    {
        source->streams[i]->source = NULL;
        IMFMediaStream_Release(&source->streams[i]->IMFMediaStream_iface);
    }
    free(source->streams);
    source->streams = NULL;
    source->stream_count = 0;
}

static ULONG WINAPI agg_source_Release(IMFMediaSource *iface)
{
    struct agg_source *source = impl_from_IMFMediaSource(iface);
    ULONG refcount = InterlockedDecrement(&source->refcount);
    unsigned int i;

    TRACE("%p, refcount %lu.\n", iface, refcount);

    if (!refcount)
    {
        agg_source_release_streams(source);
        for (i = 0; i < source->sub_count; ++i)
        {
            if (source->subs[i].descriptor) IMFPresentationDescriptor_Release(source->subs[i].descriptor);
            if (source->subs[i].source) IMFMediaSource_Release(source->subs[i].source);
        }
        free(source->subs);
        if (source->descriptor) IMFPresentationDescriptor_Release(source->descriptor);
        if (source->queue) IMFMediaEventQueue_Release(source->queue);
        PropVariantClear(&source->pending_value);
        DeleteCriticalSection(&source->cs);
        free(source);
    }
    return refcount;
}

static HRESULT WINAPI agg_source_GetEvent(IMFMediaSource *iface, DWORD flags, IMFMediaEvent **event)
{
    return IMFMediaEventQueue_GetEvent(impl_from_IMFMediaSource(iface)->queue, flags, event);
}

static HRESULT WINAPI agg_source_BeginGetEvent(IMFMediaSource *iface, IMFAsyncCallback *callback, IUnknown *state)
{
    return IMFMediaEventQueue_BeginGetEvent(impl_from_IMFMediaSource(iface)->queue, callback, state);
}

static HRESULT WINAPI agg_source_EndGetEvent(IMFMediaSource *iface, IMFAsyncResult *result, IMFMediaEvent **event)
{
    return IMFMediaEventQueue_EndGetEvent(impl_from_IMFMediaSource(iface)->queue, result, event);
}

static HRESULT WINAPI agg_source_QueueEvent(IMFMediaSource *iface, MediaEventType type, REFGUID ext_type,
        HRESULT hr, const PROPVARIANT *value)
{
    return IMFMediaEventQueue_QueueEventParamVar(impl_from_IMFMediaSource(iface)->queue, type, ext_type, hr, value);
}

static HRESULT WINAPI agg_source_GetCharacteristics(IMFMediaSource *iface, DWORD *characteristics)
{
    struct agg_source *source = impl_from_IMFMediaSource(iface);
    DWORD all = 0, each, common = ~0u;
    unsigned int i;
    HRESULT hr;

    TRACE("%p, %p.\n", iface, characteristics);

    if (!characteristics) return E_POINTER;
    if (source->shut_down) return MF_E_SHUTDOWN;
    for (i = 0; i < source->sub_count; ++i)
    {
        if (FAILED(hr = IMFMediaSource_GetCharacteristics(source->subs[i].source, &each))) return hr;
        all |= each;
        common &= each;
    }
    /* Live if any source is; seekable, pausable only if all are. */
    *characteristics = (all & ~(MFMEDIASOURCE_CAN_SEEK | MFMEDIASOURCE_CAN_PAUSE)) |
            (common & (MFMEDIASOURCE_CAN_SEEK | MFMEDIASOURCE_CAN_PAUSE));
    return S_OK;
}

static HRESULT WINAPI agg_source_CreatePresentationDescriptor(IMFMediaSource *iface,
        IMFPresentationDescriptor **descriptor)
{
    struct agg_source *source = impl_from_IMFMediaSource(iface);

    TRACE("%p, %p.\n", iface, descriptor);

    if (!descriptor) return E_POINTER;
    if (source->shut_down) return MF_E_SHUTDOWN;
    return IMFPresentationDescriptor_Clone(source->descriptor, descriptor);
}

/* Gives the sources the selection and media types made on our descriptor. */
static HRESULT agg_source_apply_selection(struct agg_source *source, IMFPresentationDescriptor *descriptor)
{
    IMFMediaTypeHandler *handler = NULL, *inner_handler = NULL;
    IMFStreamDescriptor *sd, *inner_sd;
    IMFMediaType *type = NULL;
    DWORD count, i, j, id, inner_count, inner_id;
    BOOL selected, inner_selected;
    HRESULT hr;

    if (FAILED(hr = IMFPresentationDescriptor_GetStreamDescriptorCount(descriptor, &count))) return hr;
    for (i = 0; i < count; ++i)
    {
        struct agg_stream *stream = NULL;
        IMFPresentationDescriptor *inner_pd;

        if (FAILED(hr = IMFPresentationDescriptor_GetStreamDescriptorByIndex(descriptor, i, &selected, &sd)))
            return hr;
        if (SUCCEEDED(IMFStreamDescriptor_GetStreamIdentifier(sd, &id)) && id < source->stream_count)
            stream = source->streams[id];
        if (!stream)
        {
            IMFStreamDescriptor_Release(sd);
            continue;
        }
        inner_pd = source->subs[stream->sub].descriptor;
        if (FAILED(hr = IMFPresentationDescriptor_GetStreamDescriptorCount(inner_pd, &inner_count)))
            inner_count = 0;
        for (j = 0; j < inner_count; ++j)
        {
            if (FAILED(IMFPresentationDescriptor_GetStreamDescriptorByIndex(inner_pd, j, &inner_selected, &inner_sd)))
                continue;
            if (SUCCEEDED(IMFStreamDescriptor_GetStreamIdentifier(inner_sd, &inner_id)) && inner_id == stream->inner_id)
            {
                if (selected) IMFPresentationDescriptor_SelectStream(inner_pd, j);
                else IMFPresentationDescriptor_DeselectStream(inner_pd, j);
                if (SUCCEEDED(IMFStreamDescriptor_GetMediaTypeHandler(sd, &handler)) &&
                        SUCCEEDED(IMFMediaTypeHandler_GetCurrentMediaType(handler, &type)) &&
                        SUCCEEDED(IMFStreamDescriptor_GetMediaTypeHandler(inner_sd, &inner_handler)))
                {
                    if (FAILED(hr = IMFMediaTypeHandler_SetCurrentMediaType(inner_handler, type)))
                        WARN("Stream %lu: the source refused the media type, hr %#lx.\n", id, hr);
                }
                if (inner_handler) IMFMediaTypeHandler_Release(inner_handler);
                if (type) IMFMediaType_Release(type);
                if (handler) IMFMediaTypeHandler_Release(handler);
                inner_handler = handler = NULL;
                type = NULL;
            }
            IMFStreamDescriptor_Release(inner_sd);
        }
        IMFStreamDescriptor_Release(sd);
    }
    return S_OK;
}

static HRESULT agg_source_change_state(struct agg_source *source, MediaEventType type,
        IMFPresentationDescriptor *descriptor, const GUID *time_format, const PROPVARIANT *position)
{
    unsigned int i;
    HRESULT hr = S_OK;

    EnterCriticalSection(&source->cs);
    if (source->shut_down)
    {
        LeaveCriticalSection(&source->cs);
        return MF_E_SHUTDOWN;
    }
    if (descriptor && FAILED(hr = agg_source_apply_selection(source, descriptor)))
    {
        LeaveCriticalSection(&source->cs);
        return hr;
    }
    source->pending = source->sub_count;
    source->pending_type = type;
    PropVariantClear(&source->pending_value);
    if (type == MESourceStarted) source->ended = 0;
    LeaveCriticalSection(&source->cs);

    for (i = 0; i < source->sub_count && SUCCEEDED(hr); ++i)
    {
        IMFMediaSource *sub = source->subs[i].source;

        if (type == MESourceStarted)
            hr = IMFMediaSource_Start(sub, source->subs[i].descriptor, time_format, position);
        else if (type == MESourcePaused)
            hr = IMFMediaSource_Pause(sub);
        else
            hr = IMFMediaSource_Stop(sub);
    }
    if (FAILED(hr)) WARN("A source failed to change state, hr %#lx.\n", hr);
    return hr;
}

static HRESULT WINAPI agg_source_Start(IMFMediaSource *iface, IMFPresentationDescriptor *descriptor,
        const GUID *time_format, const PROPVARIANT *position)
{
    TRACE("%p, %p, %s, %p.\n", iface, descriptor, debugstr_guid(time_format), position);

    if (!descriptor) return E_POINTER;
    return agg_source_change_state(impl_from_IMFMediaSource(iface), MESourceStarted, descriptor, time_format, position);
}

static HRESULT WINAPI agg_source_Stop(IMFMediaSource *iface)
{
    TRACE("%p.\n", iface);
    return agg_source_change_state(impl_from_IMFMediaSource(iface), MESourceStopped, NULL, NULL, NULL);
}

static HRESULT WINAPI agg_source_Pause(IMFMediaSource *iface)
{
    TRACE("%p.\n", iface);
    return agg_source_change_state(impl_from_IMFMediaSource(iface), MESourcePaused, NULL, NULL, NULL);
}

static HRESULT WINAPI agg_source_Shutdown(IMFMediaSource *iface)
{
    struct agg_source *source = impl_from_IMFMediaSource(iface);
    unsigned int i;

    TRACE("%p.\n", iface);

    EnterCriticalSection(&source->cs);
    if (source->shut_down)
    {
        LeaveCriticalSection(&source->cs);
        return MF_E_SHUTDOWN;
    }
    source->shut_down = TRUE;
    for (i = 0; i < source->stream_count; ++i)
        IMFMediaEventQueue_Shutdown(source->streams[i]->queue);
    LeaveCriticalSection(&source->cs);

    for (i = 0; i < source->sub_count; ++i)
        IMFMediaSource_Shutdown(source->subs[i].source);
    IMFMediaEventQueue_Shutdown(source->queue);

    EnterCriticalSection(&source->cs);
    agg_source_release_streams(source);
    LeaveCriticalSection(&source->cs);
    return S_OK;
}

static const IMFMediaSourceVtbl agg_source_vtbl =
{
    agg_source_QueryInterface,
    agg_source_AddRef,
    agg_source_Release,
    agg_source_GetEvent,
    agg_source_BeginGetEvent,
    agg_source_EndGetEvent,
    agg_source_QueueEvent,
    agg_source_GetCharacteristics,
    agg_source_CreatePresentationDescriptor,
    agg_source_Start,
    agg_source_Stop,
    agg_source_Pause,
    agg_source_Shutdown,
};

/* Events of the underlying sources. */

static ULONG WINAPI source_events_AddRef(IMFAsyncCallback *iface)
{
    return IMFMediaSource_AddRef(&impl_from_source_events_callback(iface)->IMFMediaSource_iface);
}

static ULONG WINAPI source_events_Release(IMFAsyncCallback *iface)
{
    return IMFMediaSource_Release(&impl_from_source_events_callback(iface)->IMFMediaSource_iface);
}

static void agg_source_new_stream(struct agg_source *source, unsigned int sub, IMFMediaEvent *event,
        MediaEventType type)
{
    IMFStreamDescriptor *descriptor = NULL;
    struct agg_stream *stream = NULL;
    IMFMediaStream *inner = NULL;
    PROPVARIANT value;
    unsigned int i;
    DWORD id;

    PropVariantInit(&value);
    if (FAILED(IMFMediaEvent_GetValue(event, &value)) || value.vt != VT_UNKNOWN ||
            FAILED(IUnknown_QueryInterface(value.punkVal, &IID_IMFMediaStream, (void **)&inner)))
    {
        PropVariantClear(&value);
        return;
    }
    PropVariantClear(&value);
    if (SUCCEEDED(IMFMediaStream_GetStreamDescriptor(inner, &descriptor)))
    {
        if (SUCCEEDED(IMFStreamDescriptor_GetStreamIdentifier(descriptor, &id)))
        {
            for (i = 0; i < source->stream_count; ++i)
                if (source->streams[i]->sub == sub && source->streams[i]->inner_id == id)
                    stream = source->streams[i];
        }
        IMFStreamDescriptor_Release(descriptor);
    }
    if (!stream)
    {
        WARN("Source %u reported a stream it did not describe.\n", sub);
        IMFMediaStream_Release(inner);
        return;
    }

    EnterCriticalSection(&source->cs);
    if (stream->inner != inner)
    {
        if (stream->inner) IMFMediaStream_Release(stream->inner);
        stream->inner = inner;
        IMFMediaStream_AddRef(inner);
        IMFMediaStream_BeginGetEvent(inner, &stream->events_callback, (IUnknown *)inner);
    }
    LeaveCriticalSection(&source->cs);
    IMFMediaEventQueue_QueueEventParamUnk(source->queue, stream->created ? MEUpdatedStream : MENewStream,
            &GUID_NULL, S_OK, (IUnknown *)&stream->IMFMediaStream_iface);
    stream->created = TRUE;
    IMFMediaStream_Release(inner);
}

static HRESULT WINAPI source_events_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result)
{
    struct agg_source *source = impl_from_source_events_callback(iface);
    IMFMediaSource *sub_source = (IMFMediaSource *)IMFAsyncResult_GetStateNoAddRef(result);
    MediaEventType type;
    IMFMediaEvent *event;
    unsigned int sub;
    HRESULT hr, status;

    for (sub = 0; sub < source->sub_count; ++sub)
        if (source->subs[sub].source == sub_source) break;
    if (sub == source->sub_count) return S_OK;

    if (FAILED(hr = IMFMediaSource_EndGetEvent(sub_source, result, &event)))
    {
        TRACE("Source %u stopped delivering events, hr %#lx.\n", sub, hr);
        return S_OK;
    }
    IMFMediaEvent_GetType(event, &type);
    if (FAILED(IMFMediaEvent_GetStatus(event, &status))) status = S_OK;
    TRACE("Source %u event %lu, status %#lx.\n", sub, type, status);

    switch (type)
    {
    case MENewStream:
    case MEUpdatedStream:
        agg_source_new_stream(source, sub, event, type);
        break;

    case MESourceStarted:
    case MESourceSeeked:
    case MESourceStopped:
    case MESourcePaused:
    {
        BOOL done = FALSE;

        EnterCriticalSection(&source->cs);
        if (FAILED(status) || !source->pending)
        {
            LeaveCriticalSection(&source->cs);
            forward_event(source->queue, event);
            break;
        }
        if (source->pending_value.vt == VT_EMPTY) IMFMediaEvent_GetValue(event, &source->pending_value);
        if (!--source->pending) done = TRUE;
        LeaveCriticalSection(&source->cs);
        if (done)
            IMFMediaEventQueue_QueueEventParamVar(source->queue, type == MESourceSeeked ? MESourceSeeked
                    : source->pending_type, &GUID_NULL, S_OK, &source->pending_value);
        break;
    }

    case MEEndOfPresentation:
    {
        BOOL done;

        EnterCriticalSection(&source->cs);
        done = ++source->ended == source->sub_count;
        LeaveCriticalSection(&source->cs);
        if (done) forward_event(source->queue, event);
        break;
    }

    default:
        forward_event(source->queue, event);
        break;
    }
    IMFMediaEvent_Release(event);

    EnterCriticalSection(&source->cs);
    if (!source->shut_down)
        IMFMediaSource_BeginGetEvent(sub_source, &source->events_callback, (IUnknown *)sub_source);
    LeaveCriticalSection(&source->cs);
    return S_OK;
}

static const IMFAsyncCallbackVtbl source_events_vtbl =
{
    events_callback_QueryInterface,
    source_events_AddRef,
    source_events_Release,
    events_callback_GetParameters,
    source_events_Invoke,
};

/* A copy of a source's stream descriptor under our identifier. */
static HRESULT copy_stream_descriptor(IMFStreamDescriptor *inner, DWORD id, IMFStreamDescriptor **out)
{
    IMFMediaTypeHandler *handler, *copy_handler;
    IMFMediaType **types = NULL, *current = NULL;
    DWORD count = 0, i;
    HRESULT hr;

    if (FAILED(hr = IMFStreamDescriptor_GetMediaTypeHandler(inner, &handler))) return hr;
    if (FAILED(hr = IMFMediaTypeHandler_GetMediaTypeCount(handler, &count))) count = 0;
    if (count && !(types = calloc(count, sizeof(*types))))
    {
        IMFMediaTypeHandler_Release(handler);
        return E_OUTOFMEMORY;
    }
    for (i = 0; i < count && SUCCEEDED(hr); ++i)
        hr = IMFMediaTypeHandler_GetMediaTypeByIndex(handler, i, &types[i]);
    if (SUCCEEDED(hr) && !count)
    {
        /* A stream that lists no types still has its current one. */
        if (SUCCEEDED(IMFMediaTypeHandler_GetCurrentMediaType(handler, &current)))
        {
            types = calloc(1, sizeof(*types));
            if (types)
            {
                types[0] = current;
                IMFMediaType_AddRef(current);
                count = 1;
            }
        }
    }
    if (SUCCEEDED(hr)) hr = MFCreateStreamDescriptor(id, count, types, out);
    if (SUCCEEDED(hr))
    {
        IMFAttributes_CopyAllItems((IMFAttributes *)inner, (IMFAttributes *)*out);
        if (!current) IMFMediaTypeHandler_GetCurrentMediaType(handler, &current);
        if (current && SUCCEEDED(IMFStreamDescriptor_GetMediaTypeHandler(*out, &copy_handler)))
        {
            IMFMediaTypeHandler_SetCurrentMediaType(copy_handler, current);
            IMFMediaTypeHandler_Release(copy_handler);
        }
    }
    if (current) IMFMediaType_Release(current);
    for (i = 0; i < count; ++i) if (types[i]) IMFMediaType_Release(types[i]);
    free(types);
    IMFMediaTypeHandler_Release(handler);
    return hr;
}

static HRESULT agg_source_init(struct agg_source *source, IMFCollection *collection)
{
    IMFStreamDescriptor **descriptors = NULL, *inner_sd;
    UINT64 duration, max_duration = 0;
    DWORD count, i, j, sd_count;
    BOOL selected, have_duration = FALSE;
    IUnknown *element;
    HRESULT hr;

    if (FAILED(hr = IMFCollection_GetElementCount(collection, &count))) return hr;
    if (!count) return E_INVALIDARG;
    if (!(source->subs = calloc(count, sizeof(*source->subs)))) return E_OUTOFMEMORY;
    for (i = 0; i < count; ++i)
    {
        if (FAILED(hr = IMFCollection_GetElement(collection, i, &element))) return hr;
        hr = IUnknown_QueryInterface(element, &IID_IMFMediaSource, (void **)&source->subs[i].source);
        IUnknown_Release(element);
        if (FAILED(hr)) return E_INVALIDARG;
        source->sub_count++;
        if (FAILED(hr = IMFMediaSource_CreatePresentationDescriptor(source->subs[i].source,
                &source->subs[i].descriptor))) return hr;
        if (SUCCEEDED(IMFPresentationDescriptor_GetUINT64(source->subs[i].descriptor, &MF_PD_DURATION, &duration)))
        {
            have_duration = TRUE;
            if (duration > max_duration) max_duration = duration;
        }
        if (FAILED(hr = IMFPresentationDescriptor_GetStreamDescriptorCount(source->subs[i].descriptor, &sd_count)))
            return hr;
        for (j = 0; j < sd_count; ++j)
        {
            struct agg_stream *stream, **streams;

            if (FAILED(hr = IMFPresentationDescriptor_GetStreamDescriptorByIndex(source->subs[i].descriptor,
                    j, &selected, &inner_sd))) return hr;
            if (!(streams = realloc(source->streams, (source->stream_count + 1) * sizeof(*streams))) ||
                    !(stream = calloc(1, sizeof(*stream))))
            {
                if (streams) source->streams = streams;
                IMFStreamDescriptor_Release(inner_sd);
                return E_OUTOFMEMORY;
            }
            source->streams = streams;
            stream->IMFMediaStream_iface.lpVtbl = &agg_stream_vtbl;
            stream->events_callback.lpVtbl = &stream_events_vtbl;
            stream->refcount = 1;
            stream->source = source;
            stream->sub = i;
            stream->inner_descriptor = inner_sd;
            IMFStreamDescriptor_GetStreamIdentifier(inner_sd, &stream->inner_id);
            source->streams[source->stream_count++] = stream;
            if (FAILED(hr = MFCreateEventQueue(&stream->queue)) ||
                    FAILED(hr = copy_stream_descriptor(inner_sd, source->stream_count - 1, &stream->descriptor)))
                return hr;
        }
    }

    if (!(descriptors = calloc(source->stream_count, sizeof(*descriptors)))) return E_OUTOFMEMORY;
    for (i = 0; i < source->stream_count; ++i) descriptors[i] = source->streams[i]->descriptor;
    hr = MFCreatePresentationDescriptor(source->stream_count, descriptors, &source->descriptor);
    free(descriptors);
    if (FAILED(hr)) return hr;
    if (have_duration) IMFPresentationDescriptor_SetUINT64(source->descriptor, &MF_PD_DURATION, max_duration);

    /* Select what the sources select by default. */
    for (i = 0; i < source->stream_count; ++i)
    {
        struct agg_stream *stream = source->streams[i];
        IMFPresentationDescriptor *inner_pd = source->subs[stream->sub].descriptor;

        selected = FALSE;
        IMFPresentationDescriptor_GetStreamDescriptorCount(inner_pd, &sd_count);
        for (j = 0; j < sd_count; ++j)
        {
            DWORD id;
            BOOL sel;

            if (FAILED(IMFPresentationDescriptor_GetStreamDescriptorByIndex(inner_pd, j, &sel, &inner_sd))) continue;
            if (SUCCEEDED(IMFStreamDescriptor_GetStreamIdentifier(inner_sd, &id)) && id == stream->inner_id)
                selected = sel;
            IMFStreamDescriptor_Release(inner_sd);
        }
        if (selected) IMFPresentationDescriptor_SelectStream(source->descriptor, i);
        else IMFPresentationDescriptor_DeselectStream(source->descriptor, i);
    }

    if (FAILED(hr = MFCreateEventQueue(&source->queue))) return hr;
    for (i = 0; i < source->sub_count; ++i)
    {
        if (FAILED(hr = IMFMediaSource_BeginGetEvent(source->subs[i].source, &source->events_callback,
                (IUnknown *)source->subs[i].source))) return hr;
    }
    return S_OK;
}

/* PowerPoint aggregates the camera and the microphone when its recording
 * studio opens and stamps video against the moment Record is pressed, so the
 * time it takes to create the H.264 encoder then is video lost. The first
 * encoder in a process can take seconds (a GPU encoder initializing its
 * driver); create one ahead, once, while the user is still setting up. */
static DWORD WINAPI warm_up_encoder_thread(void *arg)
{
    static const GUID CLSID_MSH264EncoderMFT = {0x6ca50344,0x051a,0x4ded,{0x97,0x79,0xa4,0x33,0x05,0x16,0x5e,0x35}};
    IMFTransform *transform;
    HRESULT hr;

    SetThreadDescription(GetCurrentThread(), L"wine_mf_encoder_warm_up");
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr = CoCreateInstance(&CLSID_MSH264EncoderMFT, NULL, CLSCTX_INPROC_SERVER,
            &IID_IMFTransform, (void **)&transform)))
        IMFTransform_Release(transform);
    TRACE("Warmed up the H.264 encoder, hr %#lx.\n", hr);
    CoUninitialize();
    FreeLibraryAndExitThread(arg, 0);
}

static BOOL WINAPI warm_up_encoder_once(INIT_ONCE *once, void *param, void **context)
{
    HMODULE module;
    HANDLE thread;

    /* The thread keeps mf.dll loaded until it is done. */
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (const WCHAR *)warm_up_encoder_thread, &module))
        return TRUE;
    if ((thread = CreateThread(NULL, 0, warm_up_encoder_thread, module, 0, NULL)))
    {
        SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
        CloseHandle(thread);
    }
    else
        FreeLibrary(module);
    return TRUE;
}

static void agg_source_warm_up_encoder(struct agg_source *source)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    IMFMediaTypeHandler *handler;
    unsigned int i;
    GUID major;

    for (i = 0; i < source->stream_count; ++i)
    {
        if (FAILED(IMFStreamDescriptor_GetMediaTypeHandler(source->streams[i]->descriptor, &handler))) continue;
        if (SUCCEEDED(IMFMediaTypeHandler_GetMajorType(handler, &major)) && IsEqualGUID(&major, &MFMediaType_Video))
        {
            IMFMediaTypeHandler_Release(handler);
            InitOnceExecuteOnce(&once, warm_up_encoder_once, NULL, NULL);
            return;
        }
        IMFMediaTypeHandler_Release(handler);
    }
}

/***********************************************************************
 *      MFCreateAggregateSource (mf.@)
 */
HRESULT WINAPI MFCreateAggregateSource(IMFCollection *collection, IMFMediaSource **out)
{
    struct agg_source *source;
    HRESULT hr;

    TRACE("%p, %p.\n", collection, out);

    if (!collection || !out) return E_POINTER;
    *out = NULL;
    if (!(source = calloc(1, sizeof(*source)))) return E_OUTOFMEMORY;
    source->IMFMediaSource_iface.lpVtbl = &agg_source_vtbl;
    source->events_callback.lpVtbl = &source_events_vtbl;
    source->refcount = 1;
    InitializeCriticalSection(&source->cs);
    PropVariantInit(&source->pending_value);

    if (FAILED(hr = agg_source_init(source, collection)))
    {
        unsigned int i;

        WARN("Failed to aggregate the sources, hr %#lx.\n", hr);
        /* The sources are the caller's: leave them running. */
        source->shut_down = TRUE;
        for (i = 0; i < source->stream_count; ++i)
            if (source->streams[i]->queue) IMFMediaEventQueue_Shutdown(source->streams[i]->queue);
        if (source->queue) IMFMediaEventQueue_Shutdown(source->queue);
        IMFMediaSource_Release(&source->IMFMediaSource_iface);
        return hr;
    }
    agg_source_warm_up_encoder(source);
    *out = &source->IMFMediaSource_iface;
    return S_OK;
}
