/* Two-view MVC encoding loop for the stock x264 CLI.
 * GPL-2.0-or-later; x264 project contributors. No JMVC code is included. */
#include "cli.h"
#include "nal.h"
#include "joint_rc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <math.h>
#include <limits.h>
#include "../common/osdep.h"
#include "../common/cpu.h"
#include "shared_rc.h"

#define MVC_MIN( a, b ) ((a) < (b) ? (a) : (b))

typedef struct { x264_t *encoder; x264_param_t param; int level; char dump[1024]; } mvc_view_t;

static int mvc_open( mvc_view_t *view, const x264_param_t *source, unsigned mask,
                     int dependent, const x264_mvc_cli_opts_t *opt, int width, int height, int view_threads,
                     const char *stats_path, int bitrate, const x264_mvc_joint_plan_t *plan,
                     x264_mvc_shared_rc_t *shared )
{
    view->param = *source;
    x264_param_t *p = &view->param;
    p->mvc_shared_rc = shared;
    p->mvc_view_index = dependent;
    if( source->rc.b_stat_read || source->rc.b_stat_write )
    {
        p->rc.psz_stat_in = (char*)stats_path;
        p->rc.psz_stat_out = (char*)stats_path;
    }
    if( plan && plan->frames )
    {
        p->mvc_joint_qscale = plan->qscale[dependent];
        p->mvc_joint_frames = plan->frames;
    }
    if( bitrate > 0 )
    {
        p->rc.i_rc_method = X264_RC_ABR;
        p->rc.i_bitrate = bitrate;
    }
    if( dependent )
    {
        if( opt->dependent_bitrate && !bitrate )
        {
            p->rc.i_rc_method = X264_RC_ABR;
            p->rc.i_bitrate = opt->dependent_bitrate;
        }
        if( opt->dependent_vbv_maxrate )
            p->rc.i_vbv_max_bitrate = opt->dependent_vbv_maxrate;
        if( opt->dependent_vbv_bufsize )
            p->rc.i_vbv_buffer_size = opt->dependent_vbv_bufsize;
    }
    if( dependent && p->psz_dump_yuv )
    {
        /* One reconstruction file per view: name.yuv and name.1.yuv */
        size_t n = strlen( p->psz_dump_yuv );
        const char *ext = n > 4 && !strcmp( p->psz_dump_yuv + n - 4, ".yuv" ) ? ".yuv" : "";
        if( n + 3 > sizeof(view->dump) ) return -1;
        snprintf( view->dump, sizeof(view->dump), "%.*s.1%s", (int)(n - strlen( ext )), p->psz_dump_yuv, ext );
        p->psz_dump_yuv = view->dump;
    }
    p->i_width = width;
    p->i_height = height;
    p->i_csp = X264_CSP_I420;
    p->i_sps_id = dependent ? 1 : 0;
    p->b_mvc_force_high = 1;
    p->b_mvc_inter_view = dependent && mask;
    p->b_mvc_inter_view_i = dependent && !!(mask & 1);
    p->b_mvc_inter_view_p = dependent && !!(mask & 2);
    p->b_mvc_inter_view_b = dependent && !!(mask & 4);
    p->b_full_recon = !dependent && !!mask;
    p->b_annexb = 1;
    /* Repeat SPS/PPS (subset SPS for dependent view) at every IDR for seeking. */
    p->b_repeat_headers = 1;
    p->b_open_gop = 0;
    /* Both encoders ingest pictures in display order. Their non-adaptive
     * B-picture decisions and closed GOP cadence match, while reconstructed
     * base references are published by PTS before dependent output needs them.
     * Slice threading retains deterministic reconstruction lifetime. */
    p->i_bframe = source->i_bframe;
    p->i_bframe_pyramid = X264_B_PYRAMID_NONE;
    /* Native x264 frame threads can expose a reconstructed base picture
     * before it is stable for the other encoder; this made AVC bytes vary
     * between runs and could corrupt startup pictures. Slice threading keeps
     * frame-to-frame dependencies ordered while still using multiple CPUs.
     * This applies to MVC only, never stock x264 2D encoding. */
    p->b_sliced_threads = 1;
    p->i_bframe_adaptive = X264_B_ADAPT_NONE;
    p->i_scenecut_threshold = 0;
    /* With slice threading the slice count IS the thread count. Blu-ray 3D wants
     * six slices per view; the CPU count must not decide this. */
    int slices = p->i_slice_count > 0 ? p->i_slice_count : 4;
    p->i_threads = p->b_bluray_compat || p->i_slice_count > 0 ? slices : MVC_MIN( view_threads, slices );
    p->i_slice_count = 0;
    if( dependent && mask ) p->analyse.i_weighted_pred = X264_WEIGHTP_NONE;
    if( p->b_interlaced || p->b_fake_interlaced ||
        x264_param_apply_profile( p, "high" ) )
        return -1;
    view->encoder = x264_encoder_open( p );
    return view->encoder ? 0 : -1;
}

static char *mvc_stats_name( const char *stem, const char *eye )
{
    size_t a = strlen( stem ), b = strlen( eye );
    if( a > SIZE_MAX-b-2 ) return NULL;
    char *name = malloc( a+b+2 );
    if( name ) snprintf( name, a+b+2, "%s.%s", stem, eye );
    return name;
}

