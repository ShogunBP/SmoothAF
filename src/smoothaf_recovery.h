#ifndef SMOOTHAF_RECOVERY_H
#define SMOOTHAF_RECOVERY_H

#include "smoothaf_core.h"

/* Experimental, bounded far-focus acquisition.  This is deliberately a
 * camera-independent state machine: the camera adapter only owns the actual
 * lens command and image sample.  It never sweeps without a command budget. */
#define SMOOTHAF_RECOVERY_COARSE_STEP 3
#define SMOOTHAF_RECOVERY_FINE_STEP   2
#define SMOOTHAF_RECOVERY_FAST_COMMANDS 8
#define SMOOTHAF_RECOVERY_MAX_COMMANDS 12
#define SMOOTHAF_FAR_OFF 0
#define SMOOTHAF_FAR_FAST 1
#define SMOOTHAF_FAR_CINEMATIC 2
#define SMOOTHAF_RECOVERY_TRIGGER_SCORE (SMOOTHAF_MIN_SCORE * 4)

enum smoothaf_recovery_phase
{
    SMOOTHAF_RECOVERY_IDLE = 0,
    SMOOTHAF_RECOVERY_COARSE,
    SMOOTHAF_RECOVERY_BRACKET,
    SMOOTHAF_RECOVERY_FINE,
    SMOOTHAF_RECOVERY_RETURN,
    SMOOTHAF_RECOVERY_COMPLETE,
    SMOOTHAF_RECOVERY_ABORTED,
};

enum smoothaf_recovery_result
{
    SMOOTHAF_RECOVERY_NONE = 0,
    SMOOTHAF_RECOVERY_BEST_RECOVERED,
    SMOOTHAF_RECOVERY_BEST_NOT_RECOVERED,
    SMOOTHAF_RECOVERY_LIMIT,
    SMOOTHAF_RECOVERY_CANCELLED,
};

static inline const char *smoothaf_recovery_phase_name(int phase)
{
    switch (phase)
    {
        case SMOOTHAF_RECOVERY_COARSE: return "COARSE";
        case SMOOTHAF_RECOVERY_BRACKET: return "BRACKET";
        case SMOOTHAF_RECOVERY_FINE: return "FINE";
        case SMOOTHAF_RECOVERY_RETURN: return "RETURN";
        case SMOOTHAF_RECOVERY_COMPLETE: return "COMPLETE";
        case SMOOTHAF_RECOVERY_ABORTED: return "ABORTED";
        default: return "IDLE";
    }
}

static inline const char *smoothaf_recovery_result_name(int result)
{
    switch (result)
    {
        case SMOOTHAF_RECOVERY_BEST_RECOVERED: return "RECOVERED";
        case SMOOTHAF_RECOVERY_BEST_NOT_RECOVERED: return "NOT_RECOVERED";
        case SMOOTHAF_RECOVERY_LIMIT: return "LIMIT";
        case SMOOTHAF_RECOVERY_CANCELLED: return "CANCELLED";
        default: return "NONE";
    }
}

struct smoothaf_recovery
{
    int phase;
    int result;
    int initial_score;
    int best_score;
    int best_position;
    int position;
    int pending_position;
    int direction;
    int next_direction;
    int next_step;
    int target;
    int mode, budget, reversed, flat_count, reverse_after_return, return_step;
    int commands;
    int last_score;
    int last_score_position;
    int last_score_valid;
};

static inline void smoothaf_recovery_init(struct smoothaf_recovery *recovery)
{
    recovery->phase = SMOOTHAF_RECOVERY_IDLE;
    recovery->result = SMOOTHAF_RECOVERY_NONE;
    recovery->initial_score = 0;
    recovery->best_score = 0;
    recovery->best_position = 0;
    recovery->position = 0;
    recovery->pending_position = 0;
    recovery->direction = 1;
    recovery->next_direction = 1;
    recovery->next_step = SMOOTHAF_RECOVERY_COARSE_STEP;
    recovery->target = 0;
    recovery->mode = SMOOTHAF_FAR_FAST;
    recovery->budget = SMOOTHAF_RECOVERY_FAST_COMMANDS;
    recovery->reversed = recovery->flat_count = recovery->reverse_after_return = 0;
    recovery->return_step = 3;
    recovery->commands = 0;
    recovery->last_score = 0;
    recovery->last_score_position = 0;
    recovery->last_score_valid = 0;
}

