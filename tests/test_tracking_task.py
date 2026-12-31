"""Run the production monitor loop on a logical clock with a simulated lens."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "src/smoothaf.c").read_text()


def function(name):
    match = re.search(r"^static (?:int|void) " + name + r"\([^;]*?\)\n\{.*?^\}",
                      source, re.M | re.S)
    assert match, name
    return match.group() + "\n"


# Keep state transitions in production C. Replace camera I/O, task creation
# and the menu UI. This cannot exercise concurrent callbacks or DryOS.
production = "".join(map(function, [
    "smoothaf_vlog_adaptive_enabled", "smoothaf_vlog_adaptive_budget", "smoothaf_vlog_configure_adaptive_episode",
    "smoothaf_vlog_direction_value", "smoothaf_vlog_direction_auto_selected",
    "smoothaf_vlog_direction_for_episode", "smoothaf_vlog_probe_step",
    "smoothaf_vlog_controller_next", "smoothaf_vlog_controller_on_score",
    "smoothaf_vlog_adapter_prepare_score", "smoothaf_vlog_controller_rollback_move",
    "smoothaf_vlog_controller_rollback_recovery", "smoothaf_episode_cancel_requested",
    "smoothaf_episode_result_map", "smoothaf_episode_summary_publish",
    "smoothaf_episode_begin", "smoothaf_log_preset", "smoothaf_persist_session_start", "smoothaf_persist_session_end", "smoothaf_logger_apply_pending",
    "smoothaf_episode_cancel_observe_and_publish", "smoothaf_episode_stop", "smoothaf_episode_cancel",
    "smoothaf_vlog_af_fail", "smoothaf_persist_logger_record_fio_errors",
    "smoothaf_persist_logger_sync_config", "smoothaf_export_busy", "smoothaf_fio_tick",
    "smoothaf_vlog_algorithm_value", "smoothaf_vlog_algorithm_apply_at_episode_boundary",
    "smoothaf_vlog_algorithm_start_episode", "smoothaf_movie_start_automatic",
    "smoothaf_movie_stop_automatic", "smoothaf_movie_recording_transition",
    "smoothaf_decision", "smoothaf_vlog_profile", "smoothaf_scene_measure", "smoothaf_scan_block", "smoothaf_move_with_step", "smoothaf_tracking_status", "smoothaf_tracking_preset_apply",
    "smoothaf_apply_pending_configuration", "smoothaf_monitor_task",
    "smoothaf_scan_wait", "smoothaf_scan_plane", "smoothaf_scan_task",
    "smoothaf_logging_changed", "smoothaf_log_mode",
]))
production += "static void logging_mode_select(int delta)" + source.split("static MENU_SELECT_FUNC(smoothaf_logging_select)",1)[1].split("\n}",1)[0] + "\n}\n"
save_menu = "static MENU_SELECT_FUNC(smoothaf_save_log_select)"
production += "static void save_log(void)" + source.split(save_menu, 1)[1].split("\n}", 1)[0] + "\n}\n"
production = re.search(r"enum smoothaf_save_state \{.*?\};", source, re.S).group() + "\n" + production
preset = "static MENU_SELECT_FUNC(smoothaf_tracking_preset_select)"
production += "static void load_preset_args(void *priv, int delta)" + source.split(preset, 1)[1].split("\n}", 1)[0] + "\n}\n"
start_menu = "static MENU_SELECT_FUNC(smoothaf_start_af_select)"
production += "static void start_af(void *priv, int delta)" + source.split(start_menu, 1)[1].split("\n}", 1)[0] + "\n}\n"
production += function("smoothaf_preset_matches")
production += "static void load_preset(void) { load_preset_args(0,0); }\n"
press_menu = "static MENU_SELECT_FUNC(smoothaf_monitor_press)"
production += "static void monitor_press(void *priv, int delta)" + source.split(press_menu,1)[1].split("\n} ",1)[0].split("\n}",1)[0].replace("smoothaf_start_af_select(","start_af(").replace("smoothaf_stop_select(","stop_af(") + "\n}\n"
globals_c = "\n".join(line for line in source.splitlines()
                      if re.match(r"^static (?:volatile )?(?:int|uint32_t) smoothaf_\w+", line)
                      and line.split()[3 if 'volatile' in line else 2].rstrip(';') in production
                      and '(' not in line and line.endswith(';'))
defines = "\n".join(line for line in source.splitlines()
                    if line.startswith("#define SMOOTHAF_") and line.split()[1] in production + globals_c)
stubs = r"""
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include "smoothaf_episode.h"
#include "smoothaf_presets.h"
#include "smoothaf_scene.h"
static struct saf_scene smoothaf_scene;
static int smoothaf_scene_measure(struct smoothaf_measurement_frame *,int,int *,int *,int *);
static struct saf_view smoothaf_view;
static int smoothaf_scan_seconds,smoothaf_scan_progress,smoothaf_scan_total;
static int smoothaf_bg_use,smoothaf_focus_map,smoothaf_debug_logging,smoothaf_overlay_enabled;
static unsigned char image[144*112*2];
static struct vram_info { unsigned char *vram; int width,height,pitch; } camera={image,144,112,288};
static struct vram_info *get_yuv422_vram(void) { return &camera; }
static unsigned cli(void) {return 0;}
static void sei(unsigned irq) {(void)irq;}
#define lv_paused 0
#define ml_shutdown_requested 0

