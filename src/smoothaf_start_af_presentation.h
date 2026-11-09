#ifndef SMOOTHAF_START_AF_PRESENTATION_H
#define SMOOTHAF_START_AF_PRESENTATION_H

/* Pure presentation seam for the Start AF menu entry.  The production menu
 * supplies a snapshot of already-published lifecycle state; this module does
 * not create or advance an episode. */

#define SMOOTHAF_START_AF_PHYSICAL_IDLE     0
#define SMOOTHAF_START_AF_PHYSICAL_MOVING   1
#define SMOOTHAF_START_AF_PHYSICAL_COMPLETE 2
#define SMOOTHAF_START_AF_PHYSICAL_FAILED   3

#define SMOOTHAF_START_AF_EPISODE_WAITING  0
#define SMOOTHAF_START_AF_EPISODE_PROBING  1
#define SMOOTHAF_START_AF_EPISODE_SETTLING 2
#define SMOOTHAF_START_AF_EPISODE_COOLDOWN 3

#define SMOOTHAF_START_AF_ADAPTIVE_SEARCHING 0
#define SMOOTHAF_START_AF_ADAPTIVE_CONVERGED 2
#define SMOOTHAF_START_AF_ADAPTIVE_CANDIDATE 1
#define SMOOTHAF_START_AF_ADAPTIVE_REACQUIRE 3
#define SMOOTHAF_START_AF_CLASSIC_SEARCHING 0
#define SMOOTHAF_START_AF_CLASSIC_CANDIDATE 1
#define SMOOTHAF_START_AF_CLASSIC_CONVERGED 2
#define SMOOTHAF_START_AF_CLASSIC_REACQUIRE 3
#define SMOOTHAF_START_AF_NEXT_BLOCK_NONE 0
#define SMOOTHAF_START_AF_NEXT_BLOCK_SAFETY_PAUSED 4
#define SMOOTHAF_START_AF_NEXT_BLOCK_ACQUIRE_EXHAUSTED 11

struct smoothaf_start_af_presentation_snapshot
{
    int enabled;
    int af_mode;
    int monitor_enabled;
    int pending;
    int armed;
    int awaiting_result;
    int physical_state;
    int episode_state;
    int adaptive_enabled;
    int adaptive_lifecycle;
    int classic_hold_lifecycle;
    int next_episode_block;
    int current_block;
};

static inline const char *smoothaf_start_af_presentation(
    const struct smoothaf_start_af_presentation_snapshot *snapshot)
{
    if (!snapshot) return "INACTIVE";
    if (snapshot->pending) return "RESTART PENDING";
    if (snapshot->physical_state == SMOOTHAF_START_AF_PHYSICAL_MOVING)
        return "MOVING";
    if (!snapshot->enabled || snapshot->af_mode == 0) return "INACTIVE";
    if (snapshot->current_block) return "BLOCKED";
    if (!snapshot->monitor_enabled) return "WAIT MONITOR";
    if (snapshot->next_episode_block == SMOOTHAF_START_AF_NEXT_BLOCK_ACQUIRE_EXHAUSTED)
        return "ACQUIRE EXHAUSTED";
    if (snapshot->next_episode_block == SMOOTHAF_START_AF_NEXT_BLOCK_SAFETY_PAUSED)
        return "SAFETY PAUSED";
    if (snapshot->armed || snapshot->awaiting_result)
    {
        if (snapshot->awaiting_result ||
            snapshot->episode_state == SMOOTHAF_START_AF_EPISODE_SETTLING)
            return "SETTLING";
        if (snapshot->episode_state == SMOOTHAF_START_AF_EPISODE_PROBING)
            return "PROBING";
        if ((snapshot->adaptive_enabled &&
             snapshot->adaptive_lifecycle == SMOOTHAF_START_AF_ADAPTIVE_CONVERGED) ||
            (!snapshot->adaptive_enabled &&
             snapshot->classic_hold_lifecycle == SMOOTHAF_START_AF_CLASSIC_CONVERGED))
            return "HOLD";
        if ((snapshot->adaptive_enabled &&
             snapshot->adaptive_lifecycle == SMOOTHAF_START_AF_ADAPTIVE_SEARCHING) ||
            (!snapshot->adaptive_enabled &&
             snapshot->classic_hold_lifecycle == SMOOTHAF_START_AF_CLASSIC_SEARCHING))
            return "SEARCHING";
        if ((snapshot->adaptive_enabled &&
             snapshot->adaptive_lifecycle == SMOOTHAF_START_AF_ADAPTIVE_REACQUIRE) ||
            (!snapshot->adaptive_enabled &&
             snapshot->classic_hold_lifecycle == SMOOTHAF_START_AF_CLASSIC_REACQUIRE))
            return "PROBING";
        return "READY";
    }
    return "READY";
}

#endif
