#pragma once
/* SW2XBOX headless: no audio output (the video build: audout). Every stream open fails, so the APU's output
 * (native/dev/apu/out.c) drains its ring at the device's rate without sound. */
#include <stdint.h>
typedef int32_t aaudio_result_t;
typedef int32_t aaudio_data_callback_result_t;
typedef struct AAudioStreamBuilder AAudioStreamBuilder;
typedef struct AAudioStream AAudioStream;
#define AAUDIO_OK 0
#define AAUDIO_ERROR_UNAVAILABLE (-889)
#define AAUDIO_CALLBACK_RESULT_CONTINUE 0
#define AAUDIO_FORMAT_PCM_I16 1
#define AAUDIO_PERFORMANCE_MODE_LOW_LATENCY 12
typedef aaudio_data_callback_result_t (*AAudioStream_dataCallback)(AAudioStream *, void *, void *, int32_t);
typedef void (*AAudioStream_errorCallback)(AAudioStream *, void *, aaudio_result_t);
#ifdef SW2XBOX_VIDEO
/* the video build: on libnx's audout (video/source/aaudio_nx.c) */
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **b);
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *b, int32_t v);
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *b, int32_t v);
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *b, int32_t v);
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, int32_t v);
void AAudioStreamBuilder_setFramesPerDataCallback(AAudioStreamBuilder *b, int32_t v);
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback c, void *u);
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback c, void *u);
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **s);
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b);
aaudio_result_t AAudioStream_requestStart(AAudioStream *s);
aaudio_result_t AAudioStream_requestPause(AAudioStream *s);
aaudio_result_t AAudioStream_requestStop(AAudioStream *s);
aaudio_result_t AAudioStream_close(AAudioStream *s);
const char *AAudio_convertResultToText(aaudio_result_t r);
#else
static inline aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **b) { *b = 0; return AAUDIO_ERROR_UNAVAILABLE; }
static inline void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
static inline void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
static inline void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
static inline void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
static inline void AAudioStreamBuilder_setFramesPerDataCallback(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
static inline void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback c, void *u) { (void)b; (void)c; (void)u; }
static inline void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback c, void *u) { (void)b; (void)c; (void)u; }
static inline aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **s) { (void)b; *s = 0; return AAUDIO_ERROR_UNAVAILABLE; }
static inline aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b) { (void)b; return AAUDIO_OK; }
static inline aaudio_result_t AAudioStream_requestStart(AAudioStream *s) { (void)s; return AAUDIO_ERROR_UNAVAILABLE; }
static inline aaudio_result_t AAudioStream_requestPause(AAudioStream *s) { (void)s; return AAUDIO_OK; }
static inline aaudio_result_t AAudioStream_requestStop(AAudioStream *s) { (void)s; return AAUDIO_OK; }
static inline aaudio_result_t AAudioStream_close(AAudioStream *s) { (void)s; return AAUDIO_OK; }
static inline const char *AAudio_convertResultToText(aaudio_result_t r) { (void)r; return "headless: no audio output"; }
#endif
