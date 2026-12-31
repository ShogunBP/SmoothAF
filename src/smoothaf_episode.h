#ifndef SMOOTHAF_EPISODE_H
#define SMOOTHAF_EPISODE_H

#include "smoothaf_monitor.h"

/* Hardware-independent monitor/controller adapter.  The production task owns
 * timing, gates, lens_focus(), measurements and telemetry; this seam owns the
 * controller transition ordering and its accepted/failed-command bookkeeping.
 * Host tests use the same functions instead of reproducing the adapter. */

static inline void smoothaf_episode_configure_adaptive(
    struct smoothaf_vlog_af *af, int enabled, int confidence,
    int texture_valid, int blur_confirmed, int extreme_step,
    int medium_step, int fine_step, int legacy_step, int command_budget)
{
    /* Stage selection is a Current Vlog feature.  Do not silently change
     * Legacy HC, Adaptive HC, or Normal AF budgets when the menu is enabled;
     * those controllers reserve their own command/position state. */
    af->adaptive_enabled = enabled &&
        af->algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG ? 1 : 0;
    af->classic_hold_enabled = !af->adaptive_enabled &&
        af->algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG ? 1 : 0;
    af->adaptive_confidence = confidence ? 1 : 0;
    af->adaptive_texture_valid = texture_valid ? 1 : 0;
    af->adaptive_blur_confirmed = blur_confirmed ? 1 : 0;
    af->adaptive_requested_initial_step = extreme_step;
    af->adaptive_requested_medium_step = medium_step;
    af->adaptive_requested_fine_step = fine_step;
    af->episode_step = smoothaf_stage_effective_step(
        legacy_step, SMOOTHAF_STAGE_MEDIUM_CANDIDATE);
    /* Extreme travel is logical distance; its physical chunks remain legal
     * step 1..3.  Medium/Fine retain their independent physical settings.
     * Vlog Step is not an Adaptive Stages fallback when the feature is ON. */
    af->adaptive_initial_step = smoothaf_stage_effective_step(
        SMOOTHAF_STAGE_MEDIUM_CANDIDATE, SMOOTHAF_STAGE_MEDIUM_CANDIDATE);
    af->adaptive_medium_step = smoothaf_stage_effective_step(
        medium_step, SMOOTHAF_STAGE_MEDIUM_CANDIDATE);
    af->adaptive_fine_step = smoothaf_stage_effective_step(
        fine_step, SMOOTHAF_STAGE_FINE_CANDIDATE);
    /* This is the episode-boundary latch.  Never read the menu variable from
     * the command path: a menu edit must affect only the next episode. */
    af->adaptive_budget_configured = command_budget;
    af->adaptive_budget_snapshot = smoothaf_stage_effective_budget(command_budget);
    af->adaptive_extreme_budget = af->adaptive_budget_snapshot;
    af->adaptive_command_budget = af->adaptive_budget_snapshot;
    af->adaptive_stage = SMOOTHAF_STAGE_REACQUIRE;
    af->adaptive_previous_stage = SMOOTHAF_STAGE_REACQUIRE;
    af->adaptive_trend = 0;
    af->adaptive_previous_trend = 0;
    af->adaptive_overshoot = 0;
    af->adaptive_movements = 0;
    af->adaptive_lifecycle = SMOOTHAF_ADAPTIVE_SEARCHING;
    af->adaptive_confirmations = 0;
    af->adaptive_loss_observations = 0;
    af->adaptive_candidate_score = 0;
    af->adaptive_candidate_position = 0;
    af->adaptive_candidate_trend = 0;
    af->adaptive_candidate_stable = 0;
    af->adaptive_candidate_texture = 0;
    af->adaptive_candidate_confidence = 0;
    af->adaptive_reacquire_reason = 0;
    af->adaptive_extreme_travel = smoothaf_stage_effective_extreme_travel(
        extreme_step, SMOOTHAF_STAGE_MEDIUM_CANDIDATE);
    af->adaptive_requested_extreme_travel = extreme_step;
    smoothaf_stage_travel_begin(&af->adaptive_travel,
                                af->adaptive_extreme_travel, legacy_step);
}

static inline void smoothaf_episode_mark_adaptive_blur(
    struct smoothaf_vlog_af *af, int confidence)
{
    if (!af->adaptive_enabled) return;
    af->adaptive_blur_confirmed = 1;
    af->adaptive_confidence = confidence ? 1 : 0;
    af->adaptive_texture_valid = confidence ? 1 : 0;
}

