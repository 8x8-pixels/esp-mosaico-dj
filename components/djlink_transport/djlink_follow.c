#include "djlink_rate.h"
#include "djlink_follow.h"
#include <math.h>

djlink_follow_result_t djlink_follow_base(const djlink_follow_anchor_t *m,const djlink_follow_anchor_t *f)
{
    djlink_follow_result_t r={0};
    if(!m || !f || !isfinite(m->effective_bpm) || !isfinite(f->native_bpm) ||
       m->effective_bpm<=0 || f->native_bpm<=0) return r;
    double base=m->effective_bpm/f->native_bpm*1000000;
    if(!isfinite(base) || base<DJLINK_ENGINE_RATE_MIN_PPM || base>DJLINK_ENGINE_RATE_MAX_PPM) {
        r.range_error=true;return r;
    }
    r.available=true;r.base_rate_ppm=(unsigned)lround(base);return r;
}
