#ifndef SMOOTHAF_MEASURE_TASK_H
#define SMOOTHAF_MEASURE_TASK_H

/* Hardware-independent execution shell for Diagnostic > Measure.  Production
 * supplies callbacks backed by Legacy globals and VRAM; host tests supply
 * simulated globals and a frame.  No callback in this shell can authorize a
 * physical movement. */
struct smoothaf_measure_task_io
{
    void *context;
    int (*block_reason)(void *context);
    int (*read)(void *context, int metric, int *score, int *mean,
                int *sad, int *laplacian);
    int (*has_confidence)(void *context, int score, int mean);
    void (*set_status)(void *context, int status);
    void (*set_code)(void *context, int code);
    void (*set_block)(void *context, int block_reason);
    void (*publish)(void *context, int score, int mean, int sad,
                    int laplacian, int valid, int code);
    int status_measuring;
    int status_idle;
    int status_no_confidence;
    int status_error;
    int status_cancelled;
    int code_waiting;
    int code_ok;
    int code_low;
    int code_error;
    int cancelled_block;
    int disabled_block;
};

enum smoothaf_measure_task_path
{
    SMOOTHAF_MEASURE_TASK_BLOCKED = 0,
    SMOOTHAF_MEASURE_TASK_FRAME_ERROR,
    SMOOTHAF_MEASURE_TASK_VALID_LOW,
    SMOOTHAF_MEASURE_TASK_VALID_CONFIDENT,
};

static inline enum smoothaf_measure_task_path smoothaf_measure_task_run(
    const struct smoothaf_measure_task_io *io, int metric)
{
    int reason;
    int score = -1;
    int mean = 0;
    int sad = 0;
    int laplacian = 0;
    int confident;

    if (!io || !io->block_reason || !io->read || !io->publish)
        return SMOOTHAF_MEASURE_TASK_BLOCKED;
    if (io->set_status) io->set_status(io->context, io->status_measuring);
    if (io->set_code) io->set_code(io->context, io->code_waiting);

    reason = io->block_reason(io->context);
    if (reason)
    {
        if (io->set_block) io->set_block(io->context, reason);
        io->publish(io->context, -1, 0, 0, 0, 0, io->code_error);
        if (io->set_status)
            io->set_status(io->context,
                reason == io->cancelled_block || reason == io->disabled_block
                    ? io->status_cancelled : io->status_error);
        return SMOOTHAF_MEASURE_TASK_BLOCKED;
    }

    if (!io->read(io->context, metric, &score, &mean, &sad, &laplacian))
    {
        io->publish(io->context, -1, mean, sad, laplacian, 0,
                    io->code_error);
        if (io->set_status) io->set_status(io->context, io->status_error);
        return SMOOTHAF_MEASURE_TASK_FRAME_ERROR;
    }

    confident = io->has_confidence
              ? io->has_confidence(io->context, score, mean) : 1;
    io->publish(io->context, score, mean, sad, laplacian, 1,
                confident ? io->code_ok : io->code_low);
    if (io->set_status)
        io->set_status(io->context,
            confident ? io->status_idle : io->status_no_confidence);
    return confident ? SMOOTHAF_MEASURE_TASK_VALID_CONFIDENT
                     : SMOOTHAF_MEASURE_TASK_VALID_LOW;
}

#endif
