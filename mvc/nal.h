/* Annex B MVC NAL adaptation, GPL-2.0-or-later.
 * Original implementation using the published H.264 Annex H syntax. */
#ifndef X264_MVC_NAL_H
#define X264_MVC_NAL_H
#include <stdint.h>
#include <stdio.h>
#include "x264.h"
/* Blu-ray 3D structure (BDA white paper 2.B, July 2011, Annex A): no prefix NAL
 * units, and one offset metadata message in the first dependent unit of a GOP. */
typedef struct
{
    int frame_rate;  /* disc frame rate code, 0: write plain Annex H */
    int gop;         /* frames in a full GOP */
    int frames;      /* frames written of the current GOP */
    int64_t pos;     /* where its message starts, -1 if the output cannot seek */
} x264_mvc_bluray_t;
/* Bytes the writer adds to the dependent view at the start of a GOP. */
int x264_mvc_bluray_key_bytes( int gop );
int x264_mvc_write_au( FILE *out, FILE *depout, const x264_nal_t *base, int base_count,
                       const x264_nal_t *dep, int dep_count, int level_idc, unsigned mask,
                       x264_mvc_bluray_t *bluray );
/* The last GOP can be shorter: write its real length into its message. */
int x264_mvc_bluray_finish( FILE *depout, x264_mvc_bluray_t *bluray );
#endif
