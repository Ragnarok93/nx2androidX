// Android port: an AudioUnit output unit on AAudio (dm/android/compat/include/AudioToolbox/AudioToolbox.h).
// The guest always produces interleaved PCM at the unit's rate. Feed regular
// low-latency callbacks directly, and bridge batched mixer pulls with a FIFO.
#include <AudioToolbox/AudioToolbox.h>
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <sched.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/resource.h>
#include "aaudio_pacer.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "audio_route_policy.h"

typedef struct {
    audio_fifo fifo;
    AudioUnit unit;
    pthread_t thread;
    _Atomic int running, begun;
} audio_pacer;

struct dm_audio_component { int unused; };
struct dm_audio_unit {
    AudioStreamBasicDescription fmt; int have_fmt;
    AURenderCallbackStruct cb;
    int32_t frames_hint;
    AAudioStream *st;
    int32_t requested_device, actual_device, route_ticks;
    _Atomic uint64_t sample_time;
    uint64_t stop_time;    // sample_time at the unit's last stop: unchanged at the next start = the stream stopped calling back (a stall), so it is opened again
    _Atomic int failed;    // the error callback came (disconnected): the next start opens a new stream
    _Atomic int held, in_cb;   // held: stopped, the stream calls back with silence and never into the host (AudioOutputUnitStop); in_cb: data callbacks running
    uint64_t rendered, report_frame;
    uint32_t quantum;
    audio_batch batch;
    _Atomic uint32_t batch_frames;
    _Atomic(audio_pacer *) pacer;
    int pace_failed;
    _Atomic uint64_t held_frames;  // silence played since the stop: past HOLD_MAX the stream stops itself
};
static struct dm_audio_component g_output;
static _Atomic int32_t g_output_device;
void dm_aaudio_set_device(int32_t id) { atomic_store(&g_output_device, id); }
int32_t dm_aaudio_get_device(void) { return atomic_load(&g_output_device); }
int dm_aaudio_route_stale(AudioUnit u) { return u && (atomic_load(&u->failed) || u->requested_device != atomic_load(&g_output_device)); }

AudioComponent AudioComponentFindNext(AudioComponent after, const AudioComponentDescription *d) {
    return !after && d && d->componentType == kAudioUnitType_Output ? &g_output : NULL;
}
OSStatus AudioComponentInstanceNew(AudioComponent c, AudioComponentInstance *out) {
    if (c != &g_output) return kAudio_UnimplementedError;
    *out = calloc(1, sizeof **out); return *out ? noErr : -1;
}
OSStatus AudioUnitSetProperty(AudioUnit u, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement el, const void *data, UInt32 size) {
    (void)scope; (void)el;
    switch (id) {
    case kAudioUnitProperty_StreamFormat:
        if (size < sizeof u->fmt) return -50;
        memcpy(&u->fmt, data, sizeof u->fmt);
        if (u->fmt.mFormatID != kAudioFormatLinearPCM || (u->fmt.mFormatFlags & kAudioFormatFlagIsNonInterleaved)) return kAudioUnitErr_FormatNotSupported;
        if (!(u->fmt.mFormatFlags & kAudioFormatFlagIsFloat) && u->fmt.mBitsPerChannel != 16) return kAudioUnitErr_FormatNotSupported;
        uint32_t stride = (u->fmt.mFormatFlags & kAudioFormatFlagIsFloat) ? 4 : 2;
        if (!u->fmt.mChannelsPerFrame || u->fmt.mChannelsPerFrame > 32 || u->fmt.mBytesPerFrame != stride * u->fmt.mChannelsPerFrame ||
            !(u->fmt.mSampleRate >= 8000 && u->fmt.mSampleRate <= 384000)) return kAudioUnitErr_FormatNotSupported;
        u->quantum = (uint32_t)(u->fmt.mSampleRate / 200);
        u->have_fmt = 1; return noErr;
    case kAudioUnitProperty_SetRenderCallback: if (size < sizeof u->cb) return -50; memcpy(&u->cb, data, sizeof u->cb); return noErr;
    case kAudioDevicePropertyBufferFrameSize: if (size >= 4) u->frames_hint = (int32_t)*(const UInt32 *)data; return noErr;
    default: return noErr;
    }
}
OSStatus AudioUnitInitialize(AudioUnit u) { return u->have_fmt && u->cb.inputProc ? noErr : -50; }

static uint64_t audio_now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void render_pcm(AudioUnit u, void *audio, uint32_t frames, uint64_t now) {
    AudioBufferList bl = {1, {{u->fmt.mChannelsPerFrame, frames * u->fmt.mBytesPerFrame, audio}}};
    AudioUnitRenderActionFlags fl = 0;
    AudioTimeStamp ts = {.mSampleTime = (Float64)u->rendered, .mHostTime = now};
    if (u->cb.inputProc(u->cb.inputProcRefCon, &fl, &ts, 0, frames, &bl)) memset(audio, 0, (size_t)frames * u->fmt.mBytesPerFrame);
    u->rendered += frames;
}

