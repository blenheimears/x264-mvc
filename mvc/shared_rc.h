/* Rate control shared by the two views of an MVC encode. GPL-2.0-or-later.
 *
 * Only the total is limited. Both views draw on one buffer; at every picture
 * each may use the part that matches its share of the coming need. Need is
 * bits * qscale^2: a view coded more coarsely than the other is given more
 * until both have the same quantizer, so the split follows the content.
 *
 * Dependent picture n and base picture n+1 are coded at the same time. What one
 * view knows of the other does not depend on which runs faster: each works on
 * its own copy of the state, taken when its picture starts. For
 * the base picture, the size planned for the dependent picture stands in for
 * the real one, which is settled once both are done. */
#ifndef X264_MVC_SHARED_RC_H
#define X264_MVC_SHARED_RC_H

#include "../common/osdep.h"

/* What one view reports about a picture: planned at its start, real at its end. */
typedef struct
{
    int valid;
    double bits, qscale, satd, ahead, available;
    double abr_cplx, abr_wanted;
    double extra;               /* added to the dependent picture by the MVC writer */
} x264_mvc_shared_pic_t;

typedef struct
{
    int vbv;                    /* a shared peak and buffer are in force */
    double rate, size, refill;  /* bits per second, bits, bits per picture pair */
    double fill;                /* fullness before the current pair */
    double base_bits;           /* size of the base picture of the current pair */
    double base_share;          /* used until something has been measured */
    double cplx[2], satd[2];    /* recent need, and the SATD they came from */
    double pair_cplx, pair_satd;
    double ahead[2];            /* SATD of the pictures in the lookahead */
    int abr;                    /* one average bitrate for both views */
    double abr_cplx[2], abr_wanted[2], abr_bits[2], abr_rate[2];
    double reserve;             /* the dependent picture may exceed its plan by this much */
    double extra;               /* what the MVC writer adds to the current pair */
} x264_mvc_shared_state_t;

typedef struct x264_mvc_shared_rc_t
{
    x264_mvc_shared_state_t s;       /* both views settled; changes only while neither is coding */
    x264_mvc_shared_state_t view[2]; /* what each view sees during its picture */
    x264_mvc_shared_pic_t plan, done[2];
    int plan_ready;                  /* the dependent view has planned, or has nothing to code */
    x264_pthread_mutex_t mutex;
    x264_pthread_cond_t cond;
} x264_mvc_shared_rc_t;

/* Part of the shared budget that view v (0 base, 1 dependent) may use now. */
static inline double x264_mvc_shared_weight( const x264_mvc_shared_state_t *s, int v )
{
    double base = s->base_share;
    if( s->cplx[0] + s->cplx[1] > 0 )
    {
        double c0 = s->cplx[0], c1 = s->cplx[1];
        if( s->ahead[0] > 0 && s->ahead[1] > 0 && s->satd[0] > 0 && s->satd[1] > 0 )
        {
            c0 *= s->ahead[0] / s->satd[0];
            c1 *= s->ahead[1] / s->satd[1];
        }
        base = c0 / (c0 + c1);
    }
    base = base < .05 ? .05 : base > .95 ? .95 : base;
    return v ? 1 - base : base;
}

/* Bits view v may spend on its current picture without breaking the total. */
static inline double x264_mvc_shared_available( const x264_mvc_shared_state_t *s, int v )
{
    double part = s->fill * x264_mvc_shared_weight( s, v );
    double left = s->fill - (v ? s->base_bits : s->reserve) - s->extra;
    part = (part < left ? part : left) - 512; /* MVC NAL headers */
    return part > 0 ? part : 0;
}

static inline void x264_mvc_shared_settle( x264_mvc_shared_state_t *s, int v, const x264_mvc_shared_pic_t *p )
{
    double bits = p->bits, qscale = p->qscale, satd = p->satd;
    s->ahead[v] = p->ahead;
    s->abr_cplx[v] = p->abr_cplx;
    s->abr_wanted[v] = p->abr_wanted;
    s->abr_bits[v] += bits;
    bits += 256;
    if( !v )
    {
        s->base_bits = bits;
        s->pair_cplx = bits * qscale * qscale;
        s->pair_satd = satd;
        return;
    }
    const double decay = .85; /* follows a change within a few pictures */
    s->cplx[0] = s->cplx[0] * decay + s->pair_cplx;
    s->satd[0] = s->satd[0] * decay + s->pair_satd;
    s->cplx[1] = s->cplx[1] * decay + bits * qscale * qscale;
    s->satd[1] = s->satd[1] * decay + satd;
    s->fill -= s->base_bits + bits + p->extra;
    s->base_bits = 0;
    if( s->fill < 0 )
        s->fill = 0; /* reported by the buffer check of the CLI */
    s->fill += s->refill;
    if( s->fill > s->size )
        s->fill = s->size;
}

/* The dependent view has planned its picture (p), or has none (NULL). */
static inline void x264_mvc_shared_publish( x264_mvc_shared_rc_t *r, const x264_mvc_shared_pic_t *p )
{
    x264_pthread_mutex_lock( &r->mutex );
    if( !r->plan_ready )
    {
        if( p ) r->plan = *p;
        r->plan_ready = 1;
        x264_pthread_cond_broadcast( &r->cond );
    }
    x264_pthread_mutex_unlock( &r->mutex );
}

/* A view starts a picture: take its copy of the state. */
static inline x264_mvc_shared_state_t *x264_mvc_shared_begin( x264_mvc_shared_rc_t *r, int v )
{
    x264_mvc_shared_state_t *s = &r->view[v];
    *s = r->s;
    s->reserve = 0;
    if( !v )
    {
        x264_pthread_mutex_lock( &r->mutex );
        while( !r->plan_ready )
            x264_pthread_cond_wait( &r->cond, &r->mutex );
        x264_pthread_mutex_unlock( &r->mutex );
        if( r->plan.valid )
        {
            double room = r->plan.available - r->plan.bits;
            double cplx[2] = { s->cplx[0], s->cplx[1] }, satd[2] = { s->satd[0], s->satd[1] };
            x264_mvc_shared_settle( s, 1, &r->plan );
            /* Need is measured on finished pictures only. */
            for( int i = 0; i < 2; i++ ) { s->cplx[i] = cplx[i]; s->satd[i] = satd[i]; }
            s->reserve = room < 0 ? 0 : room < r->plan.bits ? room : r->plan.bits;
        }
    }
    return s;
}

/* Neither view is coding: settle what they did, and get ready for the next step. */
static inline void x264_mvc_shared_commit( x264_mvc_shared_rc_t *r )
{
    for( int v = 1; v >= 0; v-- )
    {
        if( r->done[v].valid )
            x264_mvc_shared_settle( &r->s, v, &r->done[v] );
        r->done[v].valid = 0;
    }
    r->plan.valid = 0;
    r->plan_ready = 0;
}
#endif
