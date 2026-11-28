#include "djlink_rate.h"
#include "djlink_audio_picola_stream.h"
#include "djlink_audio_picola_internal.h"
#include <assert.h>
#include <string.h>

static size_t minimum(size_t first, size_t second)
{
    return first < second ? first : second;
}

static unsigned delta(unsigned rate)
{
    return rate > DJLINK_RATE_UNITY_PPM ? rate - DJLINK_RATE_UNITY_PPM : DJLINK_RATE_UNITY_PPM - rate;
}

static void rate_event(djlink_audio_picola_stream_t *s,unsigned rate,unsigned kind)
{
    djlink_audio_rate_journal_t *j=&s->rate_journal;
    j->source_rate_ppm=rate;
    if(j->exhausted) return;
    if(j->sequence==UINT32_MAX) {j->exhausted=true;return;}
    uint32_t sequence=++j->sequence;
    j->events[(sequence-1)%DJLINK_AUDIO_RATE_EVENTS]=(djlink_audio_rate_event_t){
        .output_frame=j->output_frames,.source_micro=s->source_micro,.sequence=sequence,
        .request_sequence=j->applied_request_sequence,.rate_ppm=rate,.kind=kind};
}
static void rate_advance(djlink_audio_picola_stream_t *s,size_t frames,unsigned rate)
{
    if(!frames) return;
    djlink_audio_rate_journal_t *j=&s->rate_journal;
    if(j->source_rate_ppm!=rate) rate_event(s,rate,DJLINK_AUDIO_RATE_EOF_TAIL);
    if(UINT64_MAX-j->output_frames<frames || frames>(UINT64_MAX-s->source_micro)/rate)
        j->exhausted=true;
    if(!j->exhausted) j->output_frames+=frames;
}
bool djlink_audio_picola_stream_rate_snapshot(const djlink_audio_picola_stream_t *s,
    uint32_t generation,uint32_t after,djlink_audio_rate_snapshot_t *out)
{
    if(!s || !s->initialized || !out) return false;
    const djlink_audio_rate_journal_t *j=&s->rate_journal;
    out->output_frames=j->output_frames;out->source_micro=s->source_micro;
    out->generation=j->generation;out->sequence=j->sequence;out->request_sequence=j->request_sequence;
    out->applied_request_sequence=j->applied_request_sequence;out->source_rate_ppm=j->source_rate_ppm;
    out->count=0;out->gap=j->exhausted || generation!=j->generation || after>j->sequence;
    uint32_t first=j->sequence>=DJLINK_AUDIO_RATE_EVENTS?j->sequence-DJLINK_AUDIO_RATE_EVENTS+1:1;
    if(after<first-1) out->gap=true;
    uint32_t begin=after>=first && after<j->sequence?after+1:first;
    if(after==j->sequence && generation==j->generation) return true;
    for(uint32_t offset=0;offset<DJLINK_AUDIO_RATE_EVENTS;offset++) {
        uint64_t sequence=(uint64_t)begin+offset;
        if(sequence>j->sequence) break;
        out->events[out->count++]=j->events[(sequence-1)%DJLINK_AUDIO_RATE_EVENTS];
    }
    return true;
}

bool djlink_audio_picola_stream_init(djlink_audio_picola_stream_t *state,
                                    unsigned rate_permille, unsigned min_lag, unsigned max_lag)
{
    if (!state || rate_permille < DJLINK_ENGINE_RATE_MIN || rate_permille > DJLINK_ENGINE_RATE_MAX ||
        min_lag < 96 || min_lag > max_lag || max_lag > 960) {
        return false;
    }
    memset(state, 0, sizeof(*state));
    state->rate = state->requested_rate = rate_permille;
    state->rate_ppm = state->requested_rate_ppm = rate_permille * 1000;
    state->min_lag = min_lag;
    state->max_lag = max_lag;
    state->remainder = delta(state->rate_ppm) / 2;
    state->channels = 1;
    state->initialized = true;
    state->rate_journal.generation=1;
    rate_event(state,state->rate_ppm,DJLINK_AUDIO_RATE_BASELINE);
    return true;
}

bool djlink_audio_picola_stream_init_stereo(djlink_audio_picola_stream_t *state,
    unsigned rate_permille, unsigned min_lag, unsigned max_lag, int16_t guide[DJLINK_AUDIO_PICOLA_WINDOW])
{
    if (!guide || !djlink_audio_picola_stream_init(state,rate_permille,min_lag,max_lag)) return false;
    state->channels=2;state->guide=guide;return true;
}