static inline int smoothaf_episode_adaptive_stage(
    const struct smoothaf_vlog_af *af)
{
    struct smoothaf_stage_history history;
    history.trend = af->adaptive_trend;
    history.previous_trend = af->adaptive_previous_trend;
    history.confidence = af->adaptive_confidence;
    history.texture_valid = af->adaptive_texture_valid;
    history.movement_count = af->adaptive_movements;
    history.blur_confirmed = af->adaptive_blur_confirmed;
    history.overshoot = af->adaptive_overshoot;
    history.extreme_travel_remaining = af->adaptive_travel.remaining;
    history.previous_stage = af->adaptive_previous_stage;
    return smoothaf_stage_select_adaptive(&history);
}

static inline void smoothaf_episode_controller_init(
    struct smoothaf_vlog_af *af, int step)
{
    struct smoothaf_adaptive_policy policy;
    int algorithm = af->algorithm;
    if (af->controller_initialized) return;
    af->controller_initialized = 1;
    af->controller_step = step;
    af->episode_step = step;
    af->command_step = step;
    if (algorithm == SMOOTHAF_ALGORITHM_LEGACY_HC)
    {
        smoothaf_hc_init(&af->legacy_controller, af->initial_score,
                         af->direction);
        if (af->continuous_armed) af->legacy_controller.peak_pct = af->peak_pct;
        /* Reserve the first movement during initialization, matching the
         * controller's later on-score reservations. */
        af->controller_pending =
            smoothaf_hc_next_move(&af->legacy_controller) == SMOOTHAF_HC_MOVE;
    }
    else if (algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC)
    {
        smoothaf_adaptive_policy_default(&policy);
        policy.continuous = af->mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS;
        policy.peak_pct = af->peak_pct;
        policy.min_step = policy.continuous && step == 3 && af->step_floor != 3 ? 2 : step;
        policy.initial_step = step;
        policy.max_step = step;
        policy.max_commands = (int)smoothaf_vlog_af_algorithm_command_limit(af);
        smoothaf_adaptive_hc_init(&af->adaptive_controller, &policy,
                                  af->initial_score, af->direction);
        af->controller_action = smoothaf_adaptive_hc_begin(
            &af->adaptive_controller);
    }
    else if (algorithm == SMOOTHAF_ALGORITHM_NORMAL_AF)
    {
        smoothaf_normal_af_init(&af->normal_controller, af->initial_score,
                                af->direction, step);
        if (af->continuous_armed) af->normal_controller.peak_pct = af->peak_pct;
        af->controller_action = smoothaf_normal_af_begin(
            &af->normal_controller);
    }
}

static inline void smoothaf_episode_commit_move(
    struct smoothaf_vlog_af *af, int direction, int step, uint32_t now)
{
    af->direction = direction;
    af->command_step = step;
    if (af->adaptive_enabled && af->adaptive_stage == SMOOTHAF_STAGE_EXTREME)
        smoothaf_stage_travel_commit(&af->adaptive_travel);
    if (af->auto_probe_enabled && !af->auto_probe_done)
        smoothaf_vlog_af_auto_commit_move(af);
    smoothaf_vlog_af_record_command(af, now);
    af->current_position += direction * step;
}

static inline void smoothaf_episode_finish_auto_probe(
    struct smoothaf_vlog_af *af)
{
    /* AUTO is directional acquisition evidence, not algorithm evidence.  The
     * probe returns to the origin; make that restored sample the controller's
     * baseline before the selected algorithm is initialized. */
    af->best = af->initial_score;
    af->previous_score = af->initial_score;
    af->post_move_score = af->initial_score;
    af->score_delta = 0;
    af->best_position = af->current_position;
}

