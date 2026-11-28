#include "djlink_clock_map.h"
#include "djlink_time.h"
#include <math.h>
#include <string.h>

_Static_assert(sizeof(djlink_clock_map_t)<=4608,"single clock window budget");
static double relative(uint64_t a,uint64_t b) {return (double)((int64_t)a-(int64_t)b);}
static void increment(uint32_t *n) {if(*n<UINT32_MAX) ++*n;}
static double median(double *v,unsigned n)
{
    for(unsigned i=1;i<n;i++) {
        double x=v[i];unsigned j=i;
        while(j && v[j-1]>x) {v[j]=v[j-1];j--;}
        v[j]=x;
    }
    return n&1?v[n/2]:(v[n/2-1]+v[n/2])*0.5;
}
static double center(djlink_clock_map_t *c,double slope)
{
    unsigned n=0;
    for(unsigned k=0;k<c->count;k++) if(c->inlier[k]) c->scratch[n++]=c->y[k]-slope*c->x[k];
    return median(c->scratch,n);
}
static bool slope_fit(const djlink_clock_map_t *c,double *slope)
{
    double mx=0,my=0,var=0,cov=0;unsigned n=0;
    for(unsigned k=0;k<c->count;k++) if(c->inlier[k]) {mx+=c->x[k];my+=c->y[k];n++;}
    mx/=n;my/=n;
    for(unsigned k=0;k<c->count;k++) if(c->inlier[k]) {
        double dx=c->x[k]-mx;var+=dx*dx;cov+=dx*(c->y[k]-my);
    }
    if(!(var>0) || !isfinite(var) || !isfinite(cov)) return false;
    *slope=cov/var;return isfinite(*slope) && fabs(*slope)<=0.0005;
}
static void fit(djlink_clock_map_t *c)
{
    if(c->count<3) return;
    const djlink_clock_map_point_t *ref=&c->points[c->count-1];
    if(ref->tx_us-c->points[0].tx_us<DJLINK_CLOCK_MAP_INITIAL_SPAN_US) return;
    double slope=c->estimate.available?c->estimate.a-1:0;
    for(unsigned k=0;k<c->count;k++) {
        const djlink_clock_map_point_t *p=&c->points[k];
        c->x[k]=relative(p->peer_mid,ref->peer_mid)+p->peer_half*0.5;
        c->y[k]=relative(p->master_mid,ref->master_mid)+p->master_half*0.5-c->x[k];
        c->inlier[k]=true;
    }
    double correction=center(c,slope);
    if(!c->estimate.available) {
        /* Same first-capture contract as the removed short-clock path. */
        if(c->scratch[c->count-1]-c->scratch[0]>2000) return;
    } else {
        for(unsigned k=0;k<c->count;k++) c->scratch[k]=fabs(c->y[k]-slope*c->x[k]-correction);
        /* Reuse the legacy median/MAD residual test, without its quality FSM. */
        double threshold=fmax(250.0,4.5*1.4826*median(c->scratch,c->count));
        for(unsigned k=0;k<c->count;k++) c->inlier[k]=fabs(c->y[k]-slope*c->x[k]-correction)<=threshold;
    }
    unsigned used=0,min_rtt=UINT32_MAX;uint64_t oldest=ref->tx_us;
    for(unsigned k=0;k<c->count;k++) if(c->inlier[k]) {
        used++;if(c->points[k].tx_us<oldest) oldest=c->points[k].tx_us;
        if(c->points[k].rtt_us<min_rtt) min_rtt=c->points[k].rtt_us;
    }
    if(used<3 || !c->inlier[c->count-1] || ref->tx_us-oldest<DJLINK_CLOCK_MAP_INITIAL_SPAN_US) return;
    if(used>=8 && ref->tx_us-oldest>=DJLINK_CLOCK_MAP_SLOPE_SPAN_US) {
        double candidate;
        if(slope_fit(c,&candidate)) slope=candidate;
    }
    correction=center(c,slope);
    double squared=0;
    for(unsigned k=0;k<c->count;k++) if(c->inlier[k]) {
        double r=c->y[k]-slope*c->x[k]-correction;squared+=r*r;
    }
    c->estimate.available=true;c->estimate.a=1+slope;c->estimate.correction_us=correction;
    c->estimate.master_ref_us=ref->master_mid;c->estimate.peer_ref_us=ref->peer_mid;
    c->estimate.fit_us=ref->rx_us;c->estimate.span_us=ref->tx_us-oldest;
    c->estimate.used=used;c->estimate.min_rtt_us=min_rtt;c->estimate.residual_us=sqrt(squared/used);
}
void djlink_clock_map_reset(djlink_clock_map_t *c,uint32_t session)
{
    memset(c,0,sizeof(*c));c->estimate.session=session;c->estimate.a=1;
}
bool djlink_clock_map_add(djlink_clock_map_t *c,const djlink_clock_sample_t *s)
{
    if(!c || !s) return false;
    djlink_time_pending_t pending={true,c->estimate.session,s->sequence,s->t1};
    djlink_time_frame_t frame={DJLINK_TIME_RESP,s->session,s->sequence,s->t1,s->t2,s->t3};
    if(!pending.session || !s->sequence || !djlink_time_observation_valid(&pending,&frame,s->t4) ||
       (c->sequence && (s->sequence<=c->sequence || s->t1<=c->last_t1 || s->t2<=c->last_t2 || s->t4<=c->last_t4))) {
        increment(&c->estimate.rejected);return false;
    }
    c->sequence=s->sequence;c->last_t1=s->t1;c->last_t2=s->t2;c->last_t4=s->t4;
    increment(&c->estimate.observations);
    unsigned rtt=djlink_time_metrics(&frame,s->t4).rtt_us;
    if(rtt>DJLINK_CLOCK_MAP_RTT_US) {
        increment(&c->estimate.rejected);if(!c->estimate.available) c->count=0;return false;
    }
    c->estimate.sample_us=s->t4;
    unsigned n=0;
    for(unsigned k=0;k<c->count;k++) if(s->t4-c->points[k].rx_us<=DJLINK_CLOCK_MAP_WINDOW_US) c->points[n++]=c->points[k];
    c->count=n;
    if(c->count==DJLINK_CLOCK_MAP_POINTS) {
        memmove(c->points,c->points+1,(DJLINK_CLOCK_MAP_POINTS-1)*sizeof(c->points[0]));c->count--;
    }
    c->points[c->count++]=(djlink_clock_map_point_t){s->t1,s->t4,s->t1+(s->t4-s->t1)/2,
        s->t2+(s->t3-s->t2)/2,rtt,(s->t4-s->t1)%2,(s->t3-s->t2)%2};
    if(!c->estimate.available && c->count>3) {
        memmove(c->points,c->points+c->count-3,3*sizeof(c->points[0]));c->count=3;
    }
    fit(c);return true;
}
djlink_clock_map_estimate_t djlink_clock_map_snapshot(const djlink_clock_map_t *c,uint64_t now)
{
    djlink_clock_map_estimate_t e=c->estimate;
    e.points=c->count;e.window_start_us=c->count?c->points[0].rx_us:0;
    e.age_us=e.sample_us && now>=e.sample_us?now-e.sample_us:UINT64_MAX;
    if(!e.session || now>INT64_MAX || now<c->last_t4) e.available=false;
    return e;
}
bool djlink_clock_map_recent(const djlink_clock_map_estimate_t *e)
{
    return e && e->available && e->session && e->points>=3 && e->fit_us>=e->window_start_us &&
        e->age_us<=DJLINK_CLOCK_MAP_RECENT_US;
}
bool djlink_clock_map_to_master(const djlink_clock_map_estimate_t *e,uint64_t peer,double *master)
{
    if(!e || !master || !e->available || !e->session || peer>INT64_MAX || !isfinite(e->a) || e->a<=0) return false;
    double value=(double)e->master_ref_us+e->a*relative(peer,e->peer_ref_us)+e->correction_us;
    if(!isfinite(value) || value<1 || value>=(double)INT64_MAX) return false;
    *master=value;return true;
}
bool djlink_clock_map_to_peer(const djlink_clock_map_estimate_t *e,uint64_t master,double *peer)
{
    if(!e || !peer || !e->available || !e->session || master>INT64_MAX || !isfinite(e->a) || e->a<=0) return false;
    double value=(double)e->peer_ref_us+(relative(master,e->master_ref_us)-e->correction_us)/e->a;
    if(!isfinite(value) || value<1 || value>=(double)INT64_MAX) return false;
    *peer=value;return true;
}
bool djlink_clock_map_age(const djlink_clock_map_estimate_t *e,uint64_t peer,uint64_t now,double *age)
{
    if(!age || now>INT64_MAX || !e || now<e->sample_us) return false;
    double mapped;
    if(!djlink_clock_map_to_master(e,peer,&mapped)) return false;
    *age=(double)now-mapped;return isfinite(*age);
}
