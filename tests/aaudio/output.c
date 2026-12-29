// Minimal AAudio device. Keep the Android shim, stream lifecycle and render callback real.
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum {
    ANDROID_LOG_INFO, ANDROID_LOG_WARN, ANDROID_LOG_ERROR,
    AAUDIO_OK = 0, AAUDIO_ERROR_DISCONNECTED = -899, AAUDIO_UNSPECIFIED = 0,
    AAUDIO_CALLBACK_RESULT_CONTINUE = 0, AAUDIO_CALLBACK_RESULT_STOP,
    AAUDIO_STREAM_STATE_UNKNOWN, AAUDIO_STREAM_STATE_STARTED, AAUDIO_STREAM_STATE_STOPPED,
    AAUDIO_STREAM_STATE_CLOSED, AAUDIO_STREAM_STATE_DISCONNECTED,
    AAUDIO_DIRECTION_OUTPUT, AAUDIO_FORMAT_PCM_FLOAT, AAUDIO_FORMAT_PCM_I16,
    AAUDIO_PERFORMANCE_MODE_LOW_LATENCY, AAUDIO_PERFORMANCE_MODE_NONE,
    AAUDIO_SHARING_MODE_SHARED, AAUDIO_USAGE_GAME, AAUDIO_CONTENT_TYPE_MUSIC
};
typedef int32_t aaudio_data_callback_result_t, aaudio_stream_state_t, aaudio_result_t, aaudio_format_t;
typedef struct stream AAudioStream, AAudioStreamBuilder;
struct stream {
    int32_t state, device, rate, channels, format, performance, callback, burst;
    int32_t (*data)(AAudioStream *, void *, void *, int32_t);
    void (*error)(AAudioStream *, void *, int32_t);
    void *context;
};
static AAudioStream device;
static int next_burst, opened, closed, mismatch;
static int __android_log_print(int level, const char *tag, const char *fmt, ...) {
    (void)level; (void)tag; (void)fmt; return 0;
}
static const char *AAudio_convertResultToText(int result) { (void)result; return "test"; }
static int AAudio_createStreamBuilder(AAudioStreamBuilder **b) {
    assert(opened == closed);
    device = (AAudioStream){.burst = next_burst};
    *b = &device; return AAUDIO_OK;
}
#define SET(name, member) static void AAudioStreamBuilder_set##name(AAudioStreamBuilder *b, int32_t v) { b->member = v; }
#define GET(name, member) static inline int32_t AAudioStream_get##name(AAudioStream *s) { return s->member; }
SET(DeviceId, device) SET(SampleRate, rate) SET(ChannelCount, channels) SET(Format, format)
SET(PerformanceMode, performance) SET(FramesPerDataCallback, callback)
GET(DeviceId, device) GET(SampleRate, rate) GET(ChannelCount, channels) GET(Format, format)
GET(PerformanceMode, performance) GET(FramesPerDataCallback, callback) GET(FramesPerBurst, burst)
GET(State, state)
#undef GET
#undef SET
static inline int32_t AAudioStream_getBufferSizeInFrames(AAudioStream *s) { return s->burst * 2; }
static inline int32_t AAudioStream_getXRunCount(AAudioStream *s) { (void)s; return 0; }
#define AAudioStreamBuilder_setDirection(b, v) assert((v) == AAUDIO_DIRECTION_OUTPUT)
#define AAudioStreamBuilder_setSharingMode(b, v) assert((v) == AAUDIO_SHARING_MODE_SHARED)
#define AAudioStreamBuilder_setUsage(b, v) assert((v) == AAUDIO_USAGE_GAME)
#define AAudioStreamBuilder_setContentType(b, v) assert((v) == AAUDIO_CONTENT_TYPE_MUSIC)
#define AAudioStreamBuilder_setDataCallback(b, fn, ctx) ((b)->data = (fn), (b)->context = (ctx))
#define AAudioStreamBuilder_setErrorCallback(b, fn, ctx) ((b)->error = (fn), (b)->context = (ctx))
static int AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **s) {
    assert(b->rate == 48000 && b->channels == 2 && b->format == AAUDIO_FORMAT_PCM_I16);
    assert(b->callback == 240 && b->data && b->error);
    if (mismatch == 1) b->rate = 44100;
    if (mismatch == 2) b->channels = 1;
    if (mismatch == 3) b->format = AAUDIO_FORMAT_PCM_FLOAT;
    *s = b; ++opened; return AAUDIO_OK;
}
static int AAudioStreamBuilder_delete(AAudioStreamBuilder *b) { (void)b; return AAUDIO_OK; }
static int AAudioStream_requestStart(AAudioStream *s) { s->state = AAUDIO_STREAM_STATE_STARTED; return AAUDIO_OK; }
static int AAudioStream_requestStop(AAudioStream *s) { s->state = AAUDIO_STREAM_STATE_STOPPED; return AAUDIO_OK; }
static int AAudioStream_close(AAudioStream *s) { s->state = AAUDIO_STREAM_STATE_CLOSED; ++closed; return AAUDIO_OK; }
static int AAudioStream_waitForStateChange(AAudioStream *s, int state, int *out, int64_t timeout) {
    (void)state; (void)timeout; *out = s->state; return AAUDIO_OK;
}