static inline int smoothaf_recovery_should_start(int enabled, int score)
{
    return enabled && score >= 0 &&
           score < SMOOTHAF_RECOVERY_TRIGGER_SCORE;
}

/* Fast uses 3 then a reversible fine probe. Cinematic uses only 2.
 * Preserve old persisted OFF/ON values (0/1). */
static inline int smoothaf_far_normalize(int mode)
{
    return mode >= 0 && mode <= SMOOTHAF_FAR_CINEMATIC ? mode : SMOOTHAF_FAR_OFF;
}

static inline int smoothaf_far_effective(int mode, int floor, int ceiling)
{
    if (floor != 2) return SMOOTHAF_FAR_OFF;
    return mode == SMOOTHAF_FAR_FAST && ceiling == 3 ? mode :
           mode == SMOOTHAF_FAR_CINEMATIC && ceiling >= 2 ? mode : SMOOTHAF_FAR_OFF;
}

/* An unsuccessful local search alone does not establish severe defocus.
 * A reference is comparable only on its original ROI, metric and exposure. */
static inline int smoothaf_far_reason(int mode, int score, int ref, int valid_ref,
                                     int loss, int blurred, int retry, int uncertain)
{
    if (!mode || score < 0 || uncertain) return 0;
    if (valid_ref && ref > 0) {
        if ((int64_t)score*100 >= (int64_t)ref*(100-loss)) return 0;
        return (blurred || retry) && (int64_t)score*2 < ref ? 2 : 0;
    }
    return smoothaf_recovery_should_start(mode, score) ? 1 : 0;
}

static inline void smoothaf_recovery_begin_mode(struct smoothaf_recovery *r,
                                                int initial_score, int direction, int mode)
{
    smoothaf_recovery_init(r);
    r->mode = mode == SMOOTHAF_FAR_CINEMATIC ? mode : SMOOTHAF_FAR_FAST;
    r->budget = r->mode == SMOOTHAF_FAR_CINEMATIC ?
        SMOOTHAF_RECOVERY_MAX_COMMANDS : SMOOTHAF_RECOVERY_FAST_COMMANDS;
    r->return_step = r->mode == SMOOTHAF_FAR_CINEMATIC ? 2 : 3;
    r->phase = SMOOTHAF_RECOVERY_COARSE;
    r->initial_score = r->best_score = initial_score;
    r->direction = direction < 0 ? -1 : 1;
    r->target = r->direction * r->return_step;
}

static inline void smoothaf_recovery_begin(struct smoothaf_recovery *r,
                                           int initial_score, int direction)
{
    smoothaf_recovery_begin_mode(r, initial_score, direction, SMOOTHAF_FAR_FAST);
}

static inline int smoothaf_recovery_finish(struct smoothaf_recovery *r, int score)
{
    int db = smoothaf_deadband(r->best_score);
    r->phase = SMOOTHAF_RECOVERY_COMPLETE;
    r->result = r->best_score > r->initial_score + db &&
                r->position == r->best_position && score + db >= r->best_score
              ? SMOOTHAF_RECOVERY_BEST_RECOVERED : SMOOTHAF_RECOVERY_BEST_NOT_RECOVERED;
    return 0;
}

static inline int smoothaf_recovery_next(struct smoothaf_recovery *r, int *direction, int *step)
{
    int delta = r->target - r->position;
    if (r->phase == SMOOTHAF_RECOVERY_IDLE || r->phase == SMOOTHAF_RECOVERY_COMPLETE ||
        r->phase == SMOOTHAF_RECOVERY_ABORTED) return 0;
    int unit = r->phase == SMOOTHAF_RECOVERY_FINE ? 2 : r->return_step;
    if (!delta || smoothaf_abs(delta) % unit || r->commands >= r->budget) {
        r->phase = SMOOTHAF_RECOVERY_ABORTED;
        r->result = SMOOTHAF_RECOVERY_LIMIT;
        return 0;
    }
    r->next_step = unit;
    r->next_direction = delta < 0 ? -1 : 1;
    if (direction) *direction = r->next_direction;
    if (step) *step = unit;
    r->pending_position = r->position + r->next_direction * unit;
    r->commands++;
    return 1;
}

