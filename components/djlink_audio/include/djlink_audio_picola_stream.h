#ifndef DJLINK_AUDIO_PICOLA_STREAM_H
#define DJLINK_AUDIO_PICOLA_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DJLINK_AUDIO_PICOLA_WINDOW 1920
#define DJLINK_AUDIO_RATE_EVENTS 8u
enum { DJLINK_AUDIO_RATE_BASELINE,DJLINK_AUDIO_RATE_ADOPT,DJLINK_AUDIO_RATE_EOF_TAIL };
typedef struct {
    uint64_t output_frame,source_micro;
    uint32_t sequence,request_sequence,rate_ppm,kind;
} djlink_audio_rate_event_t;
typedef struct {
    djlink_audio_rate_event_t events[DJLINK_AUDIO_RATE_EVENTS];
    uint64_t output_frames;
    uint32_t generation,sequence,request_sequence,applied_request_sequence,source_rate_ppm;
    bool exhausted;
} djlink_audio_rate_journal_t;
typedef struct {
    djlink_audio_rate_event_t events[DJLINK_AUDIO_RATE_EVENTS]; /* Ordered, only after cursor. */
    uint64_t output_frames,source_micro;
    uint32_t generation,sequence,request_sequence,applied_request_sequence,source_rate_ppm,count;
    bool gap;
} djlink_audio_rate_snapshot_t;

typedef size_t (*djlink_audio_picola_period_search_t)(const int16_t *input,
                                                      unsigned min_lag, unsigned max_lag, void *context);

/* Single-owner state; allocate outside a small audio task stack. Fields are
 * private to the implementation. No SDK, heap, task, or file I/O dependencies.
 * All APIs require successful init (except init itself). No buffers may alias
 * each other or state. Init/reset discard all buffered audio; preset is fixed.
 */
typedef struct {
    int16_t input[DJLINK_AUDIO_PICOLA_WINDOW * 2];
    int16_t splice[DJLINK_AUDIO_PICOLA_WINDOW * 2];
    unsigned channels;
    int16_t *guide; // stereo only: external 1920-sample search guide, never aliases input/splice
    size_t buffered, splice_offset, splice_frames, copy_remaining;
    unsigned rate, requested_rate, min_lag, max_lag, remainder;
    unsigned rate_ppm, requested_rate_ppm;
    djlink_audio_picola_period_search_t period_search;
    void *period_context;
    bool eof, initialized;
    uint64_t source_milli;
    uint64_t source_micro;
    djlink_audio_rate_journal_t rate_journal; /* Same audio owner; never read concurrently. */
} djlink_audio_picola_stream_t;

typedef struct {
    size_t consumed, produced;
    bool done;
} djlink_audio_picola_stream_result_t;

bool djlink_audio_picola_stream_init(djlink_audio_picola_stream_t *state,
                                    unsigned rate_permille, unsigned min_lag, unsigned max_lag);
/* All counts stay in frames. Stereo buffers are interleaved; guide has 1920 s16
 * entries and lives as long as state (the target reuses its startup PIE probe). */
bool djlink_audio_picola_stream_init_stereo(djlink_audio_picola_stream_t *state,
    unsigned rate_permille, unsigned min_lag, unsigned max_lag, int16_t guide[DJLINK_AUDIO_PICOLA_WINDOW]);
void djlink_audio_picola_stream_reset(djlink_audio_picola_stream_t *state);
/* Configure on an empty, initialized state. NULL restores scalar search.
 * Callback must return min_lag..max_lag and is retained by reset. */
bool djlink_audio_picola_stream_set_search(djlink_audio_picola_stream_t *state,
                                          djlink_audio_picola_period_search_t search, void *context);
/* Applied after pending splice output. Remaining copy duration is rescaled by
 * old/new distance from unity (rounded up); unity clears it. Invalid rate
 * or a finished input stream is rejected without changing state. */
bool djlink_audio_picola_stream_set_rate(djlink_audio_picola_stream_t *state, unsigned rate_permille);
bool djlink_audio_picola_stream_set_rate_ppm(djlink_audio_picola_stream_t *state, unsigned rate_ppm);
/* Read by the same owner, or after ownership handoff. No atomics/seqlock or
 * live pointer publication. A cursor from another generation/evicted history
 * reports gap; exhaustion stays invalid until a new source is initialized. */
bool djlink_audio_picola_stream_rate_snapshot(const djlink_audio_picola_stream_t *,
    uint32_t generation,uint32_t after_sequence,djlink_audio_rate_snapshot_t *);
/* Call only after all input has actually been consumed by process. Idempotent.
 * Then process(NULL, 0, ...) until result.done. No synthetic EOF padding.
 */
bool djlink_audio_picola_stream_finish(djlink_audio_picola_stream_t *state);
/* Arbitrary block sizes. NULL allowed only with corresponding count zero.
 * Output capacity zero consumes nothing. No progress with output space means
 * more input is required (unless done). Invalid calls change nothing, including
 * result. EOF short windows pass through at unity; final duration is approximate.
 */
bool djlink_audio_picola_stream_process(djlink_audio_picola_stream_t *state,
                                       const int16_t *input, size_t input_frames,
                                       int16_t *output, size_t output_capacity,
                                       djlink_audio_picola_stream_result_t *result);

#endif