void djlink_audio_picola_stream_reset(djlink_audio_picola_stream_t *state)
{
    if (state && state->initialized) {
        uint32_t generation=state->rate_journal.generation;
        bool exhausted=state->rate_journal.exhausted || generation==UINT32_MAX;
        unsigned channels=state->channels;int16_t *guide=state->guide;
        unsigned fine_rate = state->requested_rate_ppm;
        djlink_audio_picola_period_search_t search = state->period_search;
        void *context = state->period_context;
        (void)djlink_audio_picola_stream_init(state, state->requested_rate, state->min_lag, state->max_lag);
        state->channels=channels;state->guide=guide;
        state->rate_ppm = state->requested_rate_ppm = fine_rate;
        state->remainder = delta(fine_rate)/2;
        state->period_search = search;
        state->period_context = context;
        state->rate_journal.generation=exhausted?0:generation+1;
        state->rate_journal.exhausted=exhausted;
        state->rate_journal.sequence=0;
        rate_event(state,fine_rate,DJLINK_AUDIO_RATE_BASELINE);
    }
}

bool djlink_audio_picola_stream_set_search(djlink_audio_picola_stream_t *state,
                                          djlink_audio_picola_period_search_t search, void *context)
{
    if (!state || !state->initialized || state->buffered || state->splice_frames ||
        state->copy_remaining || state->eof) {
        return false;
    }
    state->period_search = search;
    state->period_context = search ? context : NULL;
    return true;
}

bool djlink_audio_picola_stream_set_rate(djlink_audio_picola_stream_t *state, unsigned rate_permille)
{
    if (rate_permille < DJLINK_ENGINE_RATE_MIN || rate_permille > DJLINK_ENGINE_RATE_MAX) return false;
    return djlink_audio_picola_stream_set_rate_ppm(state,rate_permille*1000);
}

bool djlink_audio_picola_stream_set_rate_ppm(djlink_audio_picola_stream_t *state,unsigned rate_ppm)
{
    if (!state || !state->initialized || state->eof || rate_ppm<DJLINK_ENGINE_RATE_MIN_PPM || rate_ppm>DJLINK_ENGINE_RATE_MAX_PPM) return false;
    if(state->requested_rate_ppm!=rate_ppm) {
        if(state->rate_journal.request_sequence==UINT32_MAX) state->rate_journal.exhausted=true;
        else state->rate_journal.request_sequence++;
    }
    state->requested_rate_ppm=rate_ppm;
    state->requested_rate=(rate_ppm+500)/1000;
    return true;
}

bool djlink_audio_picola_stream_finish(djlink_audio_picola_stream_t *state)
{
    if (!state || !state->initialized) {
        return false;
    }
    state->eof = true;
    return true;
}

static void consume_buffer(djlink_audio_picola_stream_t *state, size_t count)
{
    state->buffered -= count;
    memmove(state->input, state->input + count * state->channels, state->buffered * state->channels * sizeof(int16_t));
}