static inline int smoothaf_episode_on_auto_score(
    struct smoothaf_vlog_af *af, int score)
{
    int phase = af->auto_probe_phase;
    int result = smoothaf_vlog_af_auto_on_score(af, score);
    /* The first useful probe is already on the uphill path. Seed the HC
     * from its actual episode coordinate, without replaying the move or
     * charging it to both budgets. On a flat pair, extend the second side. */
    if (af->continuous_armed && af->adaptive_enabled && af->auto_probe_lighting_valid &&
        (phase == SMOOTHAF_VLOG_AUTO_FIRST_MOVE ||
         phase == SMOOTHAF_VLOG_AUTO_OPPOSITE_MOVE) &&
        score > af->initial_score + smoothaf_auto_deadband(af->initial_score))
    {
        /* Smart AF already has a useful direction and a measured best.
         * Continue from here instead of replaying the same probe. */
        af->auto_probe_phase = SMOOTHAF_VLOG_AUTO_DONE;
        af->auto_probe_done = 1;
        af->auto_probe_selected_direction = af->direction;
        af->auto_probe_result = phase == SMOOTHAF_VLOG_AUTO_FIRST_MOVE
            ? SMOOTHAF_AUTO_FIRST_IMPROVED : SMOOTHAF_AUTO_OPPOSITE_IMPROVED;
        af->adaptive_trend = score - af->initial_score;
        af->adaptive_movements = 1;
        return 0;
    }
    if (af->fast_tracking && af->algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC &&
        af->auto_probe_lighting_valid &&
        (phase == SMOOTHAF_VLOG_AUTO_FIRST_MOVE ||
         phase == SMOOTHAF_VLOG_AUTO_OPPOSITE_MOVE))
    {
        int db = smoothaf_deadband(af->initial_score);
        int uphill = score > af->initial_score + db;
        int flat_pair = phase == SMOOTHAF_VLOG_AUTO_OPPOSITE_MOVE &&
                        smoothaf_abs(af->auto_probe_first_delta) <= db &&
                        smoothaf_abs(af->auto_probe_opposite_delta) <= db &&
                        smoothaf_vlog_af_algorithm_command_limit(af) >= 5;
        if (uphill || flat_pair)
        {
            struct smoothaf_adaptive_hc *hc = &af->adaptive_controller;
            af->auto_probe_phase = SMOOTHAF_VLOG_AUTO_DONE;
            af->auto_probe_done = 1;
            af->auto_probe_selected_direction = uphill ? af->direction : 0;
            af->auto_probe_result = !uphill ? SMOOTHAF_AUTO_UNCERTAIN :
                (phase == SMOOTHAF_VLOG_AUTO_FIRST_MOVE ?
                 SMOOTHAF_AUTO_FIRST_IMPROVED : SMOOTHAF_AUTO_OPPOSITE_IMPROVED);
            smoothaf_episode_controller_init(af, af->command_step);
            hc->pos = af->current_position;
            /* The controller includes the seed in its excursion length.
             * Public algorithm_commands still counts only subsequent moves. */
            hc->commands = 1;
            hc->policy.max_commands++;
            af->controller_action = smoothaf_adaptive_hc_on_score(hc, score);
            return 0;
        }
    }
    if (af->auto_probe_done)
    {
        af->initial_score = score;
        smoothaf_episode_finish_auto_probe(af);
        /* AUTO establishes direction only.  Do not let its four probe
         * measurements consume the adaptive EXTREME/MEDIUM/FINE history. */
        af->adaptive_movements = 0;
        af->adaptive_trend = 0;
        af->adaptive_previous_trend = 0;
        af->adaptive_overshoot = 0;
    }
    return result;
}

static inline void smoothaf_episode_begin_recovery(
    struct smoothaf_vlog_af *af, int initial_score, int direction)
{
    af->recovery_origin_position = af->current_position;
    smoothaf_recovery_begin_custom(&af->recovery, initial_score, direction,
                                   af->far_enabled, af->far_budget);
    smoothaf_recovery_set_peak_pct(&af->recovery, af->peak_pct);
}

static inline void smoothaf_episode_commit_recovery_move(
    struct smoothaf_vlog_af *af, int direction, int step, uint32_t now)
{
    smoothaf_recovery_commit_move(&af->recovery);
    af->direction = direction;
    af->command_step = step;
    smoothaf_vlog_af_record_command(af, now);
    af->current_position = af->recovery_origin_position +
                           af->recovery.position;
}

