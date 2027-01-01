/* x264 MVC CLI extension. GPL-2.0-or-later; x264 project contributors. */
#ifndef X264_MVC_CLI_H
#define X264_MVC_CLI_H
#include <stdint.h>
#include "x264.h"
#include "planes.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Deblocking left to the Blu-ray 3D preset; --deblock and --no-deblock replace it. */
#define MVC_DEBLOCK_AUTO 2
/* MVC options never change the default AVC encoding path. */
typedef struct {
    int enabled;
    int layout; /* 0=sbs, 1=top-bottom, 2=alternating frames, 3=separate */
    unsigned prediction_mask; /* I=1, P=2, B=4 */
    const char *right_filename;
    const char *dependent_filename;
    const char *output_filename;
    int user_fps;
    int base_percent; /* fixed part of the combined limits for the base view; 0: follow the content */
    int bluray3d; /* Preset, only fills in options that were not given; 1: 48 Mb/s disc, 2: the most the format allows. */
    int bluray_compat; /* Stream structure of Blu-ray 3D, on by default. */
    int empty_planes; /* Write the 3D planes even if none has a depth, on by default. */
    int swap_eyes; /* The input has the right eye first. */
    int requested_frames;
    x264_mvc_plane_opts_t planes; /* depths of the 3D planes */
    int serial_mode; /* Codes the views in turn instead of at the same time, for diagnostics. */
    /* 0 inherits the corresponding stock x264 rate-control parameter. */
    const char *rc_trace_filename; /* Completed decode-order pair CSV; optional. */
    int no_joint_ratecontrol; /* Preserve explicitly requested independent targets on pass 2. */
    int dependent_bitrate;
    int dependent_vbv_maxrate;
    int dependent_vbv_bufsize;
    int combined_bitrate; /* ABR target for both views together, kbps */
    int combined_vbv_maxrate; /* aggregate elementary-stream peak, kbps */
    int combined_vbv_bufsize; /* aggregate elementary-stream CPB, kbit */
} x264_mvc_cli_opts_t;
/* Returns 0 (picture read), 1 (EOF), -1 (read error). */
typedef int (*x264_mvc_read_picture)( void *opaque, x264_picture_t *picture, int64_t frame, int right );
int x264_mvc_cli_encode( const x264_param_t *param, const x264_mvc_cli_opts_t *opt,
                         x264_mvc_read_picture read_picture, void *opaque );
#ifdef __cplusplus
}
#endif
#endif
