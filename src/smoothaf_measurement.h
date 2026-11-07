#ifndef SMOOTHAF_MEASUREMENT_H
#define SMOOTHAF_MEASUREMENT_H

#include <stdint.h>
#include "smoothaf_core.h"

/* Hardware-independent frame boundary used by the production measurement
 * wrapper and by the host diagnostic harness.  The wrapper owns Movie gates
 * and publication; this seam owns only safe frame geometry and metrics. */
struct smoothaf_measurement_frame
{
    const uint8_t *data;
    int width;
    int height;
    int pitch;
};

static inline int smoothaf_measurement_frame_valid(
    const struct smoothaf_measurement_frame *frame)
{
    return frame && frame->data &&
           smoothaf_geometry_ok(frame->width, frame->height, frame->pitch);
}

static inline int smoothaf_measurement_frame_read(
    const struct smoothaf_measurement_frame *frame, int metric,
    int *score_out, int *mean_out, int *sad_out, int *laplacian_out)
{
    const uint8_t *base;
    int sad;
    int laplacian;
    int mean;

    if (score_out) *score_out = -1;
    if (mean_out) *mean_out = 0;
    if (sad_out) *sad_out = 0;
    if (laplacian_out) *laplacian_out = 0;
    if (!smoothaf_measurement_frame_valid(frame)) return 0;

    base = frame->data + smoothaf_roi_top(frame->height) * frame->pitch +
           smoothaf_roi_left(frame->width) * 2;
    smoothaf_measure_all(base, frame->pitch, &sad, &laplacian, &mean);
    if (score_out) *score_out = metric == SMOOTHAF_METRIC_LAPLACIAN
                               ? laplacian : sad;
    if (mean_out) *mean_out = mean;
    if (sad_out) *sad_out = sad;
    if (laplacian_out) *laplacian_out = laplacian;
    return 1;
}

#endif
