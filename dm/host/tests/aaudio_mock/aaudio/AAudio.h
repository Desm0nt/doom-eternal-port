// [5.5f.4, 6.6] A stand-in for the NDK's <aaudio/AAudio.h> for the host tests (t_aaudio.c): only what hle_audio.c uses; t_aaudio.c implements the calls
// with fault injection (an open or a start that fails, a late data callback after requestStop, a disconnect raised from AAudio's own thread).
#pragma once
#include <stdint.h>
typedef int32_t aaudio_result_t;
typedef int32_t aaudio_data_callback_result_t;
typedef int32_t aaudio_direction_t, aaudio_format_t, aaudio_performance_mode_t, aaudio_usage_t, aaudio_content_type_t;
typedef struct AAudioStreamStruct AAudioStream;
typedef struct AAudioStreamBuilderStruct AAudioStreamBuilder;
enum { AAUDIO_OK = 0, AAUDIO_ERROR_BASE = -900, AAUDIO_ERROR_DISCONNECTED = -899, AAUDIO_ERROR_INTERNAL = -896, AAUDIO_ERROR_INVALID_STATE = -895,
       AAUDIO_ERROR_UNAVAILABLE = -889 };
enum { AAUDIO_CALLBACK_RESULT_CONTINUE = 0, AAUDIO_CALLBACK_RESULT_STOP = 1 };
enum { AAUDIO_DIRECTION_OUTPUT = 0, AAUDIO_FORMAT_PCM_I16 = 1, AAUDIO_PERFORMANCE_MODE_NONE = 10, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY = 12, AAUDIO_USAGE_GAME = 14,
       AAUDIO_CONTENT_TYPE_SONIFICATION = 4, AAUDIO_SHARING_MODE_EXCLUSIVE = 0, AAUDIO_SHARING_MODE_SHARED = 1, AAUDIO_ERROR_TIMEOUT = -885 };
typedef int32_t aaudio_sharing_mode_t;
typedef aaudio_data_callback_result_t (*AAudioStream_dataCallback)(AAudioStream *stream, void *userData, void *audioData, int32_t numFrames);
typedef void (*AAudioStream_errorCallback)(AAudioStream *stream, void *userData, aaudio_result_t error);
const char *AAudio_convertResultToText(aaudio_result_t r);
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **b);
void AAudioStreamBuilder_setDirection(AAudioStreamBuilder *b, aaudio_direction_t v);
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *b, int32_t v);
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *b, int32_t v);
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *b, aaudio_format_t v);
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, aaudio_performance_mode_t v);
void AAudioStreamBuilder_setUsage(AAudioStreamBuilder *b, aaudio_usage_t v);
void AAudioStreamBuilder_setContentType(AAudioStreamBuilder *b, aaudio_content_type_t v);
void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder *b, aaudio_sharing_mode_t v);              // [6.6]
void AAudioStreamBuilder_setFramesPerDataCallback(AAudioStreamBuilder *b, int32_t v);                  // [6.6]
void AAudioStreamBuilder_setBufferCapacityInFrames(AAudioStreamBuilder *b, int32_t v);                 // [6.6]
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback cb, void *user);
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback cb, void *user);
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **s);
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b);
int32_t AAudioStream_getChannelCount(AAudioStream *s);
int32_t AAudioStream_getSampleRate(AAudioStream *s);
aaudio_performance_mode_t AAudioStream_getPerformanceMode(AAudioStream *s);
int32_t AAudioStream_getFramesPerBurst(AAudioStream *s);
int32_t AAudioStream_getBufferSizeInFrames(AAudioStream *s);
int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream *s);
aaudio_result_t AAudioStream_setBufferSizeInFrames(AAudioStream *s, int32_t frames);                  // [6.6]
int32_t AAudioStream_getFramesPerDataCallback(AAudioStream *s);                                        // [6.6]
int32_t AAudioStream_getXRunCount(AAudioStream *s);                                                    // [6.6]
aaudio_result_t AAudioStream_requestStart(AAudioStream *s);
aaudio_result_t AAudioStream_requestStop(AAudioStream *s);
aaudio_result_t AAudioStream_close(AAudioStream *s);