static int scan_calls,scan_rec,scan_stop,scan_position,scene_test,scan_fail;
static int smoothaf_edge_assist;
static int smoothaf_scenario, smoothaf_profile=1, smoothaf_lighting, smoothaf_profile_initialized, smoothaf_fio_preference;
static void menu_numeric_toggle(int *p, int delta, int min, int max) { *p += delta; if (*p>max) *p=min; if (*p<min) *p=max; }
#include "smoothaf_authorization.h"
static struct smoothaf_authorization smoothaf_authorization;
static int smoothaf_vlog_af_mode, smoothaf_operation_mode, smoothaf_post_move_settle, smoothaf_ep_cooldown;
static int smoothaf_adaptive_stages, smoothaf_adaptive_budget = 8;
static int smoothaf_spike_filter = 1;
static int smoothaf_smart_peak = 5;
static int smoothaf_smart_loss = 15;
static int smoothaf_smart_far = 1;
static int smoothaf_smart_far_budget = 16;
static int smoothaf_smart_far_flat = 2;
static int smoothaf_smart_max = 3;
static int smoothaf_classic_peak = 5;
static int smoothaf_classic_loss = 15;
static int smoothaf_classic_min = 2;
static int smoothaf_extreme_step = 4, smoothaf_medium_step = 3, smoothaf_fine_step = 2;
static void smoothaf_vlog_algorithm_apply_at_episode_boundary(void);
static int smoothaf_preset_matches(void);
static void smoothaf_persist_logger_sync_config(void);
#define smoothaf_af_overlay_publish(...) ((void)0)
#define smoothaf_af_publish_current_block(...) ((void)0)
#define smoothaf_af_publish_technical_block(...) ((void)0)
#define smoothaf_af_publish_terminal_reason(...) ((void)0)
#define smoothaf_persist_log_adaptive_state(...) ((void)0)
#define smoothaf_start_af_consume_pending() ((void)0)
#define smoothaf_lens_call_block_reason() 0
#include "smoothaf_logger.h"
#include "smoothaf_diagnostics.h"
static struct smoothaf_log_buffer smoothaf_log;
#include "smoothaf_logger_fio.h"
#include "smoothaf_build_id.h"
static int available = 1;
#define smoothaf_lock() available
#define smoothaf_unlock() ((void)0)
static void smoothaf_controller_selection_refresh(void) {}
static int smoothaf_start_fio_task(void) { return 1; }
static int smoothaf_logger_enabled = 1, smoothaf_logger_max_files = 9, smoothaf_logger_max_file_kb = 256;
static int smoothaf_movie_reject_dedup[16];
#include <string.h>
static struct smoothaf_episode_log smoothaf_episode_log;
static struct smoothaf_log_fio_backend smoothaf_persist_fio;
static struct smoothaf_persist_log_batch smoothaf_persist_batch;
#define lv 1
#define is_movie_mode() 1
static struct { int focus_pos; } lens_info;
static int recording;
#define RECORDING_H264 recording
#define is_manual_focus() 0
#define is_continuous_af() 0
#define is_follow_focus_active() 0
#define is_rack_focus_enabled() 0
#define is_focus_stack_enabled() 0
#define smoothaf_is_task_running() smoothaf_task_running
#define smoothaf_d1_start_monitor_owner() 1
#define smoothaf_d1_gate_set_episode(...) ((void)0)
#define smoothaf_d1_gate_end(...) ((void)0)
#define RECORDING_CUSTOM 0
#define RECORDING_RAW 0
#define smoothaf_log_event_extended(...) ((void)0)
#define smoothaf_movie_reject_publish(...) ((void)0)
#define smoothaf_telemetry_update(...) ((void)0)
#define smoothaf_episode_event(...) ((void)0)
#define smoothaf_persist_no_episode_cancellations(...) ((void)0)
#define smoothaf_monitor_log_transitions() ((void)0)
#define smoothaf_cancel_pending_measure() ((void)0)
#define smoothaf_measure_task() abort()
static int smoothaf_vlog_algorithm, smoothaf_vlog_algorithm_pending, smoothaf_monitor_interval;
#define smoothaf_block_reason() 0
#define smoothaf_measure_block_reason(...) 0
static struct smoothaf_persist_log_buffer smoothaf_persist_log;
static struct smoothaf_monitor smoothaf_monitor;
static struct smoothaf_vlog_af smoothaf_vlog_af;
static struct smoothaf_movie_recording_state smoothaf_movie_recording;
static int smoothaf_movie_attempt_origin, smoothaf_vlog_direction;
static int smoothaf_vlog_step = 3, smoothaf_vlog_episode_limit = 12;
static int smoothaf_far_focus_recovery, smoothaf_far_budget = 8, smoothaf_far_flat = 2, smoothaf_vlog_metric, smoothaf_movie_active_experimental = 0;
/* production globals */
static unsigned clock_ms, starts, moves, first_lock, first_moves, last_drive, moved_at, relock;
static int fast, lag, previous_pos, lens_ms;
static int pos, target, flat, mirrored, smart, light_glitch, invalid_frame, asym_rev, last_move_dir;
static unsigned get_ms_clock(void) { return clock_ms; }
static void msleep(unsigned delay)
{
    if (smoothaf_monitor.reference_state == SMOOTHAF_MONITOR_REF_VALID)
    {
        if (!first_lock) { first_lock = clock_ms; first_moves = moves; }
        if (!relock && smoothaf_vlog_af.episodes_completed == 2 && target == 6)
            relock = clock_ms - moved_at;
    }
    clock_ms += delay;
    if (smoothaf_scan_active && scan_rec && clock_ms>=5100) recording=1;
    if (smoothaf_scan_active && scan_stop && clock_ms>=2000) smoothaf_task_stop_requested=1;
    assert(clock_ms < 30000);
    if (clock_ms >= 26000) smoothaf_monitor.enabled = 0;
}
static int smoothaf_start_task(int task, int enable)
{
    assert(task == SMOOTHAF_TASK_MONITOR && !enable && !smoothaf_task_running);
    starts++;
    smoothaf_task_running = 1;
    return 1;
}
static void smoothaf_enable_select(void *priv,int delta)
{
    assert(priv == &smoothaf_enabled && delta == 1);
    smoothaf_enabled = 1;
    smoothaf_authorization_prepare_explicit_episode(&smoothaf_authorization);
}
static void stop_af(void *priv,int delta) { (void)priv; (void)delta; smoothaf_enabled = 0; smoothaf_monitor.enabled = smoothaf_monitor_task_requested = 0; }
static void smoothaf_monitor_toggle_select(void *priv,int delta)
{
    (void)priv; (void)delta;
    if (smoothaf_monitor.enabled) { smoothaf_monitor.enabled = smoothaf_monitor_task_requested = 0; return; }
    smoothaf_monitor.enabled = smoothaf_monitor_task_requested = 1;
    smoothaf_start_task(SMOOTHAF_TASK_MONITOR,0);
}
static int lens_focus(int dir, int step, int wait, int extra)
{
    assert(wait == 1 && extra == 0);
    if (smoothaf_scan_active) {
        assert(!recording && !smoothaf_task_stop_requested && step==2 && smoothaf_enabled);
        scan_calls++;
        if (scan_fail && scan_calls==scan_fail) return 0;
        scan_position+=dir;
        return 1;
    }
    if (scene_test) assert(clock_ms>600 && clock_ms<1000);
    assert(smoothaf_vlog_af.commands < (smoothaf_vlog_af.recovery_reserved_commands ? 20u : smart ? 12u : fast ? 10u : 16u));
    if (moves && smoothaf_vlog_af.commands)
    {
        unsigned gap = clock_ms - last_drive;
        assert(gap >= (fast ? 50u : 300u));
        if (fast && !smart && smoothaf_vlog_af.score_delta != 0 && !lag)
            assert(gap == 50u);
    }
    previous_pos = pos;
    assert(step == 2 || step == 3);
    if (smart && !flat) assert(step == 2);
    assert(smoothaf_vlog_af.armed && !smoothaf_task_stop_requested);
    assert(++moves <= 48);
    if (asym_rev && smoothaf_vlog_af.auto_probe_done && last_move_dir && dir != last_move_dir)
        pos += (asym_rev++ == 1 ? 4 : 2) * dir * step;
    else pos += dir * step;
    last_move_dir = dir;
    clock_ms += lens_ms;
    last_drive = clock_ms;
    return 1;
}
static int smoothaf_measure(int *score, int *mean, int *sad, int *lap)
{
    if (scene_test) {
        struct smoothaf_measurement_frame f={image,144,112,288};
        if (clock_ms<=600) assert(!moves);
        if (clock_ms>600 && clock_ms<1000) {
            memset(image+48*288,160,16*288);
        } else memset(image,80,sizeof(image));
        int ok=smoothaf_scene_measure(&f,SMOOTHAF_METRIC_SAD,mean,sad,lap);
        *score=*sad;
        return ok;
    }
    if (!flat && clock_ms >= 9000 && target == 12)
    {
        assert(pos == (mirrored ? -12 : 12) && smoothaf_vlog_af.episodes_completed == 1);
        moved_at = clock_ms;
        target = 6;
    }
    *mean = 80;
    *lap = 0;
    if (flat == 2 && clock_ms >= 21500) target = 0;
    int visible = moves && clock_ms - last_drive < (unsigned)lag ? previous_pos : pos;
    if (mirrored) visible = -visible;
    if (flat == 3)
        *score = *sad = abs(visible - target) <= 6 ? 4000 - 160 * abs(visible - target) : 1000;
    else
        *score = *sad = flat && target != 0 ? 1000 : 4000 - 160 * abs(visible - target);
    if (smart && !flat)
    {
        *lap = *sad / 2;
        if (moves == 1 && !light_glitch) { *mean = 140; light_glitch = 1; }
        if (first_lock && !moved_at && (clock_ms / 50) % 4 < 2)
            *score = *sad = 3880; /* 3% drift must not drive the motor. */
        if (moved_at && !invalid_frame) { invalid_frame = 1; return 0; }
    }
    return 1;
}
"""
main = r"""
int main(void)
{
    smoothaf_persist_logger_init(&smoothaf_persist_log);
    smoothaf_logger_enabled=0;
    for (int mode=1; mode<=4; mode++) {
        logging_mode_select(1);
        assert(smoothaf_log_mode()==mode%4);
        assert(!smoothaf_logger_fio_enabled);
    }
    for(int pass=0; pass<7; pass++) {
        smoothaf_authorization_init(&smoothaf_authorization);
        recording=clock_ms=scan_calls=scan_position=smoothaf_task_stop_requested=0;
        smoothaf_scan_active=smoothaf_enabled=1;
        scan_stop=pass==3; scan_rec=pass==4; scan_fail=pass==5?1:pass==6?3:0;
        smoothaf_scan_total=pass==0 ? 1 : pass==1 ? 7 : 17;
        memset(image,80,sizeof(image));
        smoothaf_scan_task();
        assert(!smoothaf_scan_active && !smoothaf_test_session && !smoothaf_authorization.episode_active);
        if (pass<3) {
            assert(smoothaf_scene.count==smoothaf_scan_total && smoothaf_scan_status==1);
            assert(scan_position==0 && scan_calls==2*(smoothaf_scan_total-1));
        } else if (pass<5) assert(smoothaf_scan_status==-1 && scan_calls==0);
        else assert(smoothaf_scan_status==2 && smoothaf_scene.count==scan_fail && scan_calls==scan_fail);
    }
    smoothaf_bg_use=recording=clock_ms=smoothaf_enabled=0;
    /* Capture changes are applied only at a safe episode boundary. */
    smoothaf_persist_logger_init(&smoothaf_persist_log);
    smoothaf_logger_enabled = 0;
    smoothaf_logger_effective = 0;
    smoothaf_persist_session_active = 0;
    smoothaf_af_episode_executable = 1;
    smoothaf_af_episode_complete = 0;
    smoothaf_logger_enabled = 1;
    smoothaf_logger_apply_pending();
    assert(!smoothaf_logger_effective && !smoothaf_persist_session_active);
    smoothaf_af_episode_complete = 1;
    smoothaf_logger_apply_pending();
    assert(smoothaf_logger_effective && smoothaf_persist_session_active);
    assert(smoothaf_persist_log.ring[0].event_type == SMOOTHAF_PERSIST_LOG_SESSION_START);
    assert(smoothaf_persist_log.ring[2].event_type == SMOOTHAF_PERSIST_LOG_PRESET);
    assert(smoothaf_persist_log.ring[3].event_type == SMOOTHAF_PERSIST_LOG_PRESET_CONTEXT);
    smoothaf_persist_episode_started = 1;
    smoothaf_logger_enabled = 0;
    smoothaf_logger_apply_pending();
    assert(smoothaf_logger_effective && smoothaf_persist_session_active);
    smoothaf_persist_episode_started = 0;
    smoothaf_logger_apply_pending();
    assert(!smoothaf_logger_effective && !smoothaf_persist_session_active);
    assert(smoothaf_persist_log.ring[smoothaf_persist_log.head-1].event_type == SMOOTHAF_PERSIST_LOG_SESSION_END);
    smoothaf_af_episode_executable = 0;
    smoothaf_logger_enabled = smoothaf_logger_effective = 1;
    smoothaf_persist_logger_init(&smoothaf_persist_log);
    smoothaf_movie_recording_init(&smoothaf_movie_recording);
    smoothaf_tracking_preset_pending = 2;
    smoothaf_classic_peak = 8;
    smoothaf_tracking_preset_apply();
    assert(smoothaf_adaptive_stages_active && smoothaf_smart_far && smoothaf_smart_peak == 5);
    assert(smoothaf_classic_peak == 8 && smoothaf_adaptive_budget == 8);
    load_preset_args(&smoothaf_scenario, 2);
    load_preset_args(&smoothaf_profile, 1);
    load_preset_args(&smoothaf_lighting, 1);
    assert(smoothaf_scenario == 2 && smoothaf_profile == 2 && smoothaf_lighting == 1);
    assert(smoothaf_extreme_step == 5 && smoothaf_adaptive_budget == 10);
    assert(smoothaf_smart_peak == 4 && smoothaf_smart_loss == 13);
    assert(smoothaf_vlog_metric == SMOOTHAF_METRIC_SAD && smoothaf_edge_assist);
    assert(!smoothaf_enabled && !starts && !moves);
    smoothaf_scenario = 0; smoothaf_profile = 1; smoothaf_lighting = 0;
    load_preset();
    load_preset();
    assert(!smoothaf_enabled && !smoothaf_movie_active_experimental && !starts);
    assert(smoothaf_vlog_metric == SMOOTHAF_METRIC_SAD);
    assert(smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS);
    assert(smoothaf_vlog_algorithm == SMOOTHAF_ALGORITHM_CURRENT_VLOG);
    assert(smoothaf_monitor_interval == SMOOTHAF_MONITOR_INTERVAL_50);
    assert(smoothaf_adaptive_budget == 8 && smoothaf_smart_max == 2 && smoothaf_medium_step == 2);
    assert(smoothaf_smart_far == SMOOTHAF_FAR_CINEMATIC && smoothaf_smart_far_budget == 16);
    assert(smoothaf_vlog_direction == SMOOTHAF_VLOG_DIRECTION_AUTO);
    smoothaf_profile=3;
    smoothaf_tracking_preset_apply();
    assert(smoothaf_smart_max==2 && smoothaf_medium_step==2 && smoothaf_fine_step==2 &&
           smoothaf_smart_far==SMOOTHAF_FAR_CINEMATIC && smoothaf_smart_far_budget==16 &&
           smoothaf_smart_far_flat==2 && smoothaf_smart_loss==25);
    smoothaf_vlog_configure_adaptive_episode(1,1);
    assert(smoothaf_vlog_af.step_ceiling==2 && smoothaf_vlog_af.far_enabled==SMOOTHAF_FAR_CINEMATIC);
    smoothaf_episode_begin_recovery(&smoothaf_vlog_af,100,1);
    assert(smoothaf_vlog_af.recovery.mode==2 && smoothaf_vlog_af.recovery.budget==16);
    smoothaf_vlog_af_stop(&smoothaf_vlog_af);
    smoothaf_scenario=1; smoothaf_profile=1;
    smoothaf_tracking_preset_apply();
    /* Applying a preset with Enable ON is legal and does not arm a lens. */
    smoothaf_enabled = 1;
    smoothaf_medium_step = 2;
    load_preset();
    assert(smoothaf_enabled && smoothaf_medium_step == 3 && !starts);
    /* An active monitor owns the changes, including a pending lens result. */
    smoothaf_monitor.enabled = smoothaf_monitor_task_requested = smoothaf_task_running = 1;
    smoothaf_medium_step = 2;
    smoothaf_vlog_af.awaiting_result = 1;
    smoothaf_vlog_af.settle_until_ms = 50;
    load_preset();
    assert(smoothaf_tracking_preset_pending && smoothaf_medium_step == 2);
    assert(smoothaf_apply_pending_configuration() && smoothaf_tracking_preset_pending);
    smoothaf_vlog_af.awaiting_result = 0;
    assert(!smoothaf_apply_pending_configuration());
    assert(!smoothaf_tracking_preset_pending && smoothaf_medium_step == 3);
    assert(smoothaf_monitor.enabled && smoothaf_enabled && !starts && !moves);
    smoothaf_monitor.enabled = smoothaf_monitor_task_requested = smoothaf_task_running = 0;
    smoothaf_start_af_pending = 0;
    /* Explicit Start AF boots both switches from OFF, without moving yet. */
    smoothaf_enabled = 0;
    smoothaf_task_exited = 1;
    monitor_press(0,0);
    assert(!smoothaf_enabled && smoothaf_monitor.enabled && !smoothaf_start_af_pending && !moves);
    monitor_press(0,0);
    assert(smoothaf_enabled && smoothaf_monitor.enabled && smoothaf_monitor_task_requested);
    assert(smoothaf_start_af_pending && starts == 1 && !moves);
    monitor_press(0,0);
    assert(!smoothaf_monitor.enabled);
    assert(!smoothaf_enabled);
    smoothaf_enabled = 1;
    smoothaf_monitor.enabled = smoothaf_monitor_task_requested = 1;
    /* Preset in a running continuous HOLD resumes only existing consent. */
    smoothaf_start_af_pending = 0;
    smoothaf_vlog_af_arm_continuous(&smoothaf_vlog_af,1,100);
    load_preset();
    assert(!smoothaf_apply_pending_configuration());
    assert(smoothaf_start_af_pending && smoothaf_monitor.enabled && smoothaf_enabled);
    /* A preset may configure ACTIVE from DRY RUN but cannot resume movement
       merely because Enable was already set in the diagnostic session. */
    smoothaf_start_af_pending = 0;
    smoothaf_vlog_af_mode = SMOOTHAF_VLOG_AF_DRY_RUN;
    smoothaf_vlog_af_new_episode(&smoothaf_vlog_af, smoothaf_vlog_af_mode, 1, 100);
    load_preset();
    assert(!smoothaf_apply_pending_configuration());
    assert(smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS);
    assert(!smoothaf_start_af_pending && !moves);
    smoothaf_vlog_af_init(&smoothaf_vlog_af);
    smoothaf_monitor.enabled = smoothaf_monitor_task_requested = smoothaf_task_running = 0;
    smoothaf_start_af_pending = 0;
    starts = 0;
    smoothaf_vlog_algorithm = SMOOTHAF_ALGORITHM_ADAPTIVE_HC;
    smoothaf_adaptive_stages = 0;
    smoothaf_vlog_algorithm_apply_at_episode_boundary();
    recording = smoothaf_enabled = 1;
    smoothaf_movie_recording_transition(SMOOTHAF_MOVIE_RECORDING_H264, 0);
    assert(!starts && !smoothaf_movie_automatic_session);
    smoothaf_movie_recording_transition(SMOOTHAF_MOVIE_RECORDING_NONE, 1);
    smoothaf_movie_active_experimental = 1;
    for (int i = 0; i < 3; i++)
    {
        smoothaf_movie_recording_transition(SMOOTHAF_MOVIE_RECORDING_H264, 0);
        smoothaf_movie_recording_transition(SMOOTHAF_MOVIE_RECORDING_H264, 1);
        assert(starts == (unsigned)i + 1 && smoothaf_movie_automatic_session);
        assert(!smoothaf_task_stop_requested && smoothaf_monitor.enabled);
        int end[] = {SMOOTHAF_MOVIE_RECORDING_NONE, SMOOTHAF_MOVIE_RECORDING_RAW,
                     SMOOTHAF_MOVIE_RECORDING_CUSTOM};
        smoothaf_movie_recording_transition(end[i], 10);
        assert(!smoothaf_monitor.enabled && smoothaf_task_stop_requested);
        assert(!smoothaf_movie_automatic_session && !smoothaf_cancel);
        smoothaf_task_stop_requested = smoothaf_task_running = 0; /* worker exit */
        smoothaf_monitor_task_requested = 0;
        smoothaf_vlog_af_stop(&smoothaf_vlog_af);
        smoothaf_authorization_end_episode(&smoothaf_authorization);
    }
    /* REC owns only the AF when there was already a passive monitor. */
    smoothaf_vlog_af_init(&smoothaf_vlog_af);
    smoothaf_authorization_init(&smoothaf_authorization);
    smoothaf_monitor.enabled = smoothaf_monitor_task_requested = smoothaf_task_running = 1;
    smoothaf_task_stop_requested = smoothaf_start_af_pending = smoothaf_cancel = 0;
    recording = smoothaf_enabled = 1;
    unsigned before_rec = starts;
    smoothaf_movie_start_automatic();
    assert(smoothaf_movie_automatic_session == 2 && smoothaf_start_af_pending);
    assert(starts == before_rec && smoothaf_monitor.enabled);
    smoothaf_movie_stop_automatic();
    assert(!smoothaf_start_af_pending && smoothaf_rec_disarm_pending);
    assert(smoothaf_monitor.enabled && !smoothaf_task_stop_requested && smoothaf_episode_cancel_requested());
    smoothaf_rec_disarm_pending = 0;
    smoothaf_monitor.enabled = smoothaf_monitor_task_requested = smoothaf_task_running = 0;
    smoothaf_smart_peak = smoothaf_classic_peak = 5;
    smoothaf_smart_loss = smoothaf_classic_loss = 15;
    smoothaf_smart_far_flat = smoothaf_far_flat = 0;
    for (int run = -1; run < 7; run++)
    for (flat = 0; flat <= (run == 4 ? 1 : run == 5 ? 0 : 2); flat++)
    {
        fast = run != 0;
        smoothaf_post_move_settle = fast ? SMOOTHAF_POST_MOVE_SETTLE_50 : SMOOTHAF_POST_MOVE_SETTLE_120;
        mirrored = run == 6;
        scene_test=run<0;
        if (scene_test && flat) continue;
        smart = run == 4 || scene_test;
        if (scene_test) {
            smoothaf_bg_use=1;
            smoothaf_scenario=0;
            smoothaf_scene.width=144;
            smoothaf_scene.height=112;
            smoothaf_scene.count=1;
            for (int cell=0;cell<63;cell++) smoothaf_scene.bank[0].cell[cell]=(struct saf_cell){.y=80};
        }
        smoothaf_vlog_algorithm = smart ? SMOOTHAF_ALGORITHM_CURRENT_VLOG : SMOOTHAF_ALGORITHM_ADAPTIVE_HC;
        smoothaf_adaptive_stages = smart;
        smoothaf_vlog_algorithm_apply_at_episode_boundary();
        lag = run == 2 ? 80 : run == 5 ? 120 : 0;
        lens_ms = run == 3 ? 400 : 100;
        first_lock = first_moves = last_drive = moved_at = relock = 0;
        clock_ms = moves = pos = 0;
        target = 12;
        smoothaf_vlog_af_mode = SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS;
        smoothaf_vlog_af_init(&smoothaf_vlog_af);
        smoothaf_vlog_af_set_algorithm(&smoothaf_vlog_af, smoothaf_vlog_algorithm);
        smoothaf_vlog_episode_limit = fast ? SMOOTHAF_TRACKING_COMMANDS : 12;
        smoothaf_monitor.interval_index = run == 1 || smart ? SMOOTHAF_MONITOR_INTERVAL_50 :
                                          run == 2 ? SMOOTHAF_MONITOR_INTERVAL_75 :
                                          fast ? SMOOTHAF_MONITOR_INTERVAL_100 :
                                             SMOOTHAF_MONITOR_INTERVAL_250;
        smoothaf_monitor_interval = smoothaf_monitor.interval_index;
        smoothaf_authorization_init(&smoothaf_authorization);
        assert(smoothaf_authorization_begin_episode(&smoothaf_authorization));
        smoothaf_monitor_start(&smoothaf_monitor, 0, 0);
        smoothaf_vlog_af_arm_continuous(&smoothaf_vlog_af, 1, 0);
        smoothaf_vlog_af_set_auto_probe(&smoothaf_vlog_af, 1);
        smoothaf_persist_logger_init(&smoothaf_persist_log);
        smoothaf_persist_session_active = 0;
        smoothaf_persist_logger_sync_config();
        smoothaf_persist_session_start();
        smoothaf_episode_begin(SMOOTHAF_EPISODE_EVENT_ARM);
        smoothaf_monitor_task();
        if (scene_test) {
            int lost=0,returned=0;
            for(unsigned i=0;i<smoothaf_persist_log.head;i++) {
                int e=smoothaf_persist_log.ring[i].event_type;
                lost+=e==SMOOTHAF_PERSIST_LOG_TARGET_LOST;
                returned+=e==SMOOTHAF_PERSIST_LOG_TARGET_RETURN;
            }
            assert(moves && lost>=2 && returned>=1 && !smoothaf_authorization.episode_active);
            smoothaf_bg_use=smoothaf_scene.count=0;
            continue;
        }
        unsigned far = 0, tuning = 0, begins = 0, ends = 0, commands = 0, retries = 0, quiet = 0, hold = 0;
        assert(!smoothaf_persist_log_get_dropped(&smoothaf_persist_log));
        for (unsigned i = 0; i < smoothaf_persist_log.head; ++i) {
            struct smoothaf_persist_log_record *r = &smoothaf_persist_log.ring[i];
            switch (r->event_type) {
            case SMOOTHAF_PERSIST_LOG_FAR_START: ++far; break;
            case SMOOTHAF_PERSIST_LOG_AF_TUNING:
                assert(r->payload[0] == 5 && r->payload[1] == 15);
                assert(r->payload[4] == (smart && r->payload[3] == 3));
                if (smart && !flat && tuning) assert(r->payload[3] == 2);
                ++tuning; break;
            case SMOOTHAF_PERSIST_LOG_EPISODE_START: ++begins; break;
            case SMOOTHAF_PERSIST_LOG_EPISODE_END:
                if (smart && !flat) assert(r->payload[0] == SMOOTHAF_EPISODE_RESULT_CONVERGED);
                ++ends; break;
            case SMOOTHAF_PERSIST_LOG_AF_CONFIG:
                if (smart && !flat) assert(r->payload[1] && r->payload[5] == 2);
                break;
            case SMOOTHAF_PERSIST_LOG_COMMAND: ++commands; assert(begins > ends); break;
            case SMOOTHAF_PERSIST_LOG_SAMPLE_RETRY:
                if (smart && !flat) assert(r->payload[2] == 1 && r->payload[3] == 140);
                ++retries; break;
            case SMOOTHAF_PERSIST_LOG_TRACKING:
                quiet += r->payload[0] == SMOOTHAF_TRACK_QUIET;
                hold += r->payload[0] == SMOOTHAF_TRACK_HOLD;
                break;
            case SMOOTHAF_PERSIST_LOG_SESSION_END: assert(r->payload[2] == (int)ends); break;
            }
        }
        assert(begins == ends && ends == smoothaf_vlog_af.episodes_completed && commands == moves);
        assert(tuning && far == 0);
        if (fast && flat) assert(quiet == 1);
        if (fast && !flat) assert(hold >= 2);
        if (fast && lag) assert(retries);
        if (smart && !flat) assert(light_glitch && invalid_frame && retries == 1);
        assert(!smoothaf_persist_fio.file_open_attempts);
        printf("(SIMULATION) fast=%d mirror=%d lens=%d lag=%d scenario=%d moves=%u episodes=%u pos=%d first=%ums/%u relock=%ums\n",
               fast, mirrored, lens_ms, lag, flat, moves, smoothaf_vlog_af.episodes_completed,
               pos, first_lock, first_moves, relock);
        fflush(stdout);
        assert(smoothaf_vlog_af.auto_probe_commands <= 4);
        assert(smoothaf_vlog_af.algorithm_commands <= (smart ? 8u : fast ? 6u : 12u));
        if (!flat)
        {
            assert(smoothaf_monitor.reference_state == SMOOTHAF_MONITOR_REF_VALID);
            assert(pos == (mirrored ? -6 : 6) && smoothaf_vlog_af.episodes_completed == 2);
            assert(first_lock && relock);
            assert(smoothaf_vlog_af.last_feedback_ms == (fast ? (lag > 100 ? 150u : lag ? 100u : 50u) : 200u));
            assert(smoothaf_vlog_af.total_lens_ms == smoothaf_vlog_af.lens_calls * lens_ms);
            if (fast) assert(first_moves <= (smart ? 10u : 8u) && moves < 21);
            if (mirrored) assert(first_moves == 6);
            if (run == 1) assert(first_lock <= 1300 && relock <= 1750);
            if (run == 2) assert(first_lock <= 1700 && relock <= 2100);
        }
        else if (flat == 2)
        {
            assert(pos == 0 && smoothaf_vlog_af.episodes_completed == (fast ? 3u : 4u));
            assert(smoothaf_monitor.reference_state == SMOOTHAF_MONITOR_REF_VALID);
            assert(smoothaf_vlog_af.session_acquisitions == (fast ? 3 : 4));
        }
        else
        {
            assert(pos == 0 && smoothaf_vlog_af.episodes_completed == (fast ? 2u : 3u));
            if (fast) assert(moves == (smart ? 8u : 16u) && smoothaf_monitor.quiet_score);
            assert(smoothaf_monitor.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL);
        }
    }
    /* Export the final simulated session through the production menu action
     * and consumer. No card accesses until both recording and AF are idle. */
    smoothaf_task_exited = 1;
    save_log();
    assert(smoothaf_save_status == SMOOTHAF_SAVE_BUSY);
    recording = 0;
    smoothaf_task_running = 1;
    save_log();
    assert(smoothaf_save_status == SMOOTHAF_SAVE_BUSY);
    smoothaf_task_running = 0;
    smoothaf_log_fio_init(&smoothaf_persist_fio);
    save_log();
    assert(smoothaf_save_status == SMOOTHAF_SAVE_SAVING);
    unsigned records = smoothaf_persist_log.head;
    assert(records > 16);
    for (int i = 0; i < 20; ++i) smoothaf_fio_tick();
    assert(smoothaf_save_status == SMOOTHAF_SAVE_SAVED);
    assert(smoothaf_persist_fio.close_count == 1 && !smoothaf_persist_fio.current_file);
    assert(smoothaf_persist_log.flushed_count == records);
    assert(smoothaf_log_fio_sim_write_calls() ==
           (records + SMOOTHAF_LOG_BATCH_LINES - 1) / SMOOTHAF_LOG_BATCH_LINES);
    save_log();
    assert(smoothaf_save_status == SMOOTHAF_SAVE_EMPTY);
    FILE *fp = fopen("ML/LOGS/SMTH000.LOG", "rb");
    assert(fp);
    char line[256];
    unsigned lines = 0, session_ends = 0;
    while (fgets(line, sizeof(line), fp)) {
        unsigned tabs = 0;
        for (char *p = line; *p; ++p) tabs += *p == '\t';
        assert(tabs == 8 && strchr(line, '\n'));
        if (!lines) assert(strstr(line, "SESSION_START"));
        session_ends += strstr(line, "SESSION_END") != NULL;
        ++lines;
    }
    assert(lines == records && session_ends == 1);
    fclose(fp);

    smoothaf_persist_logger_init(&smoothaf_persist_log);
    smoothaf_persist_logger_sync_config();
    smoothaf_vlog_af_init(&smoothaf_vlog_af);
    smoothaf_vlog_af_mode = SMOOTHAF_VLOG_AF_ACTIVE;
    smoothaf_vlog_af_new_episode(&smoothaf_vlog_af, smoothaf_vlog_af_mode, 1, 100);
    smoothaf_episode_begin(SMOOTHAF_EPISODE_EVENT_ARM);
    assert(smoothaf_persist_log.ring[0].event_type == SMOOTHAF_PERSIST_LOG_EPISODE_START);
    available = 0;
    smoothaf_vlog_af.state = SMOOTHAF_VLOG_AF_SETTLING;
    smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_TIMEOUT, SMOOTHAF_VLOG_AF_BLOCK_NONE);
    assert(smoothaf_af_episode_summary_pending);
    available = 1;
    smoothaf_episode_summary_publish(SMOOTHAF_EPISODE_RESULT_TIMEOUT, clock_ms);
    assert(smoothaf_persist_log.head == 6 && !smoothaf_af_episode_summary_pending);
    for (unsigned j = 1; j < 6; j += 2) assert(smoothaf_persist_log.ring[j].event_type == SMOOTHAF_PERSIST_LOG_C34_CONTROLLER_V1);
    assert(smoothaf_persist_log.ring[2].event_type == SMOOTHAF_PERSIST_LOG_TIMEOUT);
    assert(smoothaf_persist_log.ring[2].payload[0] == 2);
    assert(smoothaf_persist_log.ring[4].event_type == SMOOTHAF_PERSIST_LOG_EPISODE_END);
    smoothaf_vlog_af_new_episode(&smoothaf_vlog_af, smoothaf_vlog_af_mode, 1, 100);
    smoothaf_episode_begin(SMOOTHAF_EPISODE_EVENT_ARM);
    smoothaf_vlog_af_fail(SMOOTHAF_VLOG_AF_RESULT_BLOCKED, SMOOTHAF_VLOG_AF_BLOCK_WAITING_RESULT);
    assert(smoothaf_persist_log.ring[8].event_type == SMOOTHAF_PERSIST_LOG_BLOCKED);
    assert(smoothaf_persist_log.ring[8].payload[0] == SMOOTHAF_VLOG_AF_BLOCK_WAITING_RESULT);

    /* Absence, recovery, then full filename range. Never poll a faulty card. */
    smoothaf_log_fio_set_card_present(false);
    save_log();
    for (int i = 0; i < 100; ++i) smoothaf_fio_tick();
    assert(smoothaf_save_status == SMOOTHAF_SAVE_ERROR);
    assert(smoothaf_persist_fio.write_errors == 1 && smoothaf_persist_log.consumer_pending);
    smoothaf_log_fio_set_card_present(true);
    for (int i = 0; i < 100; ++i) smoothaf_fio_tick();
    assert(smoothaf_persist_fio.file_open_attempts == 1);
    save_log();
    for (int i = 0; i < 10; ++i) smoothaf_fio_tick();
    assert(smoothaf_save_status == SMOOTHAF_SAVE_SAVED && smoothaf_persist_fio.close_count == 2);
    assert(smoothaf_persist_log.flushed_count == smoothaf_persist_log.published_count);
    smoothaf_logger_max_files = 1;
    smoothaf_logger_fio_enabled = 1;
    smoothaf_persist_session_start();
    for (int i = 0; i < 100; ++i) smoothaf_fio_tick();
    assert(!smoothaf_logger_fio_enabled && smoothaf_save_status == SMOOTHAF_SAVE_ERROR);
    assert(smoothaf_persist_fio.last_error == -2 && smoothaf_persist_fio.max_files_reached == 1);
    /* Cinematic Far Flat Retry = 2x: two flat local episodes then Far recovery to HOLD. */
    smoothaf_logger_fio_enabled = 0;
    smoothaf_vlog_af_init(&smoothaf_vlog_af);
    smoothaf_scenario = 0; smoothaf_profile = 3; smoothaf_lighting = 0;
    smoothaf_tracking_preset_apply();
    first_lock = first_moves = last_drive = moved_at = relock = 0;
    clock_ms = moves = pos = mirrored = scene_test = light_glitch = invalid_frame = 0;
    smart = 1; fast = 1; lag = 0; lens_ms = 100; target = 10; flat = 3;
    smoothaf_authorization_init(&smoothaf_authorization);
    assert(smoothaf_authorization_begin_episode(&smoothaf_authorization));
    smoothaf_monitor_start(&smoothaf_monitor, 0, 0);
    smoothaf_vlog_af_arm_continuous(&smoothaf_vlog_af, 1, 0);
    smoothaf_vlog_af_set_auto_probe(&smoothaf_vlog_af, 1);
    smoothaf_persist_logger_init(&smoothaf_persist_log);
    smoothaf_persist_session_active = 0;
    smoothaf_persist_logger_sync_config();
    smoothaf_persist_session_start();
    smoothaf_episode_begin(SMOOTHAF_EPISODE_EVENT_ARM);
    smoothaf_monitor_task();
    unsigned cin_far = 0;
    for (unsigned i = 0; i < smoothaf_persist_log.head; ++i)
        cin_far += smoothaf_persist_log.ring[i].event_type == SMOOTHAF_PERSIST_LOG_FAR_START;
    assert(cin_far >= 1 && pos == 10 && smoothaf_monitor.reference_state == SMOOTHAF_MONITOR_REF_VALID);
    /* Asymmetric 3x reversal test in Vlog Cinematic: re-approaches and locks HOLD in 1 episode. */
    smoothaf_vlog_af_init(&smoothaf_vlog_af);
    smoothaf_scenario = 0; smoothaf_profile = 3; smoothaf_lighting = 0;
    smoothaf_tracking_preset_apply();
    first_lock = first_moves = last_drive = moved_at = relock = 0;
    clock_ms = moves = pos = flat = mirrored = scene_test = last_move_dir = 0;
    light_glitch = invalid_frame = 1;
    asym_rev = 1; smart = 1; fast = 1; lag = 0; lens_ms = 100; target = 8;
    smoothaf_authorization_init(&smoothaf_authorization);
    assert(smoothaf_authorization_begin_episode(&smoothaf_authorization));
    smoothaf_monitor_start(&smoothaf_monitor, 0, 0);
    smoothaf_vlog_af_arm_continuous(&smoothaf_vlog_af, 1, 0);
    smoothaf_vlog_af_set_auto_probe(&smoothaf_vlog_af, 1);
    smoothaf_persist_logger_init(&smoothaf_persist_log);
    smoothaf_persist_session_active = 0;
    smoothaf_persist_logger_sync_config();
    smoothaf_persist_session_start();
    smoothaf_episode_begin(SMOOTHAF_EPISODE_EVENT_ARM);
    smoothaf_monitor_task();
    asym_rev = last_move_dir = 0;
    assert(pos == 8 && smoothaf_monitor.reference_state == SMOOTHAF_MONITOR_REF_VALID &&
           smoothaf_vlog_af.episodes_completed == 1);
    printf("RAM export PASS (%u events, one closed file, retry gated)\n", records);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / "tracking"
    code = "\n".join([defines, stubs.replace("/* production globals */", globals_c),
                       production, main])
    subprocess.run(["gcc", "-std=c99", "-Werror=implicit-function-declaration",
                    "-DSMOOTHAF_HOST_TEST", "-I", str(root / "src"),
                    str(root / "src/smoothaf_logger.c"), str(root / "src/smoothaf_logger_fio.c"), "-x", "c", "-", "-o", str(binary)],
                   input=code, text=True, check=True)
    subprocess.run([binary], cwd=tmp, timeout=5, check=True)
    log = Path(tmp) / "ML/LOGS/SMTH000.LOG"
    reader = ["python3", str(root / "tools/analisar_af.py"), str(log)]
    report = subprocess.run(reader, text=True, capture_output=True, check=True).stdout
    assert "Adaptive HC" in report and "sondagens AUTO" in report
    assert "WAIT SCENE" in report and "HOLD" in report and "AVISO" not in report
    log.write_bytes(log.read_bytes().split(b"SESSION_END")[0])
    damaged = subprocess.run(reader, text=True, capture_output=True)
    assert damaged.returncode == 1 and "Falta SESSION_END" in damaged.stdout
    print("AF log reader PASS (complete and truncated)")