bool djlink_audio_picola_stream_process(djlink_audio_picola_stream_t *state,
                                       const int16_t *input, size_t input_frames,
                                       int16_t *output, size_t output_capacity,
                                       djlink_audio_picola_stream_result_t *result)
{
    if (!state || !state->initialized || !result || (input_frames && !input) ||
        (output_capacity && !output) || (state->eof && input_frames) ||
        (state->channels != 1 && state->channels != 2) ||
        input_frames > SIZE_MAX / (state->channels * sizeof(int16_t)) || output_capacity > SIZE_MAX / (state->channels * sizeof(int16_t))) {
        return false;
    }
    const unsigned channels=state->channels;
    size_t consumed = 0, produced = 0;
    while (produced < output_capacity) {
        if (state->splice_frames) {
            size_t count = minimum(state->splice_frames, output_capacity - produced);
            memcpy(output + produced * channels, state->splice + state->splice_offset * channels, count * channels * sizeof(int16_t));
            produced += count;
            rate_advance(state,count,state->rate_ppm);
            state->source_micro += (uint64_t)count * state->rate_ppm;
            state->source_milli = state->source_micro/1000;
            state->splice_offset += count;
            state->splice_frames -= count;
            continue;
        }
        if (state->rate_ppm != state->requested_rate_ppm) {
            unsigned old_delta = delta(state->rate_ppm);
            unsigned new_delta = delta(state->requested_rate_ppm);
            /* Keep the remaining stretch phase instead of forcing another
             * splice on every fader update. Rescale the copy duration so a
             * near-unity cycle cannot delay a large tempo change for seconds.
             * Round up to avoid prematurely scheduling a splice. */
            state->copy_remaining = old_delta && new_delta ?
                (size_t)(((uint64_t)state->copy_remaining * old_delta + new_delta - 1) / new_delta) : 0;
            state->rate_ppm = state->requested_rate_ppm;
            state->rate = (state->rate_ppm+500)/1000;
            state->remainder = new_delta / 2;
            state->rate_journal.applied_request_sequence=state->rate_journal.request_sequence;
            rate_event(state,state->rate_ppm,DJLINK_AUDIO_RATE_ADOPT);
        }
        state->rate_journal.applied_request_sequence=state->rate_journal.request_sequence;
        if (state->rate_ppm == DJLINK_RATE_UNITY_PPM || state->copy_remaining || state->eof) {
            /* EOF copies a short search window only when no new cycle can start. */
            bool copy_tail = state->eof && !state->copy_remaining && state->rate_ppm != DJLINK_RATE_UNITY_PPM &&
                             state->buffered < 2 * state->max_lag;
            if (state->rate_ppm == DJLINK_RATE_UNITY_PPM || state->copy_remaining || copy_tail) {
                size_t limit = output_capacity - produced;
                if (state->copy_remaining && state->rate_ppm != DJLINK_RATE_UNITY_PPM) {
                    limit = minimum(limit, state->copy_remaining);
                }
                size_t count;
                if (state->buffered) {
                    count = minimum(limit, state->buffered);
                    memcpy(output + produced * channels, state->input, count * channels * sizeof(int16_t));
                    consume_buffer(state, count);
                } else {
                    count = minimum(limit, input_frames - consumed);
                    if (count) {
                        memcpy(output + produced * channels, input + consumed * channels, count * channels * sizeof(int16_t));
                        consumed += count;
                    }
                }
                produced += count;
                rate_advance(state,count,copy_tail?DJLINK_RATE_UNITY_PPM:state->rate_ppm);
                state->source_micro += (uint64_t)count * (copy_tail ? DJLINK_RATE_UNITY_PPM : state->rate_ppm);
                state->source_milli = state->source_micro/1000;
                if (state->copy_remaining && state->rate_ppm != DJLINK_RATE_UNITY_PPM) {
                    state->copy_remaining -= count;
                }
                if (!count) {
                    if (state->eof) state->copy_remaining = 0;
                    break;
                }
                continue;
            }
        }
        size_t needed = 2 * state->max_lag;
        size_t count = minimum(needed - state->buffered, input_frames - consumed);
        if (count) {
            memcpy(state->input + state->buffered * channels, input + consumed * channels, count * channels * sizeof(int16_t));
            state->buffered += count;
            consumed += count;
        }
        if (state->buffered < needed) {
            break;
        }
        const int16_t *search_input=state->input;
        if (channels==2) {
            uint64_t energy[2]={0,0};
            for (size_t i=0;i<needed;i++) for (unsigned c=0;c<2;c++) {
                int32_t value=state->input[i*2+c];energy[c]+=(uint64_t)(value*value);
            }
            unsigned c=energy[1]>energy[0]?1:0;
            for (size_t i=0;i<needed;i++) state->guide[i]=state->input[i*2+c];
            search_input=state->guide;
        }
        size_t period = state->period_search ?
            state->period_search(search_input, state->min_lag, state->max_lag, state->period_context) :
            djlink_audio_picola_period(search_input, state->min_lag, state->max_lag);
        assert(period >= state->min_lag && period <= state->max_lag);
        unsigned difference = delta(state->rate_ppm);
        size_t numerator = period * DJLINK_RATE_UNITY_PPM + state->remainder;
        size_t cycle_output = numerator / difference;
        state->remainder = (unsigned)(numerator % difference);
        state->splice_offset = 0;
        if (state->rate_ppm > DJLINK_RATE_UNITY_PPM) {
            for (size_t i = 0; i < period; ++i) {
                for (unsigned c=0;c<channels;c++) state->splice[i*channels+c] =
                    djlink_audio_picola_blend(state->input[i*channels+c],state->input[(i+period)*channels+c],i,period);
            }
            state->splice_frames = period;
            consume_buffer(state, 2 * period);
        } else {
            memcpy(state->splice, state->input, period * channels * sizeof(int16_t));
            for (size_t i = 0; i < period; ++i) {
                for (unsigned c=0;c<channels;c++) state->splice[(i+period)*channels+c] =
                    djlink_audio_picola_blend(state->input[(i+period)*channels+c],state->input[i*channels+c],i,period);
            }
            state->splice_frames = 2 * period;
            consume_buffer(state, period);
        }
        state->copy_remaining = cycle_output - state->splice_frames;
    }
    bool done = state->eof && !state->buffered && !state->splice_frames;
    if (done) state->copy_remaining = 0;
    *result = (djlink_audio_picola_stream_result_t){consumed, produced, done};
    return true;
}