static void mvc_copy_region( x264_picture_t *dst, const x264_picture_t *src,
                             int x, int y, int w, int h )
{
    for( int p = 0; p < 3; ++p )
    {
        int div = p ? 2 : 1;
        for( int row = 0; row < h/div; ++row )
            memcpy( dst->img.plane[p] + row * dst->img.i_stride[p],
                    src->img.plane[p] + (row + y/div) * src->img.i_stride[p] + x/div,
                    w/div );
    }
}
static int mvc_headers( mvc_view_t *view )
{
    x264_nal_t *nals = NULL;
    int count = 0, level = 40;
    if( x264_encoder_headers( view->encoder, &nals, &count ) < 0 ) return -1;
    for( int i = 0; i < count; ++i ) if( nals[i].i_type == 7 )
    {
        const uint8_t *p = nals[i].p_payload;
        int sc = p[2] == 1 ? 3 : 4;
        if( nals[i].i_payload > sc + 3 ) level = p[sc+3];
    }
    /* Nothing is written here: parameter sets are repeated at every IDR, and
     * emitting them early would put them ahead of the first AU delimiter. */
    view->level = level;
    return 0;
}
/* A coded base picture, copied: its reconstruction, for the dependent view, and
 * its stream. The encoder reuses its own buffers for the next picture. */
typedef struct mvc_job_t
{
    x264_picture_t reference;
    x264_picture_t base_meta;
    x264_nal_t *nals;
    uint8_t *nal_data;
    int nal_count, base_size, have_reference;
    struct mvc_job_t *next;
} mvc_job_t;

static void mvc_job_destroy( mvc_job_t *job )
{
    if( !job ) return;
    if( job->have_reference ) x264_picture_clean( &job->reference );
    free( job->nals );
    free( job->nal_data );
    free( job );
}

static void mvc_picture_planes_copy( x264_picture_t *dst, const x264_picture_t *src,
                                     int width, int height )
{
    for( int plane = 0; plane < src->img.i_plane; plane++ )
    {
        /* Reconstructed x264 pictures are usually NV12 (two planes),
         * whereas CLI input is planar I420 (three planes). Retain the
         * source's colorspace; x264_frame_copy_picture handles both. */
        int w = plane && src->img.i_plane == 3 ? width / 2 : width;
        int h = plane ? height / 2 : height;
        for( int y = 0; y < h; y++ )
            memcpy( dst->img.plane[plane] + (size_t)y * dst->img.i_stride[plane],
                    src->img.plane[plane] + (size_t)y * src->img.i_stride[plane], w );
    }
}

static mvc_job_t *mvc_job_create( const mvc_view_t *base, int base_size,
                                  x264_nal_t *base_nals, int base_count,
                                  const x264_picture_t *recon, int stats_only )
{
    int width = base->param.i_width, height = base->param.i_height;
    mvc_job_t *job = calloc( 1, sizeof(*job) );
    if( !job ) return NULL;
    job->base_size = base_size;
    job->base_meta.i_pts = recon->i_pts;
    job->base_meta.i_dts = recon->i_dts;
    job->base_meta.i_type = recon->i_type;
    job->base_meta.b_keyframe = recon->b_keyframe;
    if( base_size && base->param.b_full_recon )
    {
        if( recon->img.i_plane < 2 || recon->img.i_plane > 3 ||
            !recon->img.plane[0] || !recon->img.plane[1] ||
            (recon->img.i_plane == 3 && !recon->img.plane[2]) ||
            x264_picture_alloc( &job->reference, recon->img.i_csp, (width+15)&~15, (height+15)&~15 ) ) goto fail;
        job->have_reference = 1;
        /* All coded macroblocks, including those cropped from display (1080p is
         * coded as 1088 lines): decoders predict from them too. */
        mvc_picture_planes_copy( &job->reference, recon, (width+15)&~15, (height+15)&~15 );
        job->reference.i_pts = recon->i_pts;
    }
    if( base_size && !stats_only )
    {
        if( base_count <= 0 ) goto fail;
        size_t length = 0;
        for( int i = 0; i < base_count; ++i )
        {
            if( base_nals[i].i_payload < 0 || length > SIZE_MAX - (size_t)base_nals[i].i_payload ) goto fail;
            length += base_nals[i].i_payload;
        }
        if( (size_t)base_count > SIZE_MAX / sizeof(*job->nals) ) goto fail;
        job->nals = malloc( (size_t)base_count * sizeof(*job->nals) );
        job->nal_data = malloc( length ? length : 1 );
        if( !job->nals || !job->nal_data ) goto fail;
        size_t offset = 0;
        for( int i = 0; i < base_count; i++ )
        {
            job->nals[i] = base_nals[i];
            memcpy( job->nal_data + offset, base_nals[i].p_payload, base_nals[i].i_payload );
            job->nals[i].p_payload = job->nal_data + offset;
            offset += base_nals[i].i_payload;
        }
        job->nal_count = base_count;
    }
    return job;
fail:
    mvc_job_destroy( job );
    return NULL;
}

/* Base NALs are queued in decode order; both input views run in display order. */
typedef struct {
    mvc_view_t *dependent;
    mvc_job_t *pending_head, *pending_tail;
    FILE *out, *depout, *trace;
    int stats_only;
    unsigned mask;
    int level;
    int64_t written;
    x264_mvc_hrd_t hrd, view_hrd[2];
    int combined_hrd, view_vbv;
    x264_mvc_bluray_t bluray;
    int64_t violations;
    double view_bits[2], peak_bits;
} mvc_pair_state_t;

static void mvc_account( mvc_pair_state_t *s, x264_mvc_hrd_t *h, const char *name, size_t bytes )
{
    if( !x264_mvc_hrd_commit( h, bytes ) )
        return;
    if( s->violations++ < 5 )
        fprintf( stderr, "x264 MVC [error]: %s buffer underflow at pair %" PRId64 " (%.0f bits short)\n",
                 name, s->written, -h->fill_bits );
    h->fill_bits = 0; /* keep measuring the rest of the stream */
}