// Only large or repeatedly bunched routes pay for a thread or extra latency.
// Absolute deadlines avoid accumulating sleep jitter. Keep a little headroom
// for clock drift, without ever issuing a burst of guest pulls after a stall.
static void *pace_thread(void *arg) {
    audio_pacer *p = arg;
    audio_fifo *q = &p->fifo;
#ifdef __ANDROID__
    pthread_setname_np(pthread_self(), "dm-audio-pace");
    (void)setpriority(PRIO_PROCESS, 0, -10);
#endif
    uint64_t period = (uint64_t)q->quantum * 1000000000ull / (uint32_t)p->unit->fmt.mSampleRate;
    uint64_t deadline = audio_now_ns(), next = deadline;
    while (atomic_load(&p->running)) {
        uint64_t now = audio_now_ns();
        if (now < next) {
            struct timespec delay = {0, (long)(next - now)};
            nanosleep(&delay, NULL);
            continue;
        }
        // During live activation the direct callback owns the guest's single
        // consumer until the first callback that observes the new FIFO.
        uint64_t w = atomic_load_explicit(&q->written, memory_order_relaxed);
        uint64_t ready = w - atomic_load_explicit(&q->read, memory_order_acquire);
        if (!atomic_load(&p->begun) || ready >= atomic_load(&q->goal) + q->quantum) {
            next = deadline = now + period;
            continue;
        }
        // Keep the clock through short scheduler stalls. Bound catch-up to
        // one block per 3 ms and forget long suspensions. If the output
        // clock runs slightly faster, rebuild the reserve gradually.
        if (now - deadline > 100000000ull) deadline = now;
        deadline += ready < 3 * q->quantum ? period * 95 / 100 : period;
        next = now + period * 3 / 5;
        if (next < deadline) next = deadline;
        render_pcm(p->unit, q->pcm + (w % q->capacity) * q->stride, q->quantum, now);
        atomic_store_explicit(&q->written, w + q->quantum, memory_order_release);
    }
    return NULL;
}

// Called on the control thread (start or watchdog), never from AAudio.
static void start_pacer(AudioUnit u) {
    uint32_t burst = atomic_load(&u->batch_frames);
    if (!burst || atomic_load(&u->pacer) || u->pace_failed) return;
    audio_pacer *p = calloc(1, sizeof *p);
    if (p) {
        audio_fifo *q = &p->fifo;
        q->stride = u->fmt.mBytesPerFrame;
        q->quantum = u->quantum;
        q->capacity = PACE_SLOTS * q->quantum;
        atomic_store(&q->goal, audio_prefill(q->quantum, burst));
        q->pcm = calloc(q->capacity, q->stride);
        p->unit = u;
        atomic_store(&p->running, 1);
        if (q->pcm && !pthread_create(&p->thread, NULL, pace_thread, p)) {
            atomic_store(&u->pacer, p);
            fprintf(stderr, "[dm] AAudio paced output: device %d, burst %u, prefill %u frames\n",
                    AAudioStream_getDeviceId(u->st), burst, atomic_load(&q->goal));
            return;
        }
        free(q->pcm); free(p);
    }
    u->pace_failed = 1;
    fprintf(stderr, "[dm] [RED] AAudio output worker unavailable, continuing with direct callbacks\n");
}

static void hold_output(AudioUnit u) {
    atomic_store(&u->held, 1);
    while (atomic_load(&u->in_cb)) sched_yield();
    audio_pacer *p = atomic_exchange(&u->pacer, NULL);
    if (p) {
        atomic_store(&p->running, 0);
        pthread_join(p->thread, NULL);
        free(p->fifo.pcm); free(p);
    }
    u->batch = (audio_batch){0};
    u->stop_time = atomic_load(&u->sample_time);
}

uint64_t dm_aaudio_device_frames(AudioUnit u) { return atomic_load(&u->sample_time); }

