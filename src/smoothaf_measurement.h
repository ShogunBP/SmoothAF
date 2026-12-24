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


/* Pick once before acquiring a reference. Keep the same pixels through
 * probe, return and HOLD. Side values are in units of one 64px window. */
static inline int smoothaf_measure_tracking_roi(
    const struct smoothaf_measurement_frame *frame, int metric, int *side,
    int *mean, int *sad, int *lap)
{
    if (!smoothaf_measurement_frame_valid(frame)) return 0;
    int left = smoothaf_roi_left(frame->width);
    const uint8_t *center = frame->data + smoothaf_roi_top(frame->height) * frame->pitch + left * 2;
    int select = *side == 2;
    int offset = select ? 0 : *side;
    if (offset < -1 || offset > 1 ||
        left + offset * SMOOTHAF_ROI_SIZE < 0 ||
        left + (offset + 1) * SMOOTHAF_ROI_SIZE > frame->width) return 0;
    smoothaf_measure_all(center + offset * SMOOTHAF_ROI_SIZE * 2, frame->pitch, sad, lap, mean);
    if (!select) return 1;
    int best = metric == SMOOTHAF_METRIC_LAPLACIAN ? *lap : *sad;
    if (best < 2048 && frame->width >= 3 * SMOOTHAF_ROI_SIZE)
    {
        for (int d = -1; d <= 1; d += 2)
        {
            int a, b, y;
            smoothaf_measure_all(center + d * SMOOTHAF_ROI_SIZE * 2, frame->pitch, &a, &b, &y);
            int score = metric == SMOOTHAF_METRIC_LAPLACIAN ? b : a;
            if (score >= 256 && score > best + best / 2 && smoothaf_has_confidence(score, y))
            {
                offset = d;
                best = score;
                *sad = a;
                *lap = b;
                *mean = y;
            }
        }
    }
    if (smoothaf_has_confidence(best, *mean)) *side = offset;
    return 1;
}

#endif
