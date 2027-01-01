/*
 * SW2XBOX video: the AAudio calls hakuX's APU output makes (native/dev/apu/out.c),
 * on libnx's audout (48 kHz, stereo, 16-bit, as the APU's output). A thread asks the
 * stream's data callback for a buffer at a time and queues it; three buffers in
 * flight keep the latency near three callbacks.
 */
#include <switch.h>

#include <malloc.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

#include "aaudio/AAudio.h"

#define NBUF 3

struct AAudioStreamBuilder {
    int32_t frames;
    AAudioStream_dataCallback data;
    void *user;
};

struct AAudioStream {
    int32_t frames;
    AAudioStream_dataCallback data;
    void *user;
    Thread thread;
    volatile bool run, paused, thread_made;
    AudioOutBuffer buf[NBUF];
    void *mem[NBUF];
    size_t size;
};

static bool g_audout;
static AAudioStream *g_stream;   /* the open one, stopped at the exit */
static struct AAudioStreamBuilder g_builder;

extern void nc_log(const char *tag, const char *fmt, ...);

aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **b)
{
    memset(&g_builder, 0, sizeof(g_builder));
    *b = &g_builder;
    return AAUDIO_OK;
}
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setFramesPerDataCallback(AAudioStreamBuilder *b, int32_t v) { b->frames = v; }
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback c, void *u)
{
    b->data = c;
    b->user = u;
}
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback c, void *u)
{
    (void)b; (void)c; (void)u;
}
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b) { (void)b; return AAUDIO_OK; }

aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **out)
{
    *out = NULL;
    if (!g_audout) {
        Result rc = audoutInitialize();
        if (R_FAILED(rc)) {
            nc_log("sw2xbox-audio", "audoutInitialize failed: %x", rc);
            return AAUDIO_ERROR_UNAVAILABLE;
        }
        rc = audoutStartAudioOut();
        if (R_FAILED(rc)) {
            nc_log("sw2xbox-audio", "audoutStartAudioOut failed: %x", rc);
            audoutExit();
            return AAUDIO_ERROR_UNAVAILABLE;
        }
        g_audout = true;
        nc_log("sw2xbox-audio", "audout: %u Hz, %u channels, format %d", audoutGetSampleRate(), audoutGetChannelCount(),
               (int)audoutGetPcmFormat());
    }
    AAudioStream *s = calloc(1, sizeof(*s));
    if (!s) {
        return AAUDIO_ERROR_UNAVAILABLE;
    }
    s->frames = b->frames > 0 ? b->frames : 1024;
    s->data = b->data;
    s->user = b->user;
    s->size = ((size_t)s->frames * 4 + 0xfff) & ~(size_t)0xfff;
    for (int i = 0; i < NBUF; i++) {
        s->mem[i] = memalign(0x1000, s->size);
        if (!s->mem[i]) {
            return AAUDIO_ERROR_UNAVAILABLE;
        }
        memset(s->mem[i], 0, s->size);
    }
    *out = s;
    g_stream = s;
    return AAUDIO_OK;
}

static void pump(void *arg)
{
    AAudioStream *s = arg;
    extern void sw2_thread_name_self(const char *);
    sw2_thread_name_self("audio");
    bool queued[NBUF] = {false};
    while (s->run) {
        int free_i = -1;
        for (int i = 0; i < NBUF; i++) {
            if (!queued[i]) {
                free_i = i;
                break;
            }
        }
        if (free_i < 0) {
            AudioOutBuffer *rel = NULL;
            u32 count = 0;
            if (R_SUCCEEDED(audoutWaitPlayFinish(&rel, &count, 100000000ull))) {
                for (int i = 0; i < NBUF; i++) {
                    if (rel == &s->buf[i]) {
                        queued[i] = false;
                    }
                }
            }
            while (R_SUCCEEDED(audoutGetReleasedAudioOutBuffer(&rel, &count)) && count && rel) {
                for (int i = 0; i < NBUF; i++) {
                    if (rel == &s->buf[i]) {
                        queued[i] = false;
                    }
                }
            }
            continue;
        }
        if (s->paused) {
            memset(s->mem[free_i], 0, (size_t)s->frames * 4);
        } else {
            s->data(s, s->user, s->mem[free_i], s->frames);
        }
        AudioOutBuffer *b = &s->buf[free_i];
        b->next = NULL;
        b->buffer = s->mem[free_i];
        b->buffer_size = s->size;
        b->data_size = (u64)s->frames * 4;
        b->data_offset = 0;
        if (R_SUCCEEDED(audoutAppendAudioOutBuffer(b))) {
            queued[free_i] = true;
        } else {
            svcSleepThread(5000000ll);
        }
    }
}

aaudio_result_t AAudioStream_requestStart(AAudioStream *s)
{
    s->paused = false;
    if (s->thread_made) {
        return AAUDIO_OK;
    }
    s->run = true;
    if (R_FAILED(threadCreate(&s->thread, pump, s, NULL, 0x8000, 0x2B, -2)) || R_FAILED(threadStart(&s->thread))) {
        s->run = false;
        return AAUDIO_ERROR_UNAVAILABLE;
    }
    s->thread_made = true;
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_requestPause(AAudioStream *s)
{
    s->paused = true;
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_requestStop(AAudioStream *s)
{
    if (s->thread_made) {
        s->run = false;
        threadWaitForExit(&s->thread);
        threadClose(&s->thread);
        s->thread_made = false;
    }
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_close(AAudioStream *s)
{
    if (g_stream == s) {
        g_stream = NULL;
    }
    AAudioStream_requestStop(s);
    bool flushed;
    audoutFlushAudioOutBuffers(&flushed);
    for (int i = 0; i < NBUF; i++) {
        free(s->mem[i]);
    }
    free(s);
    return AAUDIO_OK;
}

const char *AAudio_convertResultToText(aaudio_result_t r)
{
    return r == AAUDIO_OK ? "ok" : "audout unavailable";
}

/* At the app's exit (main.c): audout's session closed. */
void sw2_audio_exit(void)
{
    if (g_stream) {
        AAudioStream_requestStop(g_stream);
    }
    if (g_audout) {
        audoutStopAudioOut();
        audoutExit();
        g_audout = false;
    }
}