static inline void smoothaf_episode_rollback_move(
    struct smoothaf_vlog_af *af, int direction, int step)
{
    int algorithm = af->algorithm;
    if (af->adaptive_enabled && af->adaptive_stage == SMOOTHAF_STAGE_EXTREME)
        smoothaf_stage_travel_rollback(&af->adaptive_travel);
    if (af->auto_probe_enabled && !af->auto_probe_done) return;
    if (algorithm == SMOOTHAF_ALGORITHM_LEGACY_HC)
    {
        /* Legacy HC reserves the next move before lens_focus().  Undo only
         * that reservation; the caller has not committed a physical command. */
        if (af->legacy_controller.commands > 0)
        {
            af->legacy_controller.commands--;
            af->legacy_controller.pos -= af->legacy_controller.dir;
        }
        af->controller_pending = 1;
    }
    else if (algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC)
    {
        if (af->adaptive_controller.commands > 0)
            af->adaptive_controller.commands--;
        af->adaptive_controller.pos -= direction * step;
        af->adaptive_controller.pending = 1;
    }
    else if (algorithm == SMOOTHAF_ALGORITHM_NORMAL_AF)
    {
        if (af->normal_controller.commands > 0)
            af->normal_controller.commands--;
        if (af->normal_controller.phase == SMOOTHAF_NORMAL_PHASE_ACQUISITION)
        {
            if (af->normal_controller.acquisition_commands > 0)
                af->normal_controller.acquisition_commands--;
        }
        else if (af->normal_controller.refinement_commands > 0)
            af->normal_controller.refinement_commands--;
        af->normal_controller.pos -= direction * step;
        af->normal_controller.pending = 1;
    }
}

static inline void smoothaf_episode_rollback_recovery(
    struct smoothaf_vlog_af *af)
{
    if (af->recovery.commands > 0) af->recovery.commands--;
    af->recovery.pending_position = af->recovery.position;
}

static inline int smoothaf_episode_next_command(
    struct smoothaf_vlog_af *af, int direction_setting, int probe_step,
    int controller_step, int *direction, int *step)
{
    int algorithm = af->algorithm;
    int adaptive_step;
    int effective_controller_step = af->adaptive_enabled &&
                                    smoothaf_stage_step_valid(af->episode_step)
                                  ? af->episode_step : controller_step;
    /* Candidate confirmation and confirmed HOLD are stationary observations.
     * Keep this before stage selection so a passive lifecycle cannot be turned
     * into a movement by a stale trend or texture flag. */
    if (af->adaptive_enabled &&
        af->algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG &&
        (af->adaptive_lifecycle == SMOOTHAF_ADAPTIVE_CANDIDATE ||
         af->adaptive_lifecycle == SMOOTHAF_ADAPTIVE_CONVERGED ||
          af->adaptive_lifecycle == SMOOTHAF_ADAPTIVE_REACQUIRE))
        return 2;
    if (smoothaf_vlog_af_classic_hold_active(af) &&
        (af->classic_hold_lifecycle == SMOOTHAF_CLASSIC_HOLD_CANDIDATE ||
         af->classic_hold_lifecycle == SMOOTHAF_CLASSIC_HOLD_CONVERGED ||
         af->classic_hold_lifecycle == SMOOTHAF_CLASSIC_HOLD_REACQUIRE))
        return 2;
    /* AUTO and recovery remain separate physical paths. */
    if (af->adaptive_enabled && af->algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG &&
        (af->auto_probe_done || !af->auto_probe_enabled))
    {
        af->adaptive_previous_stage = af->adaptive_stage;
        af->adaptive_stage = smoothaf_episode_adaptive_stage(af);
        if (af->adaptive_previous_stage == SMOOTHAF_STAGE_EXTREME &&
            af->adaptive_stage != SMOOTHAF_STAGE_EXTREME)
            smoothaf_stage_travel_abort(&af->adaptive_travel);
        adaptive_step = smoothaf_stage_configured_step(
            af->adaptive_stage, af->adaptive_initial_step,
            af->adaptive_medium_step, af->adaptive_fine_step,
            effective_controller_step);
        /* Undo an overshoot with the actual outgoing step, not an
         * unrelated fine-step setting. Verify optically after the return. */
        if (af->continuous_armed && af->adaptive_overshoot &&
            af->best_position - af->current_position == af->direction * af->command_step &&
            smoothaf_stage_step_valid(af->command_step))
            adaptive_step = af->command_step;
        else if (af->reapproach_active)
            adaptive_step = af->adaptive_fine_step;
        if (adaptive_step > 0)
        {
            if (af->adaptive_stage == SMOOTHAF_STAGE_EXTREME &&
                af->adaptive_travel.remaining > 0)
            {
                if (!smoothaf_stage_travel_next(&af->adaptive_travel,
                                                &adaptive_step))
                    return 2;
            }
            if (direction) *direction = af->direction;
            if (step) *step = adaptive_step;
            return 1;
        }
        /* HOLD is passive until a future monitor-side observation exists. A
         * low-confidence REACQUIRE is also passive; usable evidence reopens
         * SEARCHING and permits the normal bounded refinement path. */
        return 2;
    }
    if (!af->auto_probe_done &&
        smoothaf_vlog_af_auto_needs_move(af, direction_setting, probe_step,
                                         direction, step))
        return 1;
    smoothaf_episode_controller_init(af, effective_controller_step);
    if (algorithm == SMOOTHAF_ALGORITHM_LEGACY_HC)
    {
        if (!af->controller_pending) return 0;
        af->controller_pending = 0;
        if (direction) *direction = af->legacy_controller.dir;
        if (step) *step = effective_controller_step;
        return 1;
    }
    if (algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC)
    {
        if (af->controller_action != SMOOTHAF_ADAPTIVE_STEP) return 0;
        return smoothaf_adaptive_hc_next_step(&af->adaptive_controller,
                                              direction, step);
    }
    if (algorithm == SMOOTHAF_ALGORITHM_NORMAL_AF)
    {
        if (af->controller_action != SMOOTHAF_NORMAL_STEP) return 0;
        return smoothaf_normal_af_next_step(&af->normal_controller,
                                            direction, step);
    }
    if (direction) *direction = af->direction;
    if (step) *step = effective_controller_step;
    return 1;
}

