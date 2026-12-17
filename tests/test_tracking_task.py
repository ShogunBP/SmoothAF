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
# and telemetry sinks. This cannot exercise concurrent callbacks or DryOS.
production = "".join(map(function, [
    "smoothaf_vlog_direction_value", "smoothaf_vlog_direction_auto_selected",
    "smoothaf_vlog_direction_for_episode", "smoothaf_vlog_probe_step",
    "smoothaf_vlog_controller_next", "smoothaf_vlog_controller_on_score",
    "smoothaf_vlog_adapter_prepare_score", "smoothaf_vlog_controller_rollback_move",
    "smoothaf_vlog_controller_rollback_recovery", "smoothaf_episode_cancel_requested",
    "smoothaf_vlog_algorithm_value", "smoothaf_vlog_algorithm_apply_at_episode_boundary",
    "smoothaf_vlog_algorithm_start_episode", "smoothaf_movie_start_automatic",
    "smoothaf_movie_stop_automatic", "smoothaf_movie_recording_transition",
    "smoothaf_move_with_step", "smoothaf_monitor_task",
]))
preset = "static MENU_SELECT_FUNC(smoothaf_tracking_preset_select)"
production += "static void load_preset(void)" + source.split(preset, 1)[1].split("\n}", 1)[0] + "\n}\n"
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
#include "smoothaf_logger.h"
#include "smoothaf_diagnostics.h"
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
#define smoothaf_persist_session_start() ((void)0)
#define smoothaf_d1_start_monitor_owner() 1
#define smoothaf_d1_gate_set_episode(...) ((void)0)
#define smoothaf_d1_gate_end(...) ((void)0)
#define RECORDING_CUSTOM 0
#define RECORDING_RAW 0
#define smoothaf_persist_logger_is_enabled(...) 0
#define smoothaf_log_event_extended(...) ((void)0)
#define smoothaf_movie_reject_publish(...) ((void)0)
#define smoothaf_telemetry_update(...) ((void)0)
#define smoothaf_episode_event(...) ((void)0)
#define smoothaf_episode_summary_publish(...) ((void)0)
#define smoothaf_episode_begin(...) ((void)0)
#define smoothaf_persist_session_end(...) ((void)0)
#define smoothaf_persist_no_episode_cancellations(...) ((void)0)
#define smoothaf_persist_logger_sync_config() ((void)0)
#define smoothaf_monitor_log_transitions() ((void)0)
#define smoothaf_cancel_pending_measure() ((void)0)
#define smoothaf_measure_task() abort()
static int smoothaf_vlog_algorithm, smoothaf_vlog_algorithm_pending, smoothaf_monitor_interval;
#define smoothaf_block_reason() 0
#define smoothaf_measure_block_reason() 0
#define smoothaf_episode_cancel() abort()
#define smoothaf_episode_stop() abort()
#define smoothaf_vlog_af_fail(...) abort()
static struct smoothaf_persist_log_buffer smoothaf_persist_log;
static struct smoothaf_monitor smoothaf_monitor;
static struct smoothaf_vlog_af smoothaf_vlog_af;
static struct smoothaf_movie_recording_state smoothaf_movie_recording;
static int smoothaf_movie_attempt_origin, smoothaf_vlog_direction;
static int smoothaf_vlog_step = 3, smoothaf_vlog_episode_limit = 12;
static int smoothaf_far_focus_recovery, smoothaf_vlog_metric, smoothaf_movie_active_experimental = 1;
/* production globals */
static unsigned clock_ms, starts, moves, first_lock, first_moves, last_drive, moved_at, relock;
static int fast, lag, previous_pos, lens_ms;
static int pos, target, flat, mirrored;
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
static int lens_focus(int dir, int step, int wait, int extra)
{
    assert(wait == 1 && extra == 0);
    assert(smoothaf_vlog_af.commands < (fast ? 10u : 16u));
    if (moves && smoothaf_vlog_af.commands)
    {
        unsigned gap = clock_ms - last_drive;
        assert(gap >= (fast ? 50u : 300u));
        if (fast && smoothaf_vlog_af.score_delta != 0 && !lag)
            assert(gap == 50u);
    }
    previous_pos = pos;
    assert(step == 2 || step == 3);
    assert(smoothaf_vlog_af.armed && !smoothaf_task_stop_requested);
    assert(++moves <= 48);
    pos += dir * step;
    clock_ms += lens_ms;
    last_drive = clock_ms;
    return 1;
}
static int smoothaf_measure(int *score, int *mean, int *sad, int *lap)
{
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
    *score = *sad = flat && target != 0 ? 1000 : 4000 - 160 * abs(visible - target);
    return 1;
}
"""
main = r"""
int main(void)
{
    smoothaf_movie_recording_init(&smoothaf_movie_recording);
    load_preset();
    assert(!smoothaf_enabled && !smoothaf_movie_active_experimental && !starts);
    assert(smoothaf_vlog_af_mode == SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS);
    assert(smoothaf_vlog_algorithm == SMOOTHAF_ALGORITHM_ADAPTIVE_HC);
    assert(smoothaf_monitor_interval == SMOOTHAF_MONITOR_INTERVAL_100);
    assert(smoothaf_vlog_episode_limit == 6 && smoothaf_vlog_step == 3);
    assert(smoothaf_vlog_direction == SMOOTHAF_VLOG_DIRECTION_AUTO);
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
    }
    for (int run = 0; run < 5; run++)
    for (flat = 0; flat <= 2; flat++)
    {
        fast = run > 0;
        mirrored = run == 4;
        lag = run == 2 ? 80 : 0;
        lens_ms = run == 3 ? 400 : 100;
        first_lock = first_moves = last_drive = moved_at = relock = 0;
        clock_ms = moves = pos = 0;
        target = 12;
        smoothaf_vlog_af_mode = SMOOTHAF_VLOG_AF_ACTIVE_CONTINUOUS;
        smoothaf_vlog_af_init(&smoothaf_vlog_af);
        smoothaf_vlog_af_set_algorithm(&smoothaf_vlog_af, SMOOTHAF_ALGORITHM_ADAPTIVE_HC);
        smoothaf_vlog_episode_limit = fast ? SMOOTHAF_TRACKING_COMMANDS : 12;
        smoothaf_monitor.interval_index = fast ? SMOOTHAF_MONITOR_INTERVAL_100 :
                                             SMOOTHAF_MONITOR_INTERVAL_250;
        smoothaf_monitor_start(&smoothaf_monitor, 0, 0);
        smoothaf_vlog_af_arm_continuous(&smoothaf_vlog_af, 1, 0);
        smoothaf_vlog_af_set_auto_probe(&smoothaf_vlog_af, 1);
        smoothaf_monitor_task();
        printf("(SIMULATION) fast=%d mirror=%d lens=%d lag=%d scenario=%d moves=%u episodes=%u pos=%d first=%ums/%u relock=%ums\n",
               fast, mirrored, lens_ms, lag, flat, moves, smoothaf_vlog_af.episodes_completed,
               pos, first_lock, first_moves, relock);
        fflush(stdout);
        assert(smoothaf_vlog_af.auto_probe_commands <= 4);
        assert(smoothaf_vlog_af.algorithm_commands <= (fast ? 6u : 12u));
        if (!flat)
        {
            assert(smoothaf_monitor.reference_state == SMOOTHAF_MONITOR_REF_VALID);
            assert(pos == (mirrored ? -6 : 6) && smoothaf_vlog_af.episodes_completed == 2);
            assert(first_lock && relock);
            assert(smoothaf_vlog_af.last_feedback_ms == (fast ? (lag ? 100u : 50u) : 200u));
            assert(smoothaf_vlog_af.total_lens_ms == smoothaf_vlog_af.lens_calls * lens_ms);
            if (fast) assert(first_moves <= 8 && moves < 21);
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
            if (fast) assert(moves == 16 && smoothaf_monitor.quiet_score);
            assert(smoothaf_monitor.reference_state == SMOOTHAF_MONITOR_REF_PROVISIONAL);
        }
    }
}
"""
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / "tracking"
    code = "\n".join([defines, stubs.replace("/* production globals */", globals_c),
                       production, main])
    subprocess.run(["gcc", "-std=c99", "-Werror=implicit-function-declaration",
                    "-I", str(root / "src"), "-x", "c", "-", "-o", str(binary)],
                   input=code, text=True, check=True)
    subprocess.run([binary], timeout=5, check=True)
