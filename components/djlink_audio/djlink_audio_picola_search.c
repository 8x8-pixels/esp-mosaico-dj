#include "djlink_audio_picola_search.h"
#include <stdbool.h>

size_t djlink_audio_picola_search_wide(const int16_t *input, unsigned min_lag,
                                      unsigned max_lag, void *context)
{
    djlink_audio_picola_search_workspace_t *work = context;
    size_t vector_count = max_lag & ~(size_t)3;
    for (size_t i = 0; i < max_lag; ++i) work->first[i] = input[i];
    uint32_t best = UINT32_MAX;
    size_t period = min_lag;
    for (size_t phase = 0; phase < 4; ++phase) {
        /* Pre-shift once per phase. Every candidate pointer is now aligned,
         * even for lags that are not a multiple of four. No PIE CFG changes. */
        for (size_t i = 0; i < 2 * max_lag - phase; ++i) work->shifted[i] = input[i + phase];
        size_t lag = min_lag + ((phase + 4 - (min_lag & 3U)) & 3U);
        for (; lag <= max_lag; lag += 4) {
            work->sad(work->first, work->shifted + lag - phase, work->sums, vector_count);
            uint32_t error = work->sums[0] + work->sums[1] + work->sums[2] + work->sums[3];
            for (size_t i = vector_count; i < max_lag; ++i) {
                int32_t difference = (int32_t)input[i] - input[i + lag];
                error += (uint32_t)(difference < 0 ? -difference : difference);
            }
            if (error < best || (error == best && lag < period)) {
                best = error;
                period = lag;
            }
        }
    }
    return period;
}

size_t djlink_audio_picola_search_quick(const int16_t *input,unsigned low,unsigned high,void *context)
{
    djlink_audio_picola_search_workspace_t *w=context;
    /* Sparse AMDF evaluates EVERY lag before refinement, avoiding pitch
     * quantization at the coarse stage. first[0..119] contains input[8*i];
     * shifted[0..239] is aligned phase input, scores use shifted[512..1472]. */
    const unsigned count=high/8,vectors=count&~3u;
    for(unsigned i=0;i<count;i++) w->first[i]=input[i*8];
    for(unsigned phase=0;phase<32;phase++) {
        unsigned available=(2*high-1-phase)/8+1;
        for(unsigned i=0;i<available;i++) w->shifted[i]=input[8*i+phase];
        for(unsigned lag=low+((phase+32-(low&31u))&31u);lag<=high;lag+=32) {
            w->sad(w->first,w->shifted+(lag-phase)/8,w->sums,vectors);
            uint32_t error=w->sums[0]+w->sums[1]+w->sums[2]+w->sums[3];
            for(unsigned i=vectors;i<count;i++) {
                int32_t d=(int32_t)input[i*8]-input[i*8+lag];error+=(uint32_t)(d<0?-d:d);
            }
            w->shifted[512+lag]=(int32_t)error;
        }
    }
    unsigned centers[4],used=0;
    for(unsigned n=0;n<4;n++) {
        int32_t best=INT32_MAX;unsigned at=low;
        for(unsigned lag=low;lag<=high;lag++)
            if(w->shifted[512+lag]<best) {best=w->shifted[512+lag];at=lag;}
        if(best==INT32_MAX) break;
        centers[used++]=at;
        for(unsigned lag=low;lag<=high;lag++)
            if(lag+8>=at && lag<=at+8) w->shifted[512+lag]=INT32_MAX;
    }
    const unsigned full_vectors=high&~3u;
    for(unsigned i=0;i<high;i++) w->first[i]=input[i];
    uint32_t best=UINT32_MAX;size_t period=low;
    for(unsigned phase=0;phase<4;phase++) {
        for(unsigned i=0;i<2*high-phase;i++) w->shifted[i]=input[i+phase];
        for(unsigned lag=low+((phase+4-(low&3u))&3u);lag<=high;lag+=4) {
            bool selected=lag==low || lag==high;
            for(unsigned n=0;n<used;n++) selected|=lag+4>=centers[n] && lag<=centers[n]+4;
            if(!selected) continue;
            w->sad(w->first,w->shifted+lag-phase,w->sums,full_vectors);
            uint32_t error=w->sums[0]+w->sums[1]+w->sums[2]+w->sums[3];
            for(unsigned i=full_vectors;i<high;i++) {
                int32_t d=(int32_t)input[i]-input[i+lag];error+=(uint32_t)(d<0?-d:d);
            }
            if(error<best || (error==best && lag<period)) {best=error;period=lag;}
        }
    }
    return period;
}