// The host's watchdog owns stream changes. Include device-side starvation in
// the exported game log even if the guest itself supplied every block.
void dm_aaudio_service(AudioUnit u) {
    // System-default routing can change without a disconnect. On an actual
    // device change discard old PCM and measure the new route from scratch.
    // A zero ID is unresolved and is common at stream startup.
    if (++u->route_ticks == 5) {
        u->route_ticks = 0;
        int32_t device = AAudioStream_getDeviceId(u->st);
        if (device > 0 && u->actual_device > 0 && device != u->actual_device) {
            hold_output(u);
            atomic_store(&u->batch_frames, 0);
            atomic_store(&u->held_frames, 0);
            atomic_store(&u->held, 0);
            fprintf(stderr, "[dm] AAudio device changed %d -> %d, measuring callback timing again\n", u->actual_device, device);
        }
        if (device > 0) u->actual_device = device;
    }
    start_pacer(u);
    uint64_t frames = dm_aaudio_device_frames(u);
    if (frames - u->report_frame < (uint64_t)u->fmt.mSampleRate * 10) return;
    u->report_frame = frames;
    audio_pacer *p = atomic_load(&u->pacer);
    fprintf(stderr, "[dm] AAudio device %d: %s, %llu device frames, %llu FIFO frames missing, %d xruns\n",
            AAudioStream_getDeviceId(u->st), p ? "paced" : "direct", (unsigned long long)frames,
            p ? (unsigned long long)atomic_load(&p->fifo.missing) : 0ull, AAudioStream_getXRunCount(u->st));
}

