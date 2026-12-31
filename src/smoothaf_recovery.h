#ifndef SMOOTHAF_RECOVERY_H
#define SMOOTHAF_RECOVERY_H

#include "smoothaf_core.h"

/* Experimental, bounded far-focus acquisition.  This is deliberately a
 * camera-independent state machine: the camera adapter only owns the actual
 * lens command and image sample.  It never sweeps without a command budget. */
#define SMOOTHAF_RECOVERY_COARSE_STEP 3
#define SMOOTHAF_RECOVERY_FINE_STEP   2
#define SMOOTHAF_RECOVERY_MIN_COMMANDS 4
#define SMOOTHAF_RECOVERY_FAST_COMMANDS 8
#define SMOOTHAF_RECOVERY_CINEMATIC_COMMANDS 16
#define SMOOTHAF_RECOVERY_MAX_COMMANDS 24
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
    int peak_pct, overshoot_score, reapproached, reapproach_prev;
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
    recovery->peak_pct = recovery->overshoot_score = 0;
    recovery->reapproached = recovery->reapproach_prev = 0;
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
static inline int smoothaf_far_reason_for(int mode, int score, int ref, int valid_ref,
                                          int loss, int blurred, int streak,
                                          int flat_trigger, int uncertain)
{
    int flat_ready = flat_trigger > 0 && streak >= flat_trigger;
    if (!mode || score < 0 || uncertain) return 0;
    if (valid_ref && ref > 0) {
        if ((int64_t)score*100 >= (int64_t)ref*(100-loss)) return 0;
        if ((blurred || streak > 0) && (int64_t)score*2 < ref) return 2;
        return blurred && flat_ready ? 2 : 0;
    }
    if (smoothaf_recovery_should_start(mode, score)) return 1;
    return flat_ready ? 1 : 0;
}

static inline int smoothaf_far_reason(int mode, int score, int ref, int valid_ref,
                                     int loss, int blurred, int retry, int uncertain)
{
    return smoothaf_far_reason_for(mode, score, ref, valid_ref, loss,
                                 blurred, retry ? 1 : 0, 0, uncertain);
}

static inline int smoothaf_recovery_clamp_budget(int budget, int mode)
{
    if (budget <= 0)
        return mode == SMOOTHAF_FAR_CINEMATIC
             ? SMOOTHAF_RECOVERY_CINEMATIC_COMMANDS
             : SMOOTHAF_RECOVERY_FAST_COMMANDS;
    if (budget < SMOOTHAF_RECOVERY_MIN_COMMANDS) return SMOOTHAF_RECOVERY_MIN_COMMANDS;
    if (budget > SMOOTHAF_RECOVERY_MAX_COMMANDS) return SMOOTHAF_RECOVERY_MAX_COMMANDS;
    return budget;
}

static inline void smoothaf_recovery_begin_mode(struct smoothaf_recovery *r,
                                                int initial_score, int direction, int mode)
{
    smoothaf_recovery_init(r);
    r->mode = mode == SMOOTHAF_FAR_CINEMATIC ? mode : SMOOTHAF_FAR_FAST;
    r->budget = smoothaf_recovery_clamp_budget(0, r->mode);
    r->return_step = r->mode == SMOOTHAF_FAR_CINEMATIC ? 2 : 3;
    r->phase = SMOOTHAF_RECOVERY_COARSE;
    r->initial_score = r->best_score = initial_score;
    r->direction = direction < 0 ? -1 : 1;
    r->target = r->direction * r->return_step;
}

static inline void smoothaf_recovery_begin_custom(struct smoothaf_recovery *r,
                                                  int initial_score, int direction,
                                                  int mode, int budget)
{
    smoothaf_recovery_begin_mode(r, initial_score, direction, mode);
    r->budget = smoothaf_recovery_clamp_budget(budget, r->mode);
}

static inline void smoothaf_recovery_begin(struct smoothaf_recovery *r,
                                           int initial_score, int direction)
{
    smoothaf_recovery_begin_mode(r, initial_score, direction, SMOOTHAF_FAR_FAST);
}

static inline int smoothaf_recovery_peak_band(const struct smoothaf_recovery *r)
{
    int db = smoothaf_deadband(r->best_score);
    if (r->peak_pct <= 0) return db;
    int pct = (int)((int64_t)r->best_score * r->peak_pct / 100);
    return pct > db ? pct : db;
}

static inline void smoothaf_recovery_set_peak_pct(struct smoothaf_recovery *r,
                                                  int peak_pct)
{
    r->peak_pct = (peak_pct >= 1 && peak_pct <= 15) ? peak_pct : 0;
}