static void mvc_pair_destroy( mvc_pair_state_t *s )
{
    while( s->pending_head )
    {
        mvc_job_t *job = s->pending_head;
        s->pending_head = job->next;
        mvc_job_destroy( job );
    }
    s->pending_tail = NULL;
}

/* Queue each base output in decode order, then feed the dependent encoder the
 * NEXT display-order input. The encoders have the same fixed B-frame schedule.
 * A PTS-specific base reconstruction is available when dependent encoding
 * consumes the corresponding picture in decode order. */
static int mvc_pair_queue_base( mvc_pair_state_t *s, mvc_job_t *job )
{
    if( !job ) return 0;
    if( job->have_reference && s->mask &&
        x264_encoder_mvc_reference( s->dependent->encoder, &job->reference ) )
    {
        mvc_job_destroy( job );
        fprintf( stderr, "x264 MVC: base reference handoff failed\n" );
        return -1;
    }
    job->next = NULL;
    if( s->pending_tail ) s->pending_tail->next = job;
    else s->pending_head = job;
    s->pending_tail = job;
    return 0;
}

static int mvc_pair_feed( mvc_pair_state_t *s, x264_picture_t *input )
{
    x264_nal_t *dep_nals = NULL;
    int dep_count = 0;
    x264_picture_t dep_meta = {0};
    int size = x264_encoder_encode( s->dependent->encoder, &dep_nals, &dep_count,
                                    input, &dep_meta );
    if( size < 0 ) return -1;
    if( !size ) return 0;
    mvc_job_t *base_job = s->pending_head;
    if( !base_job ) { fprintf(stderr,"x264 MVC: dependent emitted before base\n"); return -1; }
    if( base_job->base_meta.i_pts != dep_meta.i_pts ||
        base_job->base_meta.i_type != dep_meta.i_type ||
        base_job->base_meta.b_keyframe != dep_meta.b_keyframe )
    {
        fprintf( stderr, "x264 MVC: base/dependent picture order diverged (%" PRId64
                 " vs %" PRId64 "), types %d/%d, dts %" PRId64 "/%" PRId64 ", key=%d/%d\n",
                 base_job->base_meta.i_pts, dep_meta.i_pts,
                 base_job->base_meta.i_type, dep_meta.i_type,
                 base_job->base_meta.i_dts, dep_meta.i_dts,
                 base_job->base_meta.b_keyframe, dep_meta.b_keyframe );
        return -1;
    }
    if( !s->stats_only )
    {
        /* Count what the MVC structure adds too: 3 bytes per slice, prefix NAL or nested messages. */
        size_t bytes[2] = { (size_t)base_job->base_size + (s->bluray.disc ? 0 : 8), (size_t)size + 3 * (size_t)dep_count +
                            (s->bluray.disc ? 24 : 0) +
                            (dep_meta.b_keyframe || s->bluray.frames >= s->bluray.gop ? x264_mvc_bluray_key_bytes( &s->bluray ) : 0) };
        if( s->view_vbv )
        {
            mvc_account( s, &s->view_hrd[0], "base view", bytes[0] );
            mvc_account( s, &s->view_hrd[1], "dependent view", bytes[1] );
        }
        if( s->combined_hrd )
            mvc_account( s, &s->hrd, "combined", bytes[0] + bytes[1] );
        s->view_bits[0] += 8. * bytes[0];
        s->view_bits[1] += 8. * bytes[1];
        s->peak_bits = fmax( s->peak_bits, 8. * (bytes[0] + bytes[1]) );
    }
    if( s->trace && fprintf( s->trace, "%" PRId64 ",%d,%d,%d,%.3f\n",
            s->written, base_job->base_size, size, base_job->base_size + size,
            s->combined_hrd ? s->hrd.fill_bits / 1000.0 : -1.0 ) < 0 )
        return -1;
    if( !s->stats_only &&
        x264_mvc_write_au( s->out, s->depout, base_job->nals, base_job->nal_count,
                           dep_nals, dep_count, s->level, s->mask, &s->bluray ) )
        return -1;
    s->pending_head = base_job->next;
    if( !s->pending_head ) s->pending_tail = NULL;
    mvc_job_destroy( base_job );
    ++s->written;
    return 0;
}

/* Dependent picture n is coded while the base view codes picture n+1. One step
 * codes one picture of each; what they hand over (reconstruction, stream, bits
 * spent) changes hands only between steps. Without the thread the same steps run
 * one after the other. (Slices of one picture watch each other's size when a
 * peak is set, as in stock x264; near the limit two runs can differ by that.) */
typedef struct
{
    mvc_pair_state_t *pair;
    x264_mvc_shared_rc_t *shared;
    x264_picture_t *input;
    int threaded, busy, quit, result;
#if HAVE_THREAD
    x264_pthread_t thread;
    x264_pthread_mutex_t mutex;
    x264_pthread_cond_t cond;
#endif
} mvc_step_t;