static inline void smoothaf_episode_record_classic_hold_result(
    struct smoothaf_vlog_af *af, int score)
{
    (void)smoothaf_vlog_af_classic_hold_result(af, score);
}

static inline void smoothaf_episode_record_adaptive_result(
    struct smoothaf_vlog_af *af, int score)
{
    (void)score;
    if (!af->adaptive_enabled) return;
    af->adaptive_previous_trend = af->adaptive_trend;
    af->adaptive_trend = af->score_delta;
    af->adaptive_confidence = 1;
    af->adaptive_texture_valid = 1;
    af->adaptive_overshoot = af->adaptive_trend < 0;
    if (af->adaptive_movements != INT32_MAX)
        af->adaptive_movements++;
    /* A positive response followed by a non-negative, near-best observation
     * opens a stationary confirmation window.  No command is reserved here. */
    if (af->adaptive_trend <= 0 || af->adaptive_lifecycle == SMOOTHAF_ADAPTIVE_REACQUIRE)
        smoothaf_vlog_af_adaptive_candidate_begin(af, score, af->adaptive_trend);
    /* Update the adaptive history after the canonical result recorder has
     * advanced the score baseline. */
}

static inline void smoothaf_episode_prepare_score(
    struct smoothaf_vlog_af *af, int score, uint32_t now)
{
    af->post_move_score = score;
    af->score_delta = score - af->previous_score;
    af->previous_score = score;
    af->last_result_ms = now;
    af->awaiting_result = 0;
    if (score > af->best)
    {
        af->best = score;
        af->best_position = af->current_position;
    }
    /* Adaptive movement history is owned by the result path.  This helper is
     * also used by AUTO and non-adaptive controllers, so it must not count a
     * result that the production Current Vlog path will record separately. */
    af->state = SMOOTHAF_VLOG_AF_PROBING;
}

/* Return 1 for a move, 2 for a confirmation measurement, and 0 for a
 * controller terminal action.  The caller supplies the confirmed flag when it
 * maps the terminal action to CONVERGED. */
static inline int smoothaf_episode_on_score(
    struct smoothaf_vlog_af *af, int score)
{
    int algorithm = af->algorithm;
    af->controller_measure_only = 0;
    if (algorithm == SMOOTHAF_ALGORITHM_LEGACY_HC)
    {
        enum smoothaf_hc_action action = smoothaf_hc_on_score(
            &af->legacy_controller, score);
        af->controller_action = action;
        af->direction = af->legacy_controller.dir;
        af->reversals = af->legacy_controller.reversals;
        af->best = af->legacy_controller.best;
        af->best_position = af->legacy_controller.best_pos *
                            af->controller_step;
        af->controller_pending = action == SMOOTHAF_HC_MOVE;
        if (action == SMOOTHAF_HC_MEASURE)
        {
            af->controller_measure_only = 1;
            return 2;
        }
        return action == SMOOTHAF_HC_MOVE;
    }
    if (algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC)
    {
        af->controller_action = smoothaf_adaptive_hc_on_score(
            &af->adaptive_controller, score);
        af->direction = af->adaptive_controller.direction;
        af->reversals = af->adaptive_controller.reversals;
        af->best = af->adaptive_controller.best;
        af->best_position = af->adaptive_controller.best_pos;
        if (af->controller_action == SMOOTHAF_ADAPTIVE_CONFIRM)
        {
            af->controller_measure_only = 1;
            return 2;
        }
        return af->controller_action == SMOOTHAF_ADAPTIVE_STEP;
    }
    if (algorithm == SMOOTHAF_ALGORITHM_NORMAL_AF)
    {
        af->controller_action = smoothaf_normal_af_on_score(
            &af->normal_controller, score);
        af->direction = af->normal_controller.direction;
        af->reversals = af->normal_controller.reversals;
        af->best = af->normal_controller.best;
        af->best_position = af->normal_controller.best_pos;
        if (af->controller_action == SMOOTHAF_NORMAL_CONFIRM)
        {
            af->controller_measure_only = 1;
            return 2;
        }
        return af->controller_action == SMOOTHAF_NORMAL_STEP;
    }
    return 1;
}