static inline int smoothaf_recovery_finish(struct smoothaf_recovery *r, int score)
{
    int db_init = smoothaf_deadband(r->initial_score);
    int band = smoothaf_recovery_peak_band(r);
    r->phase = SMOOTHAF_RECOVERY_COMPLETE;
    r->result = r->best_score > r->initial_score + db_init &&
                r->position == r->best_position && score + band >= r->best_score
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
    int db_init = smoothaf_deadband(r->initial_score);
    int band = smoothaf_recovery_peak_band(r);
    int improved = score > r->best_score + db;
    r->last_score = score;
    r->last_score_position = r->position;
    r->last_score_valid = 1;
    if (r->phase == SMOOTHAF_RECOVERY_FINE) {
        if (improved) {
            r->best_score = score; r->best_position = r->position;
            return smoothaf_recovery_finish(r, score);
        }
        r->overshoot_score = score;
        r->phase = SMOOTHAF_RECOVERY_RETURN;
        r->return_step = 2;
        r->target = r->best_position;
        return 1;
    }
    if (r->phase == SMOOTHAF_RECOVERY_RETURN || r->phase == SMOOTHAF_RECOVERY_BRACKET) {
        if (r->position != r->target) return 1;
        if (r->phase == SMOOTHAF_RECOVERY_BRACKET &&
            score > r->initial_score + db_init && r->commands + 2 <= r->budget) {
            if (improved) { r->best_score = score; r->best_position = r->position; }
            r->reverse_after_return = 0; r->reversed = 1; r->flat_count = 0;
            r->direction = -r->direction;
            r->phase = SMOOTHAF_RECOVERY_COARSE;
            r->target = r->position + r->direction * r->return_step;
            return 1;
        }
        if (improved) { r->best_score=score; r->best_position=r->position; }
        if (r->reverse_after_return && r->commands+2 <= r->budget &&
            r->best_position == 0 && r->best_score <= r->initial_score + db_init) {
            r->reverse_after_return=0; r->reversed=1; r->flat_count=0;
            r->direction=-r->direction;
            r->phase=SMOOTHAF_RECOVERY_COARSE;
            r->target=r->position+r->direction*r->return_step;
            return 1;
        }
        if (r->phase == SMOOTHAF_RECOVERY_RETURN && !r->reapproached &&
            r->best_score > r->initial_score + db_init &&
            score + band < r->best_score && score < r->overshoot_score &&
            r->commands + 1 <= r->budget) {
            r->reapproached = 1;
            r->reapproach_prev = score;
            r->flat_count = 0;
            r->return_step = 2;
            r->phase = SMOOTHAF_RECOVERY_COARSE;
            r->target = r->position + r->direction * 2;
            return 1;
        }
        if (r->return_step==2 || r->phase==SMOOTHAF_RECOVERY_BRACKET)
            return smoothaf_recovery_finish(r, score);
        return smoothaf_recovery_refine(r, score);
    }
    if (r->phase != SMOOTHAF_RECOVERY_COARSE) return 0;
    if (r->reapproached) {
        if (score > r->best_score) r->best_score = score;
        if (score >= r->reapproach_prev) r->best_position = r->position;
        band = smoothaf_recovery_peak_band(r);
        if (score + band >= r->best_score) {
            r->best_position = r->position;
            return smoothaf_recovery_finish(r, score);
        }
        if (score > r->reapproach_prev + smoothaf_deadband(r->reapproach_prev) &&
            r->commands + 1 <= r->budget) {
            r->reapproach_prev = score;
            r->target = r->position + r->direction * r->return_step;
            return 1;
        }
        return smoothaf_recovery_finish(r, score);
    }
    if (improved) {
        r->best_score=score; r->best_position=r->position; r->flat_count=0;
    } else r->flat_count++;
    int next=r->position+r->direction*r->return_step;
    int return_cost=smoothaf_abs(next-r->best_position)/r->return_step;
    /* Walk uphill instead of always sweeping both sides. In the flat,
     * severely blurred zone allow two Fast / three Cinematic probes.
     * Never consume the commands needed to return to the measured best. */
    int flat_limit=r->mode==SMOOTHAF_FAR_CINEMATIC ? (r->budget>=16 ? 4 : 3) : 2;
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
    if (r->peak_pct > 0 && r->best_score > r->initial_score + db_init &&
        score + band >= r->best_score) {
        r->best_position = r->position;
        return smoothaf_recovery_finish(r, score);
    }
    r->overshoot_score = score;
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
