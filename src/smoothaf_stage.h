#ifndef SMOOTHAF_STAGE_H
#define SMOOTHAF_STAGE_H

/* Hardware-independent stage vocabulary shared by the production episode
 * adapter and host tests.  The current Legacy lens adapter accepts physical
 * steps 1..3.  Larger travel is represented by repeated accepted commands,
 * never by passing a fictitious stepsize to lens_focus(). */
#define SMOOTHAF_STAGE_DRIVER_MAX_STEP 3
#define SMOOTHAF_STAGE_LEGACY_EXTREME_CANDIDATE 5
/* Source compatibility for host fixtures written during O7D migration.  This
 * is a persisted legacy candidate, never a physical stepsize. */
#define SMOOTHAF_STAGE_EXTREME_CANDIDATE SMOOTHAF_STAGE_LEGACY_EXTREME_CANDIDATE
#define SMOOTHAF_STAGE_MEDIUM_CANDIDATE 3
#define SMOOTHAF_STAGE_FINE_CANDIDATE 2
#define SMOOTHAF_STAGE_EXTREME_TRAVEL_DEFAULT 5
#define SMOOTHAF_STAGE_EXTREME_TRAVEL_MAX 5
#define SMOOTHAF_STAGE_EXTREME_TRAVEL_LEGACY 3

#define SMOOTHAF_STAGE_EXTREME 0
#define SMOOTHAF_STAGE_MEDIUM  1
#define SMOOTHAF_STAGE_FINE    2
#define SMOOTHAF_STAGE_HOLD    3
#define SMOOTHAF_STAGE_REACQUIRE 4

static inline const char *smoothaf_stage_name(int stage)
{
    switch (stage)
    {
        case SMOOTHAF_STAGE_EXTREME: return "EXTREME";
        case SMOOTHAF_STAGE_MEDIUM: return "MEDIUM";
        case SMOOTHAF_STAGE_FINE: return "FINE";
        case SMOOTHAF_STAGE_HOLD: return "HOLD";
        case SMOOTHAF_STAGE_REACQUIRE: return "REACQUIRE";
        default: return "UNKNOWN";
    }
}

/* Adaptive Stages convergence lifecycle.  This is deliberately separate from
 * the movement stage above: CANDIDATE/HOLD are decisions about evidence, not
 * physical steps, and therefore cannot accidentally reach lens_focus(). */
#define SMOOTHAF_ADAPTIVE_SEARCHING  0
#define SMOOTHAF_ADAPTIVE_CANDIDATE  1
#define SMOOTHAF_ADAPTIVE_CONVERGED  2
#define SMOOTHAF_ADAPTIVE_REACQUIRE  3

#define SMOOTHAF_ADAPTIVE_CONFIRMATIONS_REQUIRED 2
#define SMOOTHAF_ADAPTIVE_LOSS_OBSERVATIONS_REQUIRED 2

/* Classic AF uses the Current Vlog controller without Adaptive Stages.  Its
 * lifecycle is separate from adaptive_lifecycle so Classic retains its
 * historical step/budget semantics while gaining passive HOLD. */
#define SMOOTHAF_CLASSIC_HOLD_SEARCHING  0
#define SMOOTHAF_CLASSIC_HOLD_CANDIDATE  1
#define SMOOTHAF_CLASSIC_HOLD_CONVERGED  2
#define SMOOTHAF_CLASSIC_HOLD_REACQUIRE  3
#define SMOOTHAF_CLASSIC_HOLD_CONFIRMATIONS_REQUIRED 2
#define SMOOTHAF_CLASSIC_HOLD_LOSS_OBSERVATIONS_REQUIRED 2

/* Adaptive Stages owns an independent integer budget.  The persisted key was
 * already a value (8 or 16), rather than a choice index, so those historical
 * values remain unchanged while the menu now exposes the complete range. */
#define SMOOTHAF_STAGE_BUDGET_MIN 1
#define SMOOTHAF_STAGE_BUDGET_DEFAULT 8
#define SMOOTHAF_STAGE_BUDGET_EXTENDED 16
#define SMOOTHAF_STAGE_BUDGET_MAX SMOOTHAF_STAGE_BUDGET_EXTENDED

static inline int smoothaf_stage_effective_budget(int requested)
{
    return requested >= SMOOTHAF_STAGE_BUDGET_MIN &&
           requested <= SMOOTHAF_STAGE_BUDGET_MAX
         ? requested : SMOOTHAF_STAGE_BUDGET_DEFAULT;
}

static inline int smoothaf_stage_step_valid(int step)
{
    return step >= 1 && step <= SMOOTHAF_STAGE_DRIVER_MAX_STEP;
}

static inline int smoothaf_stage_effective_step(int requested, int legacy)
{
    return smoothaf_stage_step_valid(requested)
         ? requested
         : (smoothaf_stage_step_valid(legacy) ? legacy
                                              : SMOOTHAF_STAGE_MEDIUM_CANDIDATE);
}