/* A local maximum can already be under the ROI at startup. Both sides must
 * be significantly worse and the return must reproduce the initial score. */
/* Select once per episode so each return uses the same physical step.
 * A valid reference takes precedence. On first acquisition, use detail
 * relative to total contrast as a heuristic, never as proof of focus. */
static inline void smoothaf_episode_choose_probe(struct smoothaf_vlog_af *af,
    const struct smoothaf_monitor *m, const struct smoothaf_monitor_sample *s,
    int configured)
{
    af->controller_step = configured;
    if (!af->continuous_armed || !af->auto_probe_enabled ||
        (af->algorithm != SMOOTHAF_ALGORITHM_ADAPTIVE_HC && !af->adaptive_enabled))
        return;
    int moderate = m->reference_state == SMOOTHAF_MONITOR_REF_VALID
                 ? s->score >= m->reference / 2
                 : s->sad > 0 && s->laplacian > s->sad / 3;
    if (configured < 3 || (af->step_floor != 3 && moderate && !af->neutral_limit_streak))
        af->controller_step = 2;
    if (af->adaptive_enabled && af->controller_step == 2)
    {
        /* Do not replay a coarse sweep after a fine AUTO probe. */
        smoothaf_stage_travel_begin(&af->adaptive_travel, 2, 2);
        if (af->adaptive_medium_step > 2) af->adaptive_medium_step = 2;
    }
}

static inline int smoothaf_episode_confirmed_peak(const struct smoothaf_vlog_af *af,
                                                   int score)
{
    return af->continuous_armed &&
           (af->algorithm != SMOOTHAF_ALGORITHM_CURRENT_VLOG || af->adaptive_enabled) &&
           af->episode_result == SMOOTHAF_VLOG_AF_RESULT_CONVERGED &&
           (!af->auto_probe_enabled || af->auto_probe_lighting_valid) &&
           af->best > af->initial_score + smoothaf_vlog_af_deadband(af->initial_score) &&
           score >= af->best - smoothaf_peak_band(af->best, af->peak_pct);
}

static inline int smoothaf_episode_origin_peak(const struct smoothaf_vlog_af *af)
{
    int db = smoothaf_auto_deadband(af->baseline);
    int tolerance = smoothaf_peak_band(af->baseline, af->peak_pct);
    return (af->algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC || af->adaptive_enabled) &&
           af->mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS &&
           af->auto_probe_enabled && af->auto_probe_done &&
           af->auto_probe_lighting_valid && af->current_position == 0 &&
           af->auto_probe_first_delta < -db && af->auto_probe_opposite_delta < -db &&
           af->initial_score >= af->baseline - tolerance &&
           af->initial_score <= af->baseline + tolerance;
}

static inline void smoothaf_episode_finish_search(struct smoothaf_vlog_af *af,
                                                  int result, uint32_t now)
{
    af->episode_result = result;
    if (result == SMOOTHAF_VLOG_AF_RESULT_CONVERGED)
        smoothaf_vlog_af_note_confirmed_success(af);
    else
        smoothaf_vlog_af_note_neutral_limit(af);
    if (af->mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS && af->continuous_armed)
        smoothaf_vlog_af_complete_continuous_episode(af, now);
    else
    {
        af->armed = af->awaiting_result = 0;
        af->state = SMOOTHAF_VLOG_AF_COMPLETE;
    }
}

#endif
