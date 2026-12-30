/* Annex B MVC NAL adaptation, GPL-2.0-or-later.
 * Original implementation using the published H.264 Annex H syntax. */
#ifndef X264_MVC_NAL_H
#define X264_MVC_NAL_H
#include <stdint.h>
#include <stdio.h>
#include "x264.h"
#include "planes.h"
/* Blu-ray 3D structure (BDA white paper 2.B, July 2011, Annex A): no prefix NAL
 * units, timing messages for the dependent view too, and one offset metadata message
 * in the first dependent unit of a GOP. The offset metadata also works on its own.
 * A message names at most 127 pictures; in a longer GOP more of them follow. */
#define X264_MVC_MAX_OFFSET_FRAMES 127
typedef struct
{
    int disc;        /* the whole structure, otherwise plain Annex H */
    int frame_rate;  /* disc frame rate code for the offset metadata, 0: none */
    int gop;         /* frames a message names, unless a keyframe comes earlier */
    int named;       /* frames the last message names */
    int frames;      /* frames written since the last message */
    int64_t total;   /* expected length of the video, 0: unknown */
    int64_t first;   /* number of the first of them */
    x264_mvc_planes_t *planes; /* depths, NULL: all planes stay empty */
    int64_t pos;     /* where its message starts, -1 if the output cannot seek */
} x264_mvc_bluray_t;
/* Bytes the writer adds to a dependent picture that starts a GOP or gets a message. */
int x264_mvc_bluray_key_bytes( const x264_mvc_bluray_t *b );
int x264_mvc_write_au( FILE *out, FILE *depout, const x264_nal_t *base, int base_count,
                       const x264_nal_t *dep, int dep_count, int level_idc, unsigned mask,
                       x264_mvc_bluray_t *bluray );
/* The last message can name fewer pictures: write the real number into it. */
int x264_mvc_bluray_finish( FILE *depout, x264_mvc_bluray_t *bluray );
#endif
