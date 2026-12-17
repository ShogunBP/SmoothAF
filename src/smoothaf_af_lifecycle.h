#ifndef SMOOTHAF_AF_LIFECYCLE_H
#define SMOOTHAF_AF_LIFECYCLE_H

#include <stdint.h>

/* A queued Start AF is consumed only at a monitor-owned safe boundary.  A
 * session with no AF episode yet, or a non-executable ARM-only lifecycle, is
 * already replaceable; requiring an executable terminal flag there creates a
 * permanent first-start wait. */
static inline int smoothaf_start_af_pending_can_consume(
    int pending, int monitor_enabled, int monitor_task_requested,
    int cancel, int task_stop_requested, int monitor_deinit,
    uint32_t episode_id, int episode_complete, int episode_executable,
    int summary_pending, int armed, int awaiting_result)
{
    return pending && monitor_enabled && monitor_task_requested && !cancel &&
           !task_stop_requested && !monitor_deinit &&
           (!episode_id || !episode_executable || episode_complete) &&
           !summary_pending && !armed && !awaiting_result;
}

#endif