enum { HOLD_MAX_S = 60 };
static aaudio_data_callback_result_t on_data(AAudioStream *st, void *ud, void *audio, int32_t frames) {
    (void)st;
    AudioUnit u = ud;
    if (frames <= 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;
    atomic_fetch_add(&u->in_cb, 1);
    atomic_fetch_add(&u->sample_time, (uint64_t)frames);
    int end = 0;
    if (atomic_load(&u->held)) {
        memset(audio, 0, (size_t)frames * u->fmt.mBytesPerFrame);
        end = atomic_fetch_add(&u->held_frames, (uint64_t)frames) + frames > (uint64_t)(u->fmt.mSampleRate * HOLD_MAX_S);
    } else {
        audio_pacer *p = atomic_load(&u->pacer);
        if (p) {
            atomic_store(&p->begun, 1);
            audio_fifo_read(&p->fifo, audio, (uint32_t)frames);
        } else {
            uint64_t now = audio_now_ns();
            uint32_t burst = audio_batch_observe(&u->batch, now, (uint32_t)frames, u->quantum);
            if (burst) atomic_store(&u->batch_frames, burst);
            render_pcm(u, audio, (uint32_t)frames, now);
        }
    }
    atomic_fetch_sub(&u->in_cb, 1);
    return end ? AAUDIO_CALLBACK_RESULT_STOP : AAUDIO_CALLBACK_RESULT_CONTINUE;
}
static void on_error(AAudioStream *st, void *ud, aaudio_result_t err) {
    (void)st; AudioUnit u = ud; atomic_store(&u->failed, 1);
    if (err == AAUDIO_ERROR_DISCONNECTED && audio_route_fallback(&g_output_device, u->requested_device))
        __android_log_print(ANDROID_LOG_WARN, "dmhost", "AAudio selected device disconnected; falling back to system output");
    __android_log_print(ANDROID_LOG_WARN, "dmhost", "AAudio stream error %d (%s): the host's watchdog restarts it", err, AAudio_convertResultToText(err));
}
// requestStop only asks: the data callback may still be running after it returns, and the host frees the output it pulls from once the unit is stopped
// (hle_audio.c au_close; games close and open outputs when the operation mode changes). So ending a stream (uninitialize, dispose, opening a new one) waits
// until it is stopped, and a stream that does not get there within a second is closed
static void close_stream(AudioUnit u) { if (u->st) { AAudioStream_close(u->st); u->st = NULL; } }
static void stop_stream(AudioUnit u) {
    if (!u->st) return;
    hold_output(u);
    aaudio_stream_state_t s = AAUDIO_STREAM_STATE_UNKNOWN;
    if (AAudioStream_requestStop(u->st) == AAUDIO_OK) {
        s = AAudioStream_getState(u->st);
        for (int i = 0; i < 10 && s != AAUDIO_STREAM_STATE_STOPPED && s != AAUDIO_STREAM_STATE_DISCONNECTED && s != AAUDIO_STREAM_STATE_CLOSED; i++)
            if (AAudioStream_waitForStateChange(u->st, s, &s, 100000000) != AAUDIO_OK) break;
    }
    if (s != AAUDIO_STREAM_STATE_STOPPED) close_stream(u);
}

OSStatus AudioOutputUnitStart(AudioUnit u) {
    // A stop and start (the pause menu holds the game, the app goes to the background) go on with the same stream, which played silence meanwhile. Each new
    // stream is a new AudioFlinger track, and on the Legion Y700 the app's first was a fast track (bypassing the output's Dolby DAP effect), the ones after it
    // normal mixer tracks through it: the sound got louder after the pause menu (13 Sentinels, four toggles: track 1536 frames fast, then four of 2886; the
    // game's own samples at -30 dBFS throughout). Nor is the stream stopped and started again: on a Legion Y700 (TB322FC, Android 16) a restarted stream left
    // Unicorn Overlord's CRI output short in every other callback for good (998 underruns of 2000, 25% of the sound zero padding; the same 200 callbacks a
    // second), where a new stream had none. A stream that failed, stopped itself (HOLD_MAX_S), or did not call back since the stop (the watchdog's retry after
    // a stall) is opened again
    if (u->st && u->requested_device == atomic_load(&g_output_device) && !atomic_load(&u->failed) && AAudioStream_getState(u->st) == AAUDIO_STREAM_STATE_STARTED && (!atomic_load(&u->held) || atomic_load(&u->sample_time) != u->stop_time)) {
        start_pacer(u); atomic_store(&u->held, 0); return noErr; }
    stop_stream(u); close_stream(u);
    atomic_store(&u->failed, 0); atomic_store(&u->held, 1); u->pace_failed = 0;
    AAudioStreamBuilder *b; aaudio_result_t r = AAudio_createStreamBuilder(&b);
    if (r != AAUDIO_OK) return r;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    u->requested_device = atomic_load(&g_output_device);
    AAudioStreamBuilder_setDeviceId(b, u->requested_device);
    AAudioStreamBuilder_setSampleRate(b, (int32_t)u->fmt.mSampleRate);
    AAudioStreamBuilder_setChannelCount(b, (int32_t)u->fmt.mChannelsPerFrame);
    aaudio_format_t format = u->fmt.mFormatFlags & kAudioFormatFlagIsFloat ? AAUDIO_FORMAT_PCM_FLOAT : AAUDIO_FORMAT_PCM_I16;
    AAudioStreamBuilder_setFormat(b, format);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_MUSIC);
    // 5 ms callbacks unless the host asks otherwise, as the iOS front end sets its I/O buffer (docs/agents/03-bringup.md "Crackling on iOS only"): left to itself AAudio
    // on the Legion Y700 called back with 6-960 frames, more than Tales of Eternia Remastered's CRI output keeps queued (about 2 blocks), so 2600 of 2000 callbacks
    // underran and 11% of the sound was zero padding; with 240 frames, 0 underruns
    AAudioStreamBuilder_setFramesPerDataCallback(b, u->frames_hint > 0 ? u->frames_hint : (int32_t)(u->fmt.mSampleRate / 200));
    AAudioStreamBuilder_setDataCallback(b, on_data, u);
    AAudioStreamBuilder_setErrorCallback(b, on_error, u);
    r = AAudioStreamBuilder_openStream(b, &u->st);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) { u->st = NULL; return r; }
    // Validate the client layout before any callback can write. Hardware
    // conversion, including HDMI/USB sample-rate conversion, belongs to Android.
    int32_t rate = AAudioStream_getSampleRate(u->st), ch = AAudioStream_getChannelCount(u->st);
    int32_t burst = AAudioStream_getFramesPerBurst(u->st), cb = AAudioStream_getFramesPerDataCallback(u->st);
    u->actual_device = AAudioStream_getDeviceId(u->st); u->route_ticks = 0;
    fprintf(stderr, "[dm] AAudio requested device %d, opened device %d, %d Hz, %d channels, format %d, burst %d, callback %d, buffer %d, performance %d\n",
            u->requested_device, u->actual_device, rate, ch, AAudioStream_getFormat(u->st), burst, cb,
            AAudioStream_getBufferSizeInFrames(u->st), AAudioStream_getPerformanceMode(u->st));
    if (rate != (int32_t)u->fmt.mSampleRate || ch != (int32_t)u->fmt.mChannelsPerFrame || AAudioStream_getFormat(u->st) != format) {
        close_stream(u); return kAudioUnitErr_FormatNotSupported;
    }
    if (cb > burst) burst = cb;
    atomic_store(&u->batch_frames, burst > (int32_t)u->quantum ? (uint32_t)burst : 0);
    start_pacer(u);
    atomic_store(&u->held, 0);
    r = AAudioStream_requestStart(u->st);
    if (r != AAUDIO_OK) { hold_output(u); close_stream(u); return r; }
    return noErr;
}
// A stop holds the stream (silence, see AudioOutputUnitStart): once it returns no callback is inside the host's render callback, and none enters it until
// the next start (held is set before in_cb is read, and each callback counts itself in before it reads held)
OSStatus AudioOutputUnitStop(AudioUnit u) {
    if (!u->st) return noErr;
    atomic_store(&u->held_frames, 0);
    hold_output(u); return noErr;
}
OSStatus AudioUnitUninitialize(AudioUnit u) { stop_stream(u); close_stream(u); return noErr; }
OSStatus AudioComponentInstanceDispose(AudioComponentInstance u) { if (u) { stop_stream(u); close_stream(u); free(u); } return noErr; }
// AudioConverter (AAC → PCM) is on MediaCodec: dm/android/compat/audioconverter_mediacodec.c