static inline int smoothaf_stage_configured_step(int stage, int extreme,
                                                 int medium, int fine,
                                                 int legacy)
{
    switch (stage)
    {
        case SMOOTHAF_STAGE_EXTREME:
            return smoothaf_stage_effective_step(extreme, legacy);
        case SMOOTHAF_STAGE_MEDIUM:
            return smoothaf_stage_effective_step(medium, legacy);
        case SMOOTHAF_STAGE_FINE:
            return smoothaf_stage_effective_step(fine, legacy);
        default:
            return 0; /* HOLD and REACQUIRE do not issue a step. */
    }
}

/* A deliberately host-only decision seam.  `trend` is the recent score delta,
 * not an inferred optical distance.  HOLD is passive and REACQUIRE requests a
 * fresh measurement/reference decision; neither decision issues a lens call. */
struct smoothaf_stage_observation
{
    int trend;
    int confidence;
    int movement_count;
    int score_stable;
    int blur_confirmed;
};

/* The original host seam remains intentionally conservative.  Production
 * adaptive selection uses the richer history below: a score is never treated
 * as an optical-distance estimate, and a negative response is handled as an
 * overshoot candidate only when the sample is still usable. */
struct smoothaf_stage_history
{
    int trend;
    int previous_trend;
    int confidence;
    int texture_valid;
    int movement_count;
    int blur_confirmed;
    int overshoot;
    int extreme_travel_remaining;
    int previous_stage;
};

/* One adaptive command may request only one legal physical step.  A larger
 * extreme travel is therefore a bounded sequence of feedback-controlled
 * chunks, not a larger stepsize passed to lens_focus(). */
struct smoothaf_stage_travel
{
    int remaining;
    int pending;
};

static inline int smoothaf_stage_effective_extreme_travel(int requested,
                                                           int legacy)
{
    if (requested >= 1 && requested <= SMOOTHAF_STAGE_EXTREME_TRAVEL_MAX)
        return requested;
    return smoothaf_stage_step_valid(legacy) ? legacy
                                             : SMOOTHAF_STAGE_EXTREME_TRAVEL_LEGACY;
}

static inline void smoothaf_stage_travel_begin(
    struct smoothaf_stage_travel *travel, int requested, int legacy)
{
    if (!travel) return;
    travel->remaining = smoothaf_stage_effective_extreme_travel(requested,
                                                                 legacy);
    travel->pending = 0;
}

static inline int smoothaf_stage_travel_next(
    struct smoothaf_stage_travel *travel, int *step)
{
    int chunk;
    if (!travel || travel->pending || travel->remaining <= 0) return 0;
    chunk = travel->remaining > SMOOTHAF_STAGE_DRIVER_MAX_STEP
          ? SMOOTHAF_STAGE_DRIVER_MAX_STEP : travel->remaining;
    /* Avoid an ineffective single-step tail on the 600D. Each chunk
     * still requires independent authorization and a fresh observation. */
    if (travel->remaining == 4) chunk = 2;
    travel->pending = chunk;
    if (step) *step = chunk;
    return 1;
}

static inline void smoothaf_stage_travel_commit(
    struct smoothaf_stage_travel *travel)
{
    if (!travel || travel->pending <= 0) return;
    travel->remaining -= travel->pending;
    travel->pending = 0;
}

static inline void smoothaf_stage_travel_rollback(
    struct smoothaf_stage_travel *travel)
{
    if (travel) travel->pending = 0;
}

static inline void smoothaf_stage_travel_abort(
    struct smoothaf_stage_travel *travel)
{
    if (!travel) return;
    travel->remaining = 0;
    travel->pending = 0;
}

static inline int smoothaf_stage_select(
    const struct smoothaf_stage_observation *observation)
{
    if (!observation || !observation->confidence)
        return SMOOTHAF_STAGE_REACQUIRE;
    if (observation->score_stable && !observation->blur_confirmed)
        return SMOOTHAF_STAGE_HOLD;
    if (observation->trend < 0)
        return SMOOTHAF_STAGE_REACQUIRE;
    if (observation->movement_count <= 0)
        return SMOOTHAF_STAGE_EXTREME;
    if (observation->movement_count < 3)
        return SMOOTHAF_STAGE_MEDIUM;
    return SMOOTHAF_STAGE_FINE;
}

static inline int smoothaf_stage_select_adaptive(
    const struct smoothaf_stage_history *history)
{
    if (!history || !history->confidence || !history->texture_valid)
        return SMOOTHAF_STAGE_REACQUIRE;
    if (history->movement_count > 0 &&
        (history->overshoot || history->trend < 0))
        return SMOOTHAF_STAGE_FINE;
    if (history->movement_count <= 0 ||
        (history->extreme_travel_remaining > 0 && history->trend >= 0))
        return history->blur_confirmed ? SMOOTHAF_STAGE_EXTREME
                                       : SMOOTHAF_STAGE_HOLD;
    /* A usable negative response is evidence of crossing the local peak, not
     * evidence of absolute defocus.  The controller has already retained the
     * useful direction history, so refine with the smallest configured move. */
    if (history->movement_count < 3)
        return SMOOTHAF_STAGE_MEDIUM;
    return SMOOTHAF_STAGE_FINE;
}

#endif
