/* Depths of the 3D planes (offset sequences) of Blu-ray 3D. GPL-2.0-or-later. */
#ifndef X264_MVC_PLANES_H
#define X264_MVC_PLANES_H
#include <stdint.h>
#define X264_MVC_PLANES 32
/* What the user asked for. Everything is optional. */
typedef struct
{
    const char *plane[X264_MVC_PLANES]; /* "PLANES:DEPTH" or "PLANES:MIN:MAX:INTERVAL" */
    int count;
    const char *job;      /* JSON batch job */
    const char *json;     /* plane JSON, a file or a directory */
    const char *ofs;      /* OFS file or directory */
    const char *target;   /* planes the imported ones go to */
    const char *fill;     /* depth for a plane whose length differs from the video */
    int force;            /* depth 0 becomes +1 instead of an error */
} x264_mvc_plane_opts_t;
typedef struct x264_mvc_planes_t x264_mvc_planes_t;
static inline int x264_mvc_planes_wanted( const x264_mvc_plane_opts_t *o )
{
    return o->count || o->job || o->json || o->ofs || o->target || o->fill || o->force;
}
/* frame_rate: disc frame rate code. frames: pictures per view, 0 if unknown. NULL on error. */
x264_mvc_planes_t *x264_mvc_planes_open( const x264_mvc_plane_opts_t *o, int frame_rate, int64_t frames );
/* Depth bytes of a plane for the pictures from first on, in display order. */
int x264_mvc_planes_read( x264_mvc_planes_t *s, int plane, int64_t first, int count, uint8_t *dst );
/* Tells the user when imported planes did not have the length of the video. */
void x264_mvc_planes_finish( const x264_mvc_planes_t *s, int64_t frames );
void x264_mvc_planes_close( x264_mvc_planes_t *s );
#endif