#include "audiotoolbox_aaudio.c"

enum { BLOCK = 240, BATCH = BLOCK * 8 };
static _Atomic unsigned generated;
static _Thread_local int in_batch, remaining;
static int16_t tag(unsigned frame) { return (int16_t)(1 + frame % 32000); }

// The guest supplies four blocks. During a contiguous batch on the device thread
// the guest cannot refill them. Separate, paced renders can draw new blocks.
static OSStatus render(void *ref, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *ts,
                       UInt32 bus, UInt32 frames, AudioBufferList *bl) {
    (void)ref; (void)flags; (void)ts;
    assert(bus == 0 && bl->mNumberBuffers == 1 && bl->mBuffers[0].mNumberChannels == 2);
    assert(bl->mBuffers[0].mDataByteSize == 4 * frames);
    int16_t *pcm = bl->mBuffers[0].mData;
    unsigned count = in_batch && frames > (unsigned)remaining ? (unsigned)remaining : frames;
    if (in_batch) remaining -= count;
    unsigned start = atomic_load(&generated);
    for (unsigned i = 0; i < count; ++i) {
        pcm[2*i] = tag(start+i);
        pcm[2*i+1] = -pcm[2*i];
    }
    memset(pcm + 2*count, 0, (frames - count) * 4);
    atomic_store(&generated, start + count);
    return noErr;
}

static void delay_ms(int ms) {
    struct timespec delay = {0, ms * 1000000L};
    while (nanosleep(&delay, &delay)) {}
}

static void request(int16_t *pcm, int frames) {
    assert(device.state == AAUDIO_STREAM_STATE_STARTED);
    memset(pcm, 0xa5, 4 * frames);
    in_batch = 1; remaining = 4 * BLOCK;
    for (int i = 0; i < frames; i += BLOCK)
        assert(device.data(&device, device.context, pcm + 2*i, BLOCK) == AAUDIO_CALLBACK_RESULT_CONTINUE);
    in_batch = 0;
}

static void speaker(void) {
    int16_t pcm[BLOCK * 2];
    unsigned start = atomic_load(&generated);
    request(pcm, BLOCK);
    assert(atomic_load(&generated) == start + BLOCK);
    for (int i = 0; i < BLOCK; ++i)
        assert(pcm[2*i] == tag(start+i) && pcm[2*i+1] == -pcm[2*i]);
}