static void mvc_step_dependent( mvc_step_t *s )
{
    int result = mvc_pair_feed( s->pair, s->input );
    /* Without a picture there is no plan, and the base view must not wait for one. */
    if( s->shared ) x264_mvc_shared_publish( s->shared, NULL );
    s->result = result;
}
#if HAVE_THREAD
static void *mvc_step_worker( void *opaque )
{
    mvc_step_t *s = opaque;
    x264_pthread_mutex_lock( &s->mutex );
    for( ;; )
    {
        while( !s->busy && !s->quit ) x264_pthread_cond_wait( &s->cond, &s->mutex );
        if( !s->busy ) break;
        x264_pthread_mutex_unlock( &s->mutex );
        mvc_step_dependent( s );
        x264_pthread_mutex_lock( &s->mutex );
        s->busy = 0;
        x264_pthread_cond_broadcast( &s->cond );
    }
    x264_pthread_mutex_unlock( &s->mutex );
    return NULL;
}
#endif
static void mvc_step_open( mvc_step_t *s, int threaded )
{
#if HAVE_THREAD
    if( !threaded || x264_pthread_mutex_init( &s->mutex, NULL ) ) return;
    if( !x264_pthread_cond_init( &s->cond, NULL ) )
    {
        if( !x264_pthread_create( &s->thread, NULL, mvc_step_worker, s ) ) { s->threaded = 1; return; }
        x264_pthread_cond_destroy( &s->cond );
    }
    x264_pthread_mutex_destroy( &s->mutex );
#endif
}
static void mvc_step_close( mvc_step_t *s )
{
#if HAVE_THREAD
    if( !s->threaded ) return;
    x264_pthread_mutex_lock( &s->mutex );
    s->quit = 1;
    x264_pthread_cond_broadcast( &s->cond );
    x264_pthread_mutex_unlock( &s->mutex );
    x264_pthread_join( s->thread, NULL );
    x264_pthread_cond_destroy( &s->cond );
    x264_pthread_mutex_destroy( &s->mutex );
    s->threaded = 0;
#endif
}
/* Code the next base picture (from base_input) and the dependent picture before it (from dep_input). */
static int mvc_step( mvc_step_t *s, mvc_view_t *base, x264_picture_t *base_input, x264_picture_t *dep_input, int first )
{
    x264_nal_t *nals = NULL;
    int count = 0, failed = 0;
    x264_picture_t out = {0};
    s->input = dep_input;
    s->result = 0;
    if( first )
    {
        if( s->shared ) x264_mvc_shared_publish( s->shared, NULL );
    }
    else if( s->threaded )
    {
#if HAVE_THREAD
        x264_pthread_mutex_lock( &s->mutex );
        s->busy = 1;
        x264_pthread_cond_broadcast( &s->cond );
        x264_pthread_mutex_unlock( &s->mutex );
#endif
    }
    else mvc_step_dependent( s );
    int size = x264_encoder_encode( base->encoder, &nals, &count, base_input, &out );
    mvc_job_t *job = size > 0 ? mvc_job_create( base, size, nals, count, &out, s->pair->stats_only ) : NULL;
    failed = size < 0 || (size > 0 && !job);
#if HAVE_THREAD
    if( s->threaded )
    {
        x264_pthread_mutex_lock( &s->mutex );
        while( s->busy ) x264_pthread_cond_wait( &s->cond, &s->mutex );
        x264_pthread_mutex_unlock( &s->mutex );
    }
#endif
    if( s->shared ) x264_mvc_shared_commit( s->shared );
    if( failed || s->result )
    {
        mvc_job_destroy( job );
        return -1;
    }
    return mvc_pair_queue_base( s->pair, job );
}

/* Divide a combined limit in fixed parts. Unset views get percent (base) or what is left. */
static int mvc_split( int *base, int *dep, int total, int percent )
{
    if( *base <= 0 )
        *base = *dep > 0 ? total - *dep : (int)(total * (int64_t)percent / 100);
    if( *dep <= 0 )
        *dep = total - *base;
    if( *base > 0 && *dep > 0 && (int64_t)*base + *dep <= total )
        return 0;
    fprintf( stderr, "x264 MVC: per-view limits do not fit in the combined limit %d\n", total );
    return -1;
}

/* Frame rate codes of the disc format. */
static int mvc_disc_rate( const x264_param_t *p )
{
    static const struct { int num, den, code; } rate[] = { {24000,1001,1}, {24,1,2}, {25,1,3}, {30000,1001,4}, {50,1,6}, {60000,1001,7} };
    for( int i = 0; i < 6; i++ )
        if( (int64_t)p->i_fps_num * rate[i].den == (int64_t)p->i_fps_den * rate[i].num )
            return rate[i].code;
    return 0;
}

/* --mvc-bluray3d: fill in what the user left open and depends on other settings; x264.c
 * sets the rest. This must only choose values the user could give as options too, so
 * that a preset and the same options by hand write the same stream. A player reads a
 * disc at 48 Mb/s, both views, audio and overhead included, and the clip of the second
 * view at 35 Mb/s. */
static void mvc_bluray_preset( x264_param_t *p, x264_mvc_cli_opts_t *o )
{
    double fps = (double)p->i_fps_num / p->i_fps_den;
    if( p->i_keyint_max < 0 )
        p->i_keyint_max = fps < 1 ? 1 : (int)(fps + .5);
    /* Annex A.4: no deblocking when both views together may exceed 48000 kb/s. */
    if( p->b_deblocking_filter == MVC_DEBLOCK_AUTO )
        p->b_deblocking_filter = o->combined_vbv_maxrate <= 48000;
    /* x264's own Blu-ray switch would silently cut these back. */
    if( p->b_bluray_compat && (p->i_bframe > 3 || p->i_frame_reference > 6 || p->i_dpb_size > 6 ||
        p->analyse.i_weighted_pred > X264_WEIGHTP_SIMPLE) )
    {
        p->b_bluray_compat = 0;
        p->b_aud = 1;
        p->i_nal_hrd = X264_NAL_HRD_VBR;
    }
    if( !o->base_percent )
    {
        /* The most the format allows for one view. */
        if( p->rc.i_vbv_max_bitrate <= 0 ) p->rc.i_vbv_max_bitrate = MVC_MIN( o->combined_vbv_maxrate, 40000 );
        if( o->dependent_vbv_maxrate <= 0 ) o->dependent_vbv_maxrate = MVC_MIN( o->combined_vbv_maxrate, 40000 );
        if( p->rc.i_vbv_buffer_size <= 0 ) p->rc.i_vbv_buffer_size = MVC_MIN( o->combined_vbv_bufsize, 30000 );
        if( o->dependent_vbv_bufsize <= 0 ) o->dependent_vbv_bufsize = MVC_MIN( o->combined_vbv_bufsize, 30000 );
    }
}