static inline void smoothaf_recovery_commit_move(struct smoothaf_recovery *r)
{
    r->position = r->pending_position;
}

static inline int smoothaf_recovery_refine(struct smoothaf_recovery *r, int score)
{
    /* The fine probe is relative to a confirmed coarse peak. Two commands
     * are reserved so even a worse probe can be undone without Step 1. */
    if (r->mode == SMOOTHAF_FAR_FAST && r->budget-r->commands >= 2 &&
        r->best_score > r->initial_score + smoothaf_deadband(r->initial_score) &&
        score + smoothaf_deadband(r->best_score) >= r->best_score) {
        r->phase = SMOOTHAF_RECOVERY_FINE;
        r->target = r->position + r->direction*2;
        return 1;
    }
    return smoothaf_recovery_finish(r, score);
}

static inline int smoothaf_recovery_on_score(struct smoothaf_recovery *r, int score)
{
    int db = smoothaf_deadband(r->best_score);
    int improved = score > r->best_score + db;
    r->last_score = score;
    r->last_score_position = r->position;
    r->last_score_valid = 1;
    if (r->phase == SMOOTHAF_RECOVERY_FINE) {
        if (improved) {
            r->best_score = score; r->best_position = r->position;
            return smoothaf_recovery_finish(r, score);
        }
        r->phase = SMOOTHAF_RECOVERY_RETURN;
        r->return_step = 2;
        r->target = r->best_position;
        return 1;
    }
    if (r->phase == SMOOTHAF_RECOVERY_RETURN || r->phase == SMOOTHAF_RECOVERY_BRACKET) {
        if (r->position != r->target) return 1;
        if (improved) { r->best_score=score; r->best_position=r->position; }
        if (r->reverse_after_return && r->commands+2 <= r->budget &&
            r->best_position == 0 && r->best_score <= r->initial_score + smoothaf_deadband(r->initial_score)) {
            r->reverse_after_return=0; r->reversed=1; r->flat_count=0;
            r->direction=-r->direction;
            r->phase=SMOOTHAF_RECOVERY_COARSE;
            r->target=r->position+r->direction*r->return_step;
            return 1;
        }
        if (r->return_step==2 || r->phase==SMOOTHAF_RECOVERY_BRACKET)
            return smoothaf_recovery_finish(r, score);
        return smoothaf_recovery_refine(r, score);
    }
    if (r->phase != SMOOTHAF_RECOVERY_COARSE) return 0;
    if (improved) {
        r->best_score=score; r->best_position=r->position; r->flat_count=0;
    } else r->flat_count++;
    int next=r->position+r->direction*r->return_step;
    int return_cost=smoothaf_abs(next-r->best_position)/r->return_step;
    /* Walk uphill instead of always sweeping both sides. In the flat,
     * severely blurred zone allow two Fast / three Cinematic probes.
     * Never consume the commands needed to return to the measured best. */
    int flat_limit=r->mode==SMOOTHAF_FAR_CINEMATIC ? 3 : 2;
    if ((improved || (r->best_position==0 && score+db>=r->best_score &&
                      r->flat_count<flat_limit)) &&
        r->commands+1+return_cost <= r->budget) {
        r->target=next;
        return 1;
    }
    r->reverse_after_return=!r->reversed && r->best_position==0;
    if (r->position==r->best_position) {
        /* Still climbing when the budget runs out: do not claim a peak.
         * Retain the best current position and let normal AF reassess. */
        if (improved && r->commands+1+return_cost>r->budget) {
            r->phase=SMOOTHAF_RECOVERY_COMPLETE;
            r->result=SMOOTHAF_RECOVERY_LIMIT;
            return 0;
        }
        return smoothaf_recovery_refine(r, score);
    }
    r->phase=r->reverse_after_return ? SMOOTHAF_RECOVERY_BRACKET : SMOOTHAF_RECOVERY_RETURN;
    r->target=r->best_position;
    return 1;
}

static inline void smoothaf_recovery_cancel(struct smoothaf_recovery *recovery)
{
    recovery->phase = SMOOTHAF_RECOVERY_ABORTED;
    recovery->result = SMOOTHAF_RECOVERY_CANCELLED;
}

#endif