// Test both a reported large burst and an output that nominally uses small
// bursts but actually requests eight callbacks in quick succession.
static void external(AudioUnit u, int learn) {
    int16_t pcm[BATCH * 2];
    unsigned expected = atomic_load(&generated), consecutive = 0;
    if (!learn) assert(!AudioOutputUnitStart(u));
    for (int b = 0; b < (learn ? 16 : 8); ++b) {
        // Give a busy CI machine extra time for the paced worker to refill.
        if (consecutive >= BATCH)
            for (int i = 0; i < 100 && atomic_load(&generated) < expected + BATCH; ++i) delay_ms(1);
        request(pcm, BATCH);
        for (int i = 0; i < BATCH; ++i) {
            if ((!consecutive || learn) && pcm[2*i] == 0 && pcm[2*i+1] == 0) {
                consecutive = 0; // prefill or initial burst detection
                continue;
            }
            if (pcm[2*i] != tag(expected) || pcm[2*i+1] != -tag(expected)) {
                fprintf(stderr, "batch %d frame %d: expected %d, got %d\n", b, i, tag(expected), pcm[2*i]);
                assert(0);
            }
            ++consecutive; ++expected;
        }
        dm_aaudio_service(u);
        delay_ms(40);
    }
    assert(consecutive >= 4 * BATCH);
}

int main(void) {
    AudioUnit u = NULL;
    AudioComponentDescription d = {.componentType = kAudioUnitType_Output};
    AudioStreamBasicDescription fmt = {.mSampleRate = 48000, .mFormatID = kAudioFormatLinearPCM,
        .mChannelsPerFrame = 2, .mBytesPerFrame = 4, .mBitsPerChannel = 16};
    AURenderCallbackStruct cb = {render, NULL};
    assert(!AudioComponentInstanceNew(AudioComponentFindNext(NULL, &d), &u));
    assert(!AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &fmt, sizeof fmt));
    assert(!AudioUnitSetProperty(u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb));
    assert(!AudioUnitInitialize(u));
    next_burst = BLOCK;
    // The stream's client format must match the guest frame layout and clock.
    for (mismatch = 3; mismatch; --mismatch) {
        assert(AudioOutputUnitStart(u) == kAudioUnitErr_FormatNotSupported);
        assert(opened == closed && !atomic_load(&generated));
    }
    assert(!AudioOutputUnitStart(u));
    speaker();
    assert(!AudioOutputUnitStop(u));
    dm_aaudio_set_device(17);
    assert(dm_aaudio_route_stale(u));
    next_burst = BATCH;
    external(u, 0);
    assert(device.device == 17 && !dm_aaudio_route_stale(u));
    assert(!AudioOutputUnitStop(u));
    unsigned held = atomic_load(&generated);
    int16_t muted[BATCH * 2];
    request(muted, BATCH);
    for (int i = 0; i < 2 * BATCH; ++i) assert(!muted[i]);
    delay_ms(40);
    assert(atomic_load(&generated) == held);
    external(u, 0);
    device.state = AAUDIO_STREAM_STATE_DISCONNECTED;
    device.error(&device, device.context, AAUDIO_ERROR_DISCONNECTED);
    assert(dm_aaudio_get_device() == 0);
    assert(!AudioOutputUnitStop(u));
    next_burst = BLOCK;
    assert(!AudioOutputUnitStart(u) && device.device == 0);
    speaker();
    // The system can move the default stream in place. Keep the nominal
    // burst small throughout to force discovery through the actual callbacks.
    device.device = 23;
    for (int i = 0; i < 5; ++i) dm_aaudio_service(u);
    int before = opened;
    external(u, 1);
    device.device = 3;
    for (int i = 0; i < 5; ++i) dm_aaudio_service(u);
    assert(opened == before && !dm_aaudio_get_device());
    speaker();
    assert(!AudioOutputUnitStop(u));
    assert(!AudioUnitUninitialize(u));
    assert(!AudioComponentInstanceDispose(u));
    assert(opened == closed);
    return 0;
}