/* The limits of the format: BDA white paper 2.B, July 2011, Figure 6-3 and Annex A. */
static void mvc_bluray_check( const x264_param_t *p, const x264_mvc_cli_opts_t *o, int w, int h )
{
    double fps = (double)p->i_fps_num / p->i_fps_den;
    int rate = mvc_disc_rate( p );
#define BD_WARN( cond, ... ) if( cond ) fprintf( stderr, "x264 MVC [warning]: outside the Blu-ray 3D format: " __VA_ARGS__ )
    BD_WARN( !(w == 1920 && h == 1080 && rate == 1) && !(w == 1280 && h == 720 && rate >= 6),
             "%dx%d at %.3f fps; 3D discs hold 1920x1080 at 24000/1001 or 1280x720 at 50 or 60000/1001\n", w, h, fps );
    BD_WARN( o->combined_vbv_maxrate > (p->b_deblocking_filter ? 48000 : 60000) || p->rc.i_vbv_max_bitrate > 40000 || o->dependent_vbv_maxrate > 40000,
             "peak above 40000 kb/s for a view, or combined above 48000 (60000 with --no-deblock)\n" );
    BD_WARN( p->rc.i_vbv_buffer_size > 30000 || o->dependent_vbv_bufsize > 30000 || o->combined_vbv_bufsize > 60000,
             "buffer above 30000 kbit per view\n" );
    BD_WARN( p->i_level_idc > 41, "level above 4.1\n" );
    BD_WARN( p->i_keyint_max > (int)(fps + .5), "more than one second between keyframes\n" );
    BD_WARN( p->i_bframe > 3 || p->i_frame_reference > 3 || p->i_dpb_size > 3, "more than 3 B or 3 reference pictures per view\n" );
    BD_WARN( p->i_slice_count > 0 && p->i_slice_count < 6, "less than six slices per view\n" );
#undef BD_WARN
}

int x264_mvc_cli_encode( const x264_param_t *param, const x264_mvc_cli_opts_t *opt,
                         x264_mvc_read_picture reader, void *opaque )
{
    int result = -1;
    int allocated = 0;
    int srcw = 0, srch = 0, w = 0, h = 0;
    int64_t submitted = 0, written = 0;
    int stats_only = 0, target_base = 0, target_dep = 0;
    char *base_stats = NULL, *dep_stats = NULL;
    x264_mvc_joint_plan_t plan = {0};
    x264_mvc_hrd_t aggregate = {0};
    x264_mvc_cli_opts_t view_opt;
    int combined_hrd = 0;
    x264_mvc_shared_rc_t shared = {0};
    mvc_step_t step = {0};
    int shared_ready = 0;
    FILE *output = NULL, *dependent_output = NULL, *trace = NULL;
    mvc_view_t base = {0}, dependent = {0};
    x264_picture_t src = {0}, src_right = {0}, left = {0}, right[2] = {{0}};
    x264_param_t settings;
    mvc_pair_state_t pair = {0};
    if( !param || !opt || !reader || !opt->enabled ) goto done;
    if( param->rc.b_stat_write && param->rc.b_stat_read ) goto done;
    view_opt = *opt;
    opt = &view_opt;
    if( opt->bluray3d )
    {
        /* The total always applies; limits given for one view are extra ceilings.
         * Set here because the plan of a second pass needs them too. */
        if( !view_opt.combined_vbv_maxrate ) view_opt.combined_vbv_maxrate = opt->bluray3d == 2 ? 60000 : 40000;
        if( !view_opt.combined_vbv_bufsize ) view_opt.combined_vbv_bufsize = 20000;
    }
    if( !opt->bluray3d && !!opt->combined_vbv_maxrate != !!opt->combined_vbv_bufsize )
    {
        fprintf(stderr,"x264 MVC: combined VBV requires both --mvc-combined-vbv-* options\n");
        goto done;
    }
    x264_param_t source = *param;
    if( opt->combined_bitrate )
    {
        if( opt->dependent_bitrate )
        {
            fprintf( stderr, "x264 MVC: --mvc-combined-bitrate and --mvc-dependent-bitrate exclude each other\n" );
            goto done;
        }
        source.rc.i_rc_method = X264_RC_ABR;
        source.rc.i_bitrate = 0;
        if( mvc_split( &source.rc.i_bitrate, &view_opt.dependent_bitrate, opt->combined_bitrate,
                       opt->base_percent ? opt->base_percent : 60 ) ) goto done;
        param = &source;
    }
    stats_only = param->rc.b_stat_write;
    if( stats_only || param->rc.b_stat_read )
    {
        const char *stem = stats_only ? param->rc.psz_stat_out : param->rc.psz_stat_in;
        if( !stem || !*stem ) stem = "x264_2pass.log";
        base_stats = mvc_stats_name( stem, "base" );
        dep_stats = mvc_stats_name( stem, "dependent" );
        if( !base_stats || !dep_stats ) goto done;
        if( param->rc.i_rc_method != X264_RC_ABR )
        {
            fprintf( stderr, "x264 MVC: two-pass requires an ABR --bitrate target\n" );
            goto done;
        }
        if( param->rc.b_stat_read && !opt->no_joint_ratecontrol )
        {
            int configured_dep=opt->dependent_bitrate ? opt->dependent_bitrate : param->rc.i_bitrate;
            if( x264_mvc_joint_plan( &plan, base_stats, dep_stats, param->rc.i_bitrate,
                                     configured_dep, (double)param->i_fps_num/param->i_fps_den,
                                     opt->combined_vbv_maxrate, opt->combined_vbv_bufsize,
                                     !opt->combined_bitrate || opt->base_percent ) )
            {
                fprintf(stderr,"x264 MVC: invalid or mismatched first-pass RD statistics\n");
                goto done;
            }
            target_base=plan.bitrate[0];
            target_dep=plan.bitrate[1];
        }
    }
    srcw = param->i_width;
    srch = param->i_height;
    if( param->i_bitdepth != 8 || (param->i_csp & X264_CSP_MASK) != X264_CSP_I420 ||
        srcw <= 0 || srch <= 0 || (srcw & 1) || (srch & 1) || param->b_vfr_input ||
        !param->i_fps_den || !param->i_fps_num ) goto done;
    if( opt->dependent_filename && !strcmp( opt->output_filename, opt->dependent_filename ) ) goto done;
    w = opt->layout == 0 ? srcw/2 : srcw;
    h = opt->layout == 1 ? srch/2 : srch;
    if( (w & 1) || (h & 1) ) goto done;
    settings = *param;
    if( opt->layout == 2 && !opt->user_fps )
    {
        if( settings.i_fps_den > UINT32_MAX/2 ) goto done;
        settings.i_fps_den *= 2;
        settings.i_timebase_num = settings.i_fps_den;
        settings.i_timebase_den = settings.i_fps_num;
    }
    if( opt->bluray3d ) mvc_bluray_preset( &settings, &view_opt );
    if( param->b_bluray_compat ) mvc_bluray_check( &settings, &view_opt, w, h );
    /* Separate per-eye and aggregate buffers share the same nominal fps. */
    if( opt->combined_vbv_maxrate && settings.i_fps_num && settings.i_fps_den &&
        !param->rc.b_stat_write )
    {
        if( x264_mvc_hrd_init( &aggregate, opt->combined_vbv_maxrate,
                     opt->combined_vbv_bufsize, (double)settings.i_fps_num/settings.i_fps_den ) ) goto done;
        combined_hrd=1;
    }
    if( opt->requested_frames ) settings.i_frame_total = opt->requested_frames;
    else if( opt->layout == 2 && settings.i_frame_total > 0 ) settings.i_frame_total /= 2;
    if( !stats_only && !opt->output_filename ) goto done;
    if( x264_mvc_planes_wanted( &opt->planes ) )
    {
        /* With alternating frames the number of pairs is only an estimate. */
        if( !(pair.bluray.planes = x264_mvc_planes_open( &opt->planes, mvc_disc_rate( &settings ), opt->layout == 2 ? 0 : param->i_frame_total )) )
            goto done;
    }
    if( combined_hrd )
    {
        int *rate = &settings.rc.i_vbv_max_bitrate, *buf = &settings.rc.i_vbv_buffer_size;
        int *dep_rate = &view_opt.dependent_vbv_maxrate, *dep_buf = &view_opt.dependent_vbv_bufsize;
        if( opt->base_percent )
        {
            /* The user wants fixed parts: two separate buffers. */
            if( mvc_split( rate, dep_rate, opt->combined_vbv_maxrate, opt->base_percent ) ||
                mvc_split( buf, dep_buf, opt->combined_vbv_bufsize, opt->base_percent ) )
                goto done;
            fprintf( stderr, "x264 MVC: peak %d+%d kb/s, buffer %d+%d kbit (base+dependent, fixed)\n", *rate, *dep_rate, *buf, *dep_buf );
        }
        else
        {
            /* Only the total counts. Limits of a single view are its own ceiling. */
            if( *rate <= 0 ) *rate = opt->combined_vbv_maxrate;
            if( *dep_rate <= 0 ) *dep_rate = opt->combined_vbv_maxrate;
            if( *buf <= 0 ) *buf = opt->combined_vbv_bufsize;
            if( *dep_buf <= 0 ) *dep_buf = opt->combined_vbv_bufsize;
            shared.s.vbv = 1;
            shared.s.rate = opt->combined_vbv_maxrate * 1000.;
            shared.s.size = opt->combined_vbv_bufsize * 1000.;
            shared.s.fill = .9 * shared.s.size;
            shared.s.refill = shared.s.rate * settings.i_fps_den / settings.i_fps_num;
            fprintf( stderr, "x264 MVC: peak %d kb/s, buffer %d kbit for both views together, split by content\n",
                     opt->combined_vbv_maxrate, opt->combined_vbv_bufsize );
        }
        int dep_avg = target_dep ? target_dep : view_opt.dependent_bitrate ? view_opt.dependent_bitrate : settings.rc.i_bitrate;
        int base_avg = target_base ? target_base : settings.rc.i_bitrate;
        if( settings.rc.i_rc_method == X264_RC_ABR && (int64_t)base_avg + dep_avg > opt->combined_vbv_maxrate )
            fprintf( stderr, "x264 MVC [warning]: average bitrate %d kb/s is above the peak %d kb/s\n",
                     base_avg + dep_avg, opt->combined_vbv_maxrate );
    }
    shared.s.base_share = .6;
    if( target_base > 0 && target_dep > 0 )
        shared.s.base_share = (double)target_base / ((double)target_base + target_dep);
    if( opt->combined_bitrate && !opt->base_percent && !param->rc.b_stat_read )
    {
        shared.s.abr = 1;
        shared.s.abr_rate[0] = settings.rc.i_bitrate * 1000.;
        shared.s.abr_rate[1] = view_opt.dependent_bitrate * 1000.;
    }
    if( opt->rc_trace_filename && !stats_only )
    {
        if( !strcmp( opt->rc_trace_filename, "-" ) ||
            !strcmp( opt->rc_trace_filename, opt->output_filename ) ||
            (opt->dependent_filename &&
             !strcmp( opt->rc_trace_filename, opt->dependent_filename )) )
        {
            fprintf( stderr, "x264 MVC: trace path conflicts with video output\n" );
            goto done;
        }
        trace = fopen( opt->rc_trace_filename, "wb" );
        if( !trace || fprintf( trace, "pair,base_bytes,dependent_bytes,total_bytes,cpb_fill_kbit\n" ) < 0 )
            goto done;
    }
    output = stats_only ? NULL : (!strcmp( opt->output_filename, "-" ) ? stdout : fopen( opt->output_filename, "w+b" ));
    if( !stats_only && !output ) goto done;
    dependent_output = output;
    if( opt->dependent_filename && !stats_only )
    {
        dependent_output = !strcmp( opt->dependent_filename, "-" ) ? stdout :
            fopen( opt->dependent_filename, "w+b" );
        if( !dependent_output || dependent_output == output ) goto done;
    }
    /* In MVC mode --threads is a *combined* budget, not per-eye. Reserve
     * at least one encoding worker for each view. A budget of one uses the
     * serial path to avoid two active encoder workers. Stock 2D is untouched. */
    int thread_budget = settings.i_threads;
    if( thread_budget == X264_THREADS_AUTO )
        thread_budget = x264_cpu_num_processors();
    if( thread_budget < 1 ) thread_budget = 1;
    int base_threads = thread_budget > 1 ? (thread_budget + 1) / 2 : 1;
    int dep_threads = thread_budget > 1 ? thread_budget / 2 : 1;
    fprintf( stderr, "x264 MVC: total frame/slice workers %d (base %d, dependent %d)\n",
             thread_budget, base_threads, dep_threads );
    if( x264_pthread_mutex_init( &shared.mutex, NULL ) ) goto done;
    if( x264_pthread_cond_init( &shared.cond, NULL ) ) { x264_pthread_mutex_destroy( &shared.mutex ); goto done; }
    shared_ready = 1;
    pair.bluray.gop = MVC_MIN( (unsigned)settings.i_keyint_max, X264_MVC_MAX_OFFSET_FRAMES );
    pair.bluray.disc = opt->bluray_compat;
    pair.bluray.total = settings.i_frame_total;
    if( opt->empty_planes || pair.bluray.planes )
    {
        pair.bluray.frame_rate = mvc_disc_rate( &settings );
        if( !pair.bluray.frame_rate )
        {
            if( pair.bluray.planes ) fprintf( stderr, "x264 MVC [warning]: no disc frame rate, so the 3D planes are marked as 23.976 fps\n" );
            pair.bluray.frame_rate = 1;
        }
    }
    settings.mvc_key_bits = 8 * x264_mvc_bluray_key_bytes( &pair.bluray );
    settings.mvc_key_interval = pair.bluray.gop;
    if( mvc_open( &base, &settings, opt->prediction_mask, 0, &view_opt, w, h, base_threads, base_stats, target_base, &plan,
                  shared.s.vbv || shared.s.abr ? &shared : NULL ) ||
        mvc_open( &dependent, &settings, opt->prediction_mask, 1, &view_opt, w, h, dep_threads, dep_stats, target_dep, &plan,
                  shared.s.vbv || shared.s.abr ? &shared : NULL ) ) goto done;
    if( x264_picture_alloc( &src, X264_CSP_I420, srcw, srch ) ) goto done;
    allocated = 1;
    if( x264_picture_alloc( &src_right, X264_CSP_I420, srcw, srch ) ) goto done;
    allocated = 2;
    if( x264_picture_alloc( &left, X264_CSP_I420, w, h ) ) goto done;
    allocated = 3;
    if( x264_picture_alloc( &right[0], X264_CSP_I420, w, h ) ) goto done;
    allocated = 4;
    if( x264_picture_alloc( &right[1], X264_CSP_I420, w, h ) ) goto done;
    allocated = 5;
    pair.dependent = &dependent;
    pair.out = output;
    pair.depout = dependent_output;
    pair.mask = opt->prediction_mask;
    pair.stats_only = stats_only;
    pair.trace = trace;
    if(combined_hrd) { pair.hrd=aggregate; pair.combined_hrd=1; }
    if( !stats_only && base.param.rc.i_vbv_max_bitrate > 0 && base.param.rc.i_vbv_buffer_size > 0 )
    {
        double fps = (double)settings.i_fps_num / settings.i_fps_den;
        pair.view_vbv = !x264_mvc_hrd_init( &pair.view_hrd[0], base.param.rc.i_vbv_max_bitrate, base.param.rc.i_vbv_buffer_size, fps ) &&
                        !x264_mvc_hrd_init( &pair.view_hrd[1], dependent.param.rc.i_vbv_max_bitrate, dependent.param.rc.i_vbv_buffer_size, fps );
    }
    if( !stats_only && (mvc_headers( &base ) || mvc_headers( &dependent )) ) goto done;
    pair.level = base.level;
    step.pair = &pair;
    step.shared = shared.s.vbv || shared.s.abr ? &shared : NULL;
    mvc_step_open( &step, !opt->serial_mode && thread_budget > 1 );
    fprintf( stderr, "x264 MVC: views coded %s\n", step.threaded ? "at the same time, the dependent view one picture behind" : "in turn" );
    /* Both views receive their pictures in display order; coded pictures come
     * out in the same decode order, the dependent view one step later. */
    while( !settings.i_frame_total || submitted < settings.i_frame_total )
    {
        int a = reader( opaque, &src, opt->layout == 2 ? 2 * submitted : submitted, 0 );
        if( a < 0 ) goto done;
        if( a > 0 ) break;
        if( opt->layout == 3 || opt->layout == 2 )
        {
            int b = reader( opaque, &src_right, opt->layout == 2 ? 2 * submitted + 1 : submitted,
                            opt->layout == 3 );
            if( b ) goto done;
        }
        /* What comes first in the input, and what comes second. */
        x264_picture_t *eye = &right[submitted & 1];
        x264_picture_t *first = opt->swap_eyes ? eye : &left, *second = opt->swap_eyes ? &left : eye;
        if( opt->layout == 0 )
        {
            mvc_copy_region( first, &src, 0, 0, w, h );
            mvc_copy_region( second, &src, w, 0, w, h );
        }
        else if( opt->layout == 1 )
        {
            mvc_copy_region( first, &src, 0, 0, w, h );
            mvc_copy_region( second, &src, 0, h, w, h );
        }
        else
        {
            mvc_copy_region( first, &src, 0, 0, w, h );
            mvc_copy_region( second, &src_right, 0, 0, w, h );
        }
        left.i_pts = eye->i_pts = submitted;
        if( mvc_step( &step, &base, &left, &right[!(submitted & 1)], !submitted ) ) goto done;
        submitted++;
    }
    if( submitted )
    {
        x264_picture_t *last = &right[!(submitted & 1)];
        while( x264_encoder_delayed_frames( base.encoder ) )
        {
            if( mvc_step( &step, &base, NULL, last, 0 ) ) goto done;
            last = NULL;
        }
        do
        {
            step.input = last;
            mvc_step_dependent( &step );
            if( step.shared ) x264_mvc_shared_commit( step.shared );
            if( step.result ) goto done;
            last = NULL;
        } while( x264_encoder_delayed_frames( dependent.encoder ) );
    }
    if( pair.pending_head ) goto done;
    written = pair.written;
    if( trace && fflush( trace ) ) goto done;
    if( !stats_only && x264_mvc_bluray_finish( dependent_output, &pair.bluray ) ) goto done;
    if( x264_encoder_delayed_frames( dependent.encoder ) || written != submitted ||
        (output && fflush( output )) || (dependent_output && dependent_output != output && fflush( dependent_output )) ) goto done;
    if( !stats_only && written )
    {
        const mvc_pair_state_t *s = &pair;
        double kbps = (double)settings.i_fps_num / settings.i_fps_den / written / 1000.;
        fprintf( stderr, "x264 MVC: %.0f kb/s total (base %.0f, dependent %.0f), largest pair %.0f kbit",
                 (s->view_bits[0] + s->view_bits[1]) * kbps, s->view_bits[0] * kbps, s->view_bits[1] * kbps, s->peak_bits / 1000. );
        if( s->combined_hrd )
            fprintf( stderr, ", lowest combined buffer %.0f of %.0f kbit", s->hrd.minimum_fill_bits / 1000., s->hrd.capacity_bits / 1000. );
        fprintf( stderr, "\n" );
        if( s->violations )
        {
            fprintf( stderr, "x264 MVC [%s]: %" PRId64 " violations of the requested buffer; the stream does not meet its limits\n",
                     param->b_bluray_compat ? "error" : "warning", s->violations );
            if( param->b_bluray_compat ) goto done;
        }
    }
    if( !stats_only ) x264_mvc_planes_finish( pair.bluray.planes, written );
    fprintf( stderr, "x264 MVC: %" PRId64 " stereo pairs %s\n", written, stats_only ? "analyzed (no video written)" : "encoded" );
    result = 0;
done:
    mvc_step_close( &step );
    if( shared_ready ) { x264_pthread_cond_destroy( &shared.cond ); x264_pthread_mutex_destroy( &shared.mutex ); }
    mvc_pair_destroy( &pair );
    x264_mvc_planes_close( pair.bluray.planes );
    if( result ) fprintf( stderr, "x264 [error]: MVC encode failed; verify input layouts and constraints\n" );
    if( allocated >= 5 ) x264_picture_clean( &right[1] );
    if( allocated >= 4 ) x264_picture_clean( &right[0] );
    if( allocated >= 3 ) x264_picture_clean( &left );
    if( allocated >= 2 ) x264_picture_clean( &src_right );
    if( allocated >= 1 ) x264_picture_clean( &src );
    if( dependent.encoder ) x264_encoder_close( dependent.encoder );
    if( base.encoder ) x264_encoder_close( base.encoder );
    if( dependent_output && dependent_output != stdout && dependent_output != output ) fclose( dependent_output );
    if( output && output != stdout ) fclose( output );
    if( trace ) fclose( trace );
    free( base_stats );
    free( dep_stats );
    x264_mvc_joint_plan_clean(&plan);
    return result;
}
