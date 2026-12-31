#!/usr/bin/env python3
"""Generate a camera-inspired HTML speed & timing report for all 32 SmoothAF presets.

Features a Simple vs Advanced hardware switch, interactive EOS 600D LiveView HUD,
focus lock simulation, SVG donut & comparative speed bar charts, and full 32-preset
telemetry matrix. Combines exact C rules from src/ with measured EF 50mm f/1.8 STM
hardware timings from logs/.
By default, writes to artifacts/reports/preset-timing/preset-timing-report.html
per docs/ARTIFACTS_POLICY.md.
"""
from __future__ import annotations

import argparse
import collections
import datetime as dt
import json
import pathlib
import re
import statistics

ROOT = pathlib.Path(__file__).resolve().parents[1]
DEFAULT_OUT = ROOT / "artifacts" / "reports" / "preset-timing" / "preset-timing-report.html"

SCENARIOS = [
    ("Vlog", "Fixed camera / desk framing — Step 2 only, optional Learn Background"),
    ("Subject", "General subject framing — allows coarse Step 3 on deep blur"),
    ("Movement", "Moving subjects — wider search travel (5) and higher budget (10)"),
    ("Static", "Locked-off tripod scenes — highest HOLD tolerance before refocusing"),
]
PROFILES = [
    ("Stable", "Longest anti-hunting wait before refocusing; ignores brief movement"),
    ("Balanced", "Everyday balance between stability and responsiveness"),
    ("Fast", "Reacts immediately on blur with zero extra resume wait"),
    ("Cinematic", "Smooth Step-2-only motion across every scenario with gentle cushion"),
]
LIGHTINGS = [
    ("Normal", "Standard lighting — center 64x64 ROI, base HOLD threshold"),
    ("Low Light", "Dim scenes — +3% looser HOLD threshold & Edge Assist startup check"),
]


def _extract_int_define(text: str, name: str) -> int:
    match = re.search(rf"#define\s+{re.escape(name)}\s+([0-9]+)", text)
    if not match:
        raise ValueError(f"Could not find #define {name}")
    return int(match.group(1))


def load_source_constants() -> dict[str, int]:
    monitor_h = (ROOT / "src" / "smoothaf_monitor.h").read_text(encoding="utf-8")
    recovery_h = (ROOT / "src" / "smoothaf_recovery.h").read_text(encoding="utf-8")
    stage_h = (ROOT / "src" / "smoothaf_stage.h").read_text(encoding="utf-8")
    return {
        "sample_interval_ms": 50,
        "post_move_settle_ms": 50,
        "retry_step_ms": _extract_int_define(monitor_h, "SMOOTHAF_TRACKING_SAMPLE_MS"),
        "converge_confirm_samples": _extract_int_define(stage_h, "SMOOTHAF_ADAPTIVE_CONFIRMATIONS_REQUIRED"),
        "converge_cooldown_ms": 100,
        "blur_recheck_ms": _extract_int_define(monitor_h, "SMOOTHAF_VLOG_AF_BLUR_RECHECK_MS"),
        "episode_cooldown_default_ms": _extract_int_define(monitor_h, "SMOOTHAF_VLOG_AF_COOLDOWN_MS"),
        "neutral_backoff_ms": _extract_int_define(monitor_h, "SMOOTHAF_VLOG_AF_NEUTRAL_BACKOFF_MS"),
        "neutral_streak_threshold": _extract_int_define(monitor_h, "SMOOTHAF_VLOG_AF_MAX_NEUTRAL_LIMIT_STREAK"),
        "acquire_backoff_ms": _extract_int_define(monitor_h, "SMOOTHAF_VLOG_AF_ACQUIRE_BACKOFF_MS"),
        "episode_timeout_ms": _extract_int_define(monitor_h, "SMOOTHAF_VLOG_AF_TIMEOUT_MS"),
        "far_fast_budget": _extract_int_define(recovery_h, "SMOOTHAF_RECOVERY_FAST_COMMANDS"),
        "far_cinematic_budget": _extract_int_define(recovery_h, "SMOOTHAF_RECOVERY_CINEMATIC_COMMANDS"),
        "max_session_acquisitions": _extract_int_define(monitor_h, "SMOOTHAF_VLOG_AF_MAX_SESSION_ACQUISITIONS"),
    }


def compute_preset(scenario_idx: int, profile_idx: int, lighting_idx: int, consts: dict[str, int]) -> dict:
    peaks = (7, 5, 4, 5)
    losses = (22, 15, 12, 25)
    offsets = (2, 0, -2, 4)
    flats = (3, 2, 1, 2)

    low_light = 1 if lighting_idx else 0
    peak = peaks[profile_idx]
    loss = losses[profile_idx] + offsets[scenario_idx] + 3 * low_light
    if scenario_idx == 0 and profile_idx < 2:
        loss = (22 if profile_idx else 30) + 3 * low_light
    if profile_idx == 3:
        loss = 25 + 3 * low_light

    max_step = 2 if (scenario_idx == 0 or profile_idx == 3) else 3
    fine_step = 2
    far_mode = "Cinematic" if (scenario_idx == 0 or profile_idx == 3) else "Fast"
    far_budget = consts["far_cinematic_budget"] if far_mode == "Cinematic" else consts["far_fast_budget"]
    far_flat = flats[profile_idx]
    travel = 5 if scenario_idx == 2 else 4
    budget = 10 if scenario_idx == 2 else 8

    eff_profile = profile_idx if (scenario_idx == 0 or profile_idx == 3) else 2
    saf_resume_delay_ms = {0: 400, 1: 200, 2: 0, 3: 250}[eff_profile]
    sudden_drop_guard_ms = {0: 1500, 1: 750, 2: 0, 3: 750}[eff_profile]
    hold_detect_ms = 200
    pre_move_normal_ms = hold_detect_ms + saf_resume_delay_ms
    pre_move_sudden_ms = (hold_detect_ms if sudden_drop_guard_ms == 0 else sudden_drop_guard_ms) + saf_resume_delay_ms

    step2_clean_ms = 78 + 58
    step2_amort_ms = 150
    step3_clean_ms = 351 + 58
    step3_amort_ms = 423
    confirm_ms = 106

    cmd_clean_ms = step2_clean_ms if max_step == 2 else step3_clean_ms
    cmd_amort_ms = step2_amort_ms if max_step == 2 else step3_amort_ms

    typical_4cmd_mod_ms = 4 * step2_amort_ms + confirm_ms
    typical_4cmd_deep_ms = (4 * step3_amort_ms + confirm_ms) if max_step == 3 else typical_4cmd_mod_ms

    max_local_cmds = 4 + budget
    max_local_step2_ms = min(consts["episode_timeout_ms"], max_local_cmds * step2_amort_ms + 75)
    max_local_step3_ms = min(
        consts["episode_timeout_ms"],
        (4 * step3_amort_ms + travel * step3_amort_ms + (budget - travel) * step2_amort_ms + 75)
        if max_step == 3
        else max_local_step2_ms,
    )

    cooldown_sum_before_far = 0
    for attempt in range(1, far_flat + 1):
        cooldown_sum_before_far += consts["neutral_backoff_ms"] if attempt >= 3 else consts["episode_cooldown_default_ms"]
    local_each = max_local_step2_ms if max_step == 2 else max_local_step3_ms
    pre_far_delay_ms = far_flat * local_each + cooldown_sum_before_far

    far_max_ms = (
        far_budget * step2_amort_ms + confirm_ms
        if far_mode == "Cinematic"
        else 6 * step3_amort_ms + 2 * step2_amort_ms + confirm_ms
    )

    return {
        "id": f"{SCENARIOS[scenario_idx][0]}_{PROFILES[profile_idx][0]}_{LIGHTINGS[lighting_idx][0]}",
        "scenario": SCENARIOS[scenario_idx][0],
        "scenario_desc": SCENARIOS[scenario_idx][1],
        "profile": PROFILES[profile_idx][0],
        "profile_desc": PROFILES[profile_idx][1],
        "lighting": LIGHTINGS[lighting_idx][0],
        "lighting_desc": LIGHTINGS[lighting_idx][1],
        "scenario_idx": scenario_idx,
        "profile_idx": profile_idx,
        "lighting_idx": lighting_idx,
        "metric": "SAD",
        "interval_ms": 50,
        "settle_ms": 50,
        "episode_cooldown_ms": consts["episode_cooldown_default_ms"],
        "peak_pct": peak,
        "loss_pct": loss,
        "max_step": max_step,
        "fine_step": fine_step,
        "extreme_travel": travel,
        "budget": budget,
        "far_mode": far_mode,
        "far_budget": far_budget,
        "far_flat": far_flat,
        "bg_supported": scenario_idx == 0,
        "low_light": low_light,
        "eff_profile_name": PROFILES[eff_profile][0],
        "hold_detect_ms": hold_detect_ms,
        "saf_resume_delay_ms": saf_resume_delay_ms,
        "sudden_drop_guard_ms": sudden_drop_guard_ms,
        "pre_move_normal_ms": pre_move_normal_ms,
        "pre_move_sudden_ms": pre_move_sudden_ms,
        "cmd_clean_ms": cmd_clean_ms,
        "cmd_amort_ms": cmd_amort_ms,
        "typical_4cmd_mod_ms": typical_4cmd_mod_ms,
        "typical_4cmd_deep_ms": typical_4cmd_deep_ms,
        "reaction_plus_4cmd_mod_ms": pre_move_normal_ms + typical_4cmd_mod_ms,
        "reaction_plus_4cmd_deep_ms": pre_move_normal_ms + typical_4cmd_deep_ms,
        "sudden_plus_4cmd_ms": pre_move_sudden_ms + typical_4cmd_deep_ms,
        "max_local_ms": local_each,
        "cooldown_before_far_ms": cooldown_sum_before_far,
        "pre_far_delay_ms": pre_far_delay_ms,
        "far_max_ms": far_max_ms,
    }


def collect_hardware_metrics() -> dict:
    baseline = {
        "step2_n": 7484,
        "step2_med_ms": 78,
        "step2_mean_ms": 89.7,
        "step2_p25_ms": 71,
        "step2_p75_ms": 111,
        "step3_n": 533,
        "step3_med_ms": 351,
        "step3_mean_ms": 346.0,
        "settle_n": 8004,
        "settle_med_ms": 58,
        "settle_mean_ms": 60.3,
        "settle_p90_ms": 74,
        "vram_bg_off_n": 382,
        "vram_bg_off_med_ms": 0.0,
        "vram_bg_off_mean_ms": 0.34,
        "vram_bg_on_n": 167,
        "vram_bg_on_med_ms": 2.0,
        "vram_bg_on_mean_ms": 2.23,
        "recent_cmds_total": 8017,
        "retry_flat_pct": 17.9,
        "retry_flat_med_ms": 57,
        "retry_spike_pct": 3.7,
        "retry_spike_med_ms": 60,
        "retry_light_pct": 1.3,
        "retry_light_med_ms": 59,
        "converged_n": 319,
        "converged_med_ms": 795,
        "converged_lens_med_ms": 432,
        "converged_wait_med_ms": 293,
        "converged_lens_pct": 59.9,
        "converged_wait_pct": 40.1,
        "converged_confirm_med_ms": 106,
        "limit_n": 206,
        "limit_med_ms": 1534,
        "limit_cmds_med": 9.0,
        "limit_lens_pct": 48.2,
        "limit_wait_pct": 51.8,
        "far_n": 388,
        "far_med_ms": 796,
        "far_cmds_med": 4.0,
        "far_lens_med_ms": 456,
    }
    log_dir = ROOT / "logs"
    recent_logs = [log_dir / f"SMTH{i:03d}.LOG" for i in range(54, 70) if (log_dir / f"SMTH{i:03d}.LOG").is_file()]
    if len(recent_logs) < 16:
        return baseline

    step2_ms, step3_ms, settle_ms = [], [], []
    retries = collections.Counter()
    retry_delays = collections.defaultdict(list)
    conv_dur, conv_lens, conv_wait, conv_tail = [], [], [], []
    lim_dur, lim_cmds, lim_lens, lim_wait = [], [], [], []
    total_cmds = 0
    for p in recent_logs:
        ep_start = None
        ep_lens = 0
        ep_cmds = 0
        last_cmd_ts = None
        settled_recorded = False
        for ln in p.read_text(encoding="ascii", errors="ignore").splitlines():
            parts = ln.split("\t")
            if len(parts) != 9:
                continue
            try:
                ts = int(parts[0])
                ev = parts[1]
                d = [int(x) for x in parts[3:]]
            except ValueError:
                continue
            if ev == "EPISODE_START":
                ep_start = ts
                ep_lens = 0
                ep_cmds = 0
                last_cmd_ts = None
                settled_recorded = False
            elif ev == "COMMAND":
                total_cmds += 1
                ep_cmds += 1
                ep_lens += d[3]
                if d[2] == 2:
                    step2_ms.append(d[3])
                elif d[2] == 3:
                    step3_ms.append(d[3])
                last_cmd_ts = ts
                settled_recorded = False
            elif ev == "SAMPLE_RETRY":
                retries[d[2]] += 1
                retry_delays[d[2]].append(d[1])
            elif ev == "MEASUREMENT":
                if last_cmd_ts is not None and not settled_recorded and d[4] and d[5]:
                    settle_ms.append((ts - last_cmd_ts) & 0xFFFFFFFF)
                    settled_recorded = True
            elif ev == "EPISODE_END":
                if ep_start is not None and ep_cmds > 0 and ts >= ep_start:
                    dur = ts - ep_start
                    if d[0] == 4:
                        conv_dur.append(dur)
                        conv_lens.append(ep_lens)
                        conv_wait.append(dur - ep_lens)
                        if last_cmd_ts is not None and ts >= last_cmd_ts:
                            conv_tail.append(ts - last_cmd_ts)
                    elif d[0] == 11:
                        lim_dur.append(dur)
                        lim_cmds.append(ep_cmds)
                        lim_lens.append(ep_lens)
                        lim_wait.append(dur - ep_lens)
                ep_start = None

    if step2_ms and conv_dur:
        baseline.update({
            "step2_n": len(step2_ms),
            "step2_med_ms": int(round(statistics.median(step2_ms))),
            "step2_mean_ms": round(statistics.mean(step2_ms), 1),
            "step3_n": len(step3_ms),
            "step3_med_ms": int(round(statistics.median(step3_ms))) if step3_ms else 351,
            "step3_mean_ms": round(statistics.mean(step3_ms), 1) if step3_ms else 346.0,
            "settle_n": len(settle_ms),
            "settle_med_ms": int(round(statistics.median(settle_ms))),
            "settle_mean_ms": round(statistics.mean(settle_ms), 1),
            "recent_cmds_total": total_cmds,
            "retry_flat_pct": round(100 * retries[0] / max(1, total_cmds), 1),
            "retry_flat_med_ms": int(round(statistics.median(retry_delays[0]))) if retry_delays[0] else 57,
            "retry_spike_pct": round(100 * retries[2] / max(1, total_cmds), 1),
            "retry_spike_med_ms": int(round(statistics.median(retry_delays[2]))) if retry_delays[2] else 60,
            "retry_light_pct": round(100 * retries[1] / max(1, total_cmds), 1),
            "retry_light_med_ms": int(round(statistics.median(retry_delays[1]))) if retry_delays[1] else 59,
            "converged_n": len(conv_dur),
            "converged_med_ms": int(round(statistics.median(conv_dur))),
            "converged_lens_med_ms": int(round(statistics.median(conv_lens))),
            "converged_wait_med_ms": int(round(statistics.median(conv_wait))),
            "converged_lens_pct": round(100 * sum(conv_lens) / max(1, sum(conv_dur)), 1),
            "converged_wait_pct": round(100 * sum(conv_wait) / max(1, sum(conv_dur)), 1),
            "converged_confirm_med_ms": int(round(statistics.median(conv_tail))) if conv_tail else 106,
            "limit_n": len(lim_dur),
            "limit_med_ms": int(round(statistics.median(lim_dur))),
            "limit_cmds_med": round(statistics.median(lim_cmds), 1),
            "limit_lens_pct": round(100 * sum(lim_lens) / max(1, sum(lim_dur)), 1),
            "limit_wait_pct": round(100 * sum(lim_wait) / max(1, sum(lim_dur)), 1),
        })
    return baseline


HTML_TEMPLATE = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>SmoothAF — Camera Preset Speed &amp; Timing Explorer</title>
<style>
  :root {
    color-scheme: dark;
    --bg: #111316;
    --body-grad: radial-gradient(circle at 50% 0%, #1d2127 0%, #0e1013 70%);
    --chassis: linear-gradient(145deg, #272a2e 0%, #181a1d 52%, #222529 100%);
    --panel: #171a1e;
    --panel-2: #1e2228;
    --lcd: #090b0d;
    --border: #323740;
    --border-soft: #252930;
    --text: #eceff4;
    --muted: #9aa3b0;
    --ml-orange: #d95b2b;
    --ml-orange-soft: rgba(217, 91, 43, 0.16);
    --af-green: #22c55e;
    --af-green-soft: rgba(34, 197, 94, 0.15);
    --motor-blue: #38bdf8;
    --settle-amber: #f59e0b;
    --wait-purple: #a78bfa;
    --guard-red: #f43f5e;
    --mono: ui-monospace, "Cascadia Mono", "Fira Code", Consolas, monospace;
    --sans: -apple-system, BlinkMacSystemFont, "Segoe UI", Inter, Roboto, sans-serif;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0;
    background: var(--body-grad);
    background-color: var(--bg);
    color: var(--text);
    font-family: var(--sans);
    line-height: 1.45;
    min-height: 100vh;
  }
  .page {
    max-width: 1180px;
    margin: 0 auto;
    padding: 22px 16px 56px;
    display: flex;
    flex-direction: column;
    gap: 20px;
  }
  /* Camera Top Bar */
  .top-bar {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: 14px;
    padding: 14px 20px;
    border-radius: 18px;
    background: var(--chassis);
    border: 1px solid #434850;
    box-shadow: inset 0 1px 1px rgba(255,255,255,0.12), 0 14px 32px rgba(0,0,0,0.45);
    border-bottom: 2px solid var(--ml-orange);
  }
  .brand-row {
    display: flex;
    align-items: center;
    gap: 12px;
  }
  .ml-badge {
    background: var(--ml-orange);
    color: #fff;
    font-weight: 800;
    font-size: 0.78rem;
    letter-spacing: 0.06em;
    padding: 4px 9px;
    border-radius: 6px;
    box-shadow: 0 2px 8px rgba(217,91,43,0.4);
  }
  .brand-title h1 {
    margin: 0;
    font-size: 1.22rem;
    font-weight: 700;
    letter-spacing: -0.02em;
  }
  .brand-title p {
    margin: 2px 0 0;
    font-size: 0.78rem;
    color: var(--muted);
  }
  /* Hardware Mode Switch (Simple / Advanced) */
  .mode-switch-wrap {
    display: flex;
    align-items: center;
    gap: 10px;
  }
  .mode-label {
    font-size: 0.72rem;
    text-transform: uppercase;
    letter-spacing: 0.09em;
    color: var(--muted);
    font-weight: 700;
  }
  .hw-switch {
    display: inline-flex;
    background: #0e1013;
    border: 1px solid #3c424b;
    border-radius: 999px;
    padding: 3px;
    box-shadow: inset 0 2px 5px rgba(0,0,0,0.7);
  }
  .hw-switch button {
    border: 0;
    background: transparent;
    color: var(--muted);
    font-family: inherit;
    font-size: 0.8rem;
    font-weight: 700;
    padding: 6px 15px;
    border-radius: 999px;
    cursor: pointer;
    transition: all 0.18s ease;
  }
  .hw-switch button.active {
    background: linear-gradient(180deg, #e06332, #b8481d);
    color: #fff;
    box-shadow: 0 2px 8px rgba(217,91,43,0.45);
  }
  /* Camera Chassis Main Deck */
  .camera-deck {
    border-radius: 26px;
    padding: 20px 22px 24px;
    background: var(--chassis);
    border: 1px solid #454a52;
    box-shadow: inset 0 1px 2px rgba(255,255,255,0.12), inset 0 -6px 14px rgba(0,0,0,0.55), 0 22px 44px rgba(0,0,0,0.5);
    display: grid;
    grid-template-columns: minmax(0, 1.35fr) minmax(300px, 1fr);
    gap: 22px;
    align-items: stretch;
  }
  @media (max-width: 920px) {
    .camera-deck { grid-template-columns: 1fr; padding: 14px; }
  }
  /* LCD Bezel & Viewfinder */
  .bezel {
    background: #07080a;
    border: 1px solid #353940;
    border-radius: 14px;
    padding: 12px;
    box-shadow: inset 0 0 0 3px #0c0e11, 0 4px 12px rgba(0,0,0,0.65);
    display: flex;
    flex-direction: column;
  }
  .viewfinder {
    position: relative;
    background: radial-gradient(circle at 50% 42%, #1b222c 0%, #0b0e12 72%);
    border: 1px solid #262b32;
    border-radius: 8px;
    min-height: 330px;
    flex: 1;
    display: flex;
    flex-direction: column;
    justify-content: space-between;
    padding: 14px 16px;
    overflow: hidden;
  }
  /* Rule of thirds subtle grid */
  .vf-grid {
    position: absolute;
    inset: 0;
    pointer-events: none;
    background-image:
      linear-gradient(to right, rgba(255,255,255,0.035) 1px, transparent 1px),
      linear-gradient(to bottom, rgba(255,255,255,0.035) 1px, transparent 1px);
    background-size: 33.333% 33.333%;
  }
  .vf-top {
    position: relative;
    z-index: 2;
    display: flex;
    justify-content: space-between;
    align-items: flex-start;
    gap: 12px;
  }
  .vf-pills {
    display: flex;
    flex-wrap: wrap;
    gap: 6px;
    align-items: center;
  }
  .vf-tag {
    font-family: var(--mono);
    font-size: 0.74rem;
    padding: 3px 8px;
    border-radius: 4px;
    background: rgba(0,0,0,0.62);
    border: 1px solid rgba(255,255,255,0.18);
    color: #e2e8f0;
  }
  .vf-tag.rec {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    color: #fca5a5;
    border-color: rgba(244,63,94,0.45);
  }
  .vf-dot {
    width: 8px;
    height: 8px;
    border-radius: 50%;
    background: var(--af-green);
    box-shadow: 0 0 8px var(--af-green);
  }
  /* Magic Lantern 176x176-inspired HUD box */
  .ml-hud {
    font-family: var(--mono);
    background: rgba(6, 9, 13, 0.86);
    border: 1px solid #cbd5e1;
    border-radius: 4px;
    padding: 8px 10px;
    min-width: 158px;
    font-size: 0.73rem;
    line-height: 1.35;
    box-shadow: 0 4px 14px rgba(0,0,0,0.5);
  }
  .ml-hud-head {
    display: flex;
    justify-content: space-between;
    font-weight: 700;
    color: #f8fafc;
    margin-bottom: 3px;
  }
  .ml-hud-state {
    font-size: 0.88rem;
    font-weight: 800;
    color: var(--af-green);
    border-top: 1px solid #475569;
    border-bottom: 1px solid #475569;
    padding: 2px 0;
    margin: 3px 0;
    letter-spacing: 0.04em;
  }
  .ml-hud-bar {
    height: 5px;
    background: #27303b;
    margin-top: 4px;
    border-radius: 2px;
    overflow: hidden;
  }
  .ml-hud-bar > i {
    display: block;
    height: 100%;
    background: var(--af-green);
    width: 50%;
    transition: width 0.25s ease, background-color 0.25s ease;
  }
  /* Center AF Reticle & Big Readout */
  .vf-center {
    position: relative;
    z-index: 2;
    margin: 14px auto;
    text-align: center;
    padding: 18px 26px;
    min-width: 250px;
  }
  .reticle-corner {
    position: absolute;
    width: 18px;
    height: 18px;
    border-color: var(--af-green);
    border-style: solid;
    transition: border-color 0.2s ease, transform 0.2s ease;
  }
  .reticle-corner.tl { top: 0; left: 0; border-width: 2px 0 0 2px; }
  .reticle-corner.tr { top: 0; right: 0; border-width: 2px 2px 0 0; }
  .reticle-corner.bl { bottom: 0; left: 0; border-width: 0 0 2px 2px; }
  .reticle-corner.br { bottom: 0; right: 0; border-width: 0 2px 2px 0; }
  .vf-center.sim-wait .reticle-corner { border-color: var(--wait-purple); transform: scale(1.06); }
  .vf-center.sim-move .reticle-corner { border-color: var(--motor-blue); transform: scale(1.03); }
  .vf-center.sim-settle .reticle-corner { border-color: var(--settle-amber); }
  .vf-center.sim-lock .reticle-corner { border-color: var(--af-green); box-shadow: 0 0 10px rgba(34,197,94,0.35); }
  .total-caption {
    font-size: 0.74rem;
    text-transform: uppercase;
    letter-spacing: 0.1em;
    color: var(--muted);
    font-weight: 700;
  }
  .total-time {
    font-family: var(--mono);
    font-size: 2.75rem;
    font-weight: 800;
    letter-spacing: -0.03em;
    color: #fff;
    line-height: 1.1;
    margin: 4px 0;
    text-shadow: 0 2px 16px rgba(34,197,94,0.28);
  }
  .total-sub {
    font-size: 0.83rem;
    color: #cbd5e1;
  }
  .sim-btn {
    margin-top: 10px;
    display: inline-flex;
    align-items: center;
    gap: 7px;
    background: rgba(34, 197, 94, 0.16);
    color: #86efac;
    border: 1px solid rgba(34, 197, 94, 0.45);
    border-radius: 999px;
    padding: 6px 14px;
    font-size: 0.78rem;
    font-weight: 700;
    cursor: pointer;
    transition: all 0.16s ease;
  }
  .sim-btn:hover { background: rgba(34, 197, 94, 0.28); }
  /* Bottom Canon Exposure Strip */
  .vf-bottom {
    position: relative;
    z-index: 2;
    display: flex;
    flex-wrap: wrap;
    justify-content: space-between;
    align-items: center;
    gap: 10px;
    padding-top: 8px;
    border-top: 1px solid rgba(255,255,255,0.1);
    font-family: var(--mono);
    font-size: 0.76rem;
    color: #cbd5e1;
  }
  .vf-exp { display: flex; gap: 14px; align-items: center; }
  .af-confirm-dot {
    display: inline-block;
    width: 10px;
    height: 10px;
    border-radius: 50%;
    background: var(--af-green);
    box-shadow: 0 0 9px var(--af-green);
  }
  /* Right Side: Tactile Camera Dials & Plain Verdict */
  .dial-panel {
    display: flex;
    flex-direction: column;
    justify-content: space-between;
    gap: 14px;
    background: rgba(12, 14, 18, 0.55);
    border: 1px solid #343941;
    border-radius: 14px;
    padding: 16px;
  }
  .ctrl-group { display: flex; flex-direction: column; gap: 6px; }
  .ctrl-label {
    display: flex;
    justify-content: space-between;
    font-size: 0.74rem;
    text-transform: uppercase;
    letter-spacing: 0.08em;
    color: var(--muted);
    font-weight: 700;
  }
  .seg-row {
    display: grid;
    grid-template-columns: repeat(4, minmax(0, 1fr));
    gap: 5px;
    background: #0d0f12;
    padding: 4px;
    border-radius: 10px;
    border: 1px solid #2b3038;
  }
  .seg-row.cols-2 { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .seg-row.cols-3 { grid-template-columns: repeat(3, minmax(0, 1fr)); }
  .seg-row.cols-5 { grid-template-columns: repeat(5, minmax(0, 1fr)); }
  .seg-btn {
    border: 1px solid transparent;
    background: transparent;
    color: #b4bcc8;
    font-family: inherit;
    font-size: 0.79rem;
    font-weight: 650;
    padding: 7px 6px;
    border-radius: 7px;
    cursor: pointer;
    text-align: center;
    transition: all 0.14s ease;
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .seg-btn:hover { color: #fff; background: rgba(255,255,255,0.05); }
  .seg-btn.active {
    background: linear-gradient(180deg, #323842, #232830);
    color: #fff;
    border-color: var(--ml-orange);
    box-shadow: 0 1px 6px rgba(0,0,0,0.5), inset 0 1px 0 rgba(255,255,255,0.1);
  }
  .verdict-card {
    background: linear-gradient(135deg, rgba(217,91,43,0.12), rgba(34,197,94,0.08));
    border: 1px solid rgba(217,91,43,0.35);
    border-radius: 10px;
    padding: 11px 13px;
    font-size: 0.84rem;
    color: #e2e8f0;
  }
  .verdict-card strong { color: #fff; display: block; margin-bottom: 3px; font-size: 0.86rem; }

  /* 3 Simple KPI Cards */
  .kpi-row {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(230px, 1fr));
    gap: 14px;
  }
  .card {
    background: var(--panel);
    border: 1px solid var(--border);
    border-radius: 16px;
    padding: 18px 20px;
    box-shadow: 0 8px 24px rgba(0,0,0,0.25);
  }
  .kpi-top {
    display: flex;
    align-items: center;
    justify-content: space-between;
    font-size: 0.78rem;
    color: var(--muted);
    font-weight: 600;
  }
  .kpi-val {
    font-family: var(--mono);
    font-size: 1.65rem;
    font-weight: 800;
    margin: 6px 0 4px;
  }
  .kpi-desc { font-size: 0.8rem; color: var(--muted); }

  /* Charts Grid */
  .charts-grid {
    display: grid;
    grid-template-columns: minmax(0, 1fr) minmax(0, 1.15fr);
    gap: 18px;
  }
  @media (max-width: 880px) {
    .charts-grid { grid-template-columns: 1fr; }
  }
  .section-head {
    display: flex;
    justify-content: space-between;
    align-items: baseline;
    gap: 10px;
    margin-bottom: 14px;
  }
  .section-head h2 {
    margin: 0;
    font-size: 1.06rem;
    font-weight: 700;
    letter-spacing: -0.01em;
  }
  .section-head span { font-size: 0.78rem; color: var(--muted); }

  /* Donut + Legend Layout */
  .donut-wrap {
    display: grid;
    grid-template-columns: 175px minmax(0, 1fr);
    gap: 18px;
    align-items: center;
  }
  @media (max-width: 520px) {
    .donut-wrap { grid-template-columns: 1fr; justify-items: center; }
  }
  .phase-list { display: flex; flex-direction: column; gap: 9px; width: 100%; }
  .phase-item {
    background: var(--panel-2);
    border: 1px solid var(--border-soft);
    border-radius: 10px;
    padding: 8px 11px;
  }
  .phase-item-top {
    display: flex;
    justify-content: space-between;
    align-items: center;
    font-size: 0.82rem;
    font-weight: 650;
  }
  .phase-name { display: inline-flex; align-items: center; gap: 8px; }
  .swatch { width: 10px; height: 10px; border-radius: 3px; display: inline-block; flex: none; }
  .phase-ms { font-family: var(--mono); font-size: 0.82rem; color: #f8fafc; }
  .phase-sub { font-size: 0.75rem; color: var(--muted); margin-top: 2px; }

  /* Focus Ring / Timeline Strip */
  .timeline-strip {
    margin-top: 16px;
    padding-top: 14px;
    border-top: 1px solid var(--border-soft);
  }
  .tl-bar {
    display: flex;
    height: 28px;
    border-radius: 8px;
    overflow: hidden;
    background: #0c0e12;
    border: 1px solid var(--border);
  }
  .tl-seg {
    display: flex;
    align-items: center;
    justify-content: center;
    font-family: var(--mono);
    font-size: 0.72rem;
    font-weight: 700;
    color: #081018;
    overflow: hidden;
    white-space: nowrap;
    padding: 0 5px;
    transition: width 0.25s ease;
  }
  .tl-ticks {
    display: flex;
    justify-content: space-between;
    font-family: var(--mono);
    font-size: 0.7rem;
    color: var(--muted);
    margin-top: 5px;
  }

  /* Profile Comparison Bars */
  .rank-list { display: flex; flex-direction: column; gap: 12px; }
  .rank-row {
    padding: 10px 12px;
    border-radius: 11px;
    background: var(--panel-2);
    border: 1px solid var(--border-soft);
    cursor: pointer;
    transition: border-color 0.15s ease, transform 0.15s ease;
  }
  .rank-row:hover { border-color: #4b5563; }
  .rank-row.selected {
    border-color: var(--ml-orange);
    box-shadow: inset 0 0 0 1px rgba(217,91,43,0.35);
  }
  .rank-head {
    display: flex;
    justify-content: space-between;
    align-items: center;
    margin-bottom: 6px;
    font-size: 0.84rem;
  }
  .rank-title { font-weight: 700; display: flex; align-items: center; gap: 8px; }
  .badge-mini {
    font-family: var(--mono);
    font-size: 0.69rem;
    padding: 2px 6px;
    border-radius: 4px;
    background: rgba(255,255,255,0.07);
    color: #cbd5e1;
    font-weight: 600;
  }
  .badge-mini.s2 { color: #86efac; background: rgba(34,197,94,0.13); }
  .badge-mini.s3 { color: #fda4af; background: rgba(244,63,94,0.13); }
  .rank-track {
    height: 16px;
    background: #0d1014;
    border-radius: 6px;
    overflow: hidden;
    display: flex;
  }
  .rank-seg { height: 100%; transition: width 0.25s ease; }

  /* Step 2 vs Step 3 Visual Motor Comparison */
  .step-compare {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(280px, 1fr));
    gap: 16px;
  }
  .motor-box {
    background: var(--panel-2);
    border: 1px solid var(--border-soft);
    border-radius: 12px;
    padding: 14px 16px;
  }
  .motor-meter {
    height: 22px;
    background: #0c0e12;
    border-radius: 6px;
    overflow: hidden;
    display: flex;
    margin: 10px 0 7px;
    border: 1px solid #282d35;
  }

  /* Advanced Section */
  .adv-only[hidden] { display: none !important; }
  .adv-banner {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: 12px;
    padding: 12px 16px;
    background: rgba(217,91,43,0.1);
    border: 1px solid rgba(217,91,43,0.35);
    border-radius: 12px;
    font-size: 0.83rem;
  }
  .filter-bar {
    display: flex;
    flex-wrap: wrap;
    gap: 10px;
    margin-bottom: 12px;
    align-items: center;
  }
  .filter-bar select {
    background: var(--panel-2);
    color: var(--text);
    border: 1px solid var(--border);
    border-radius: 8px;
    padding: 7px 11px;
    font-size: 0.82rem;
  }
  .table-wrap {
    overflow-x: auto;
    border: 1px solid var(--border);
    border-radius: 12px;
    max-height: 560px;
  }
  table {
    width: 100%;
    border-collapse: collapse;
    font-size: 0.81rem;
  }
  th, td {
    padding: 9px 11px;
    border-bottom: 1px solid var(--border-soft);
    text-align: left;
    white-space: nowrap;
  }
  th {
    background: #1d2128;
    color: #cbd5e1;
    position: sticky;
    top: 0;
    cursor: pointer;
    user-select: none;
    font-weight: 650;
  }
  th.num, td.num { text-align: right; font-family: var(--mono); }
  tbody tr { cursor: pointer; transition: background 0.12s ease; }
  tbody tr:hover { background: rgba(255,255,255,0.045); }
  tbody tr.active-row { background: rgba(217, 91, 43, 0.15); }
  .foot-note {
    font-size: 0.77rem;
    color: var(--muted);
    text-align: center;
    padding-top: 6px;
  }
</style>
</head>
<body>
<div class="page">

  <!-- Top Camera Trim & Simple/Advanced Hardware Toggle -->
  <header class="top-bar">
    <div class="brand-row">
      <span class="ml-badge">SMOOTH AF</span>
      <div class="brand-title">
        <h1>Camera Preset Speed &amp; Timing Explorer</h1>
        <p>Canon EOS 600D (1.0.2) &bull; EF 50mm f/1.8 STM Real Hardware Telemetry (__CMD_TOTAL__ lens calls analyzed)</p>
      </div>
    </div>
    <div class="mode-switch-wrap">
      <span class="mode-label">View Mode</span>
      <div class="hw-switch" role="tablist" aria-label="View Mode">
        <button type="button" id="btnModeSimple" class="active" role="tab" aria-selected="true">Simple</button>
        <button type="button" id="btnModeAdv" role="tab" aria-selected="false">Advanced</button>
      </div>
    </div>
  </header>

  <!-- Interactive EOS 600D Viewfinder + Tactile Controls -->
  <section class="camera-deck" aria-label="Camera Viewfinder Simulator">
    <div class="bezel">
      <div class="viewfinder">
        <div class="vf-grid" aria-hidden="true"></div>

        <div class="vf-top">
          <div class="vf-pills">
            <span class="vf-tag rec"><i class="vf-dot" id="vfTally"></i><span id="vfStatusText">LV • HOLD READY</span></span>
            <span class="vf-tag" id="vfStepBadge">STEP 2 ONLY</span>
            <span class="vf-tag" id="vfFarBadge">FAR: CINEMATIC (16)</span>
          </div>

          <div class="ml-hud" aria-label="SmoothAF LiveView Overlay">
            <div class="ml-hud-head"><span>SmoothAF</span><span>LV</span></div>
            <div id="hudPreset" style="color:#94a3b8;font-size:0.69rem;">Vlog / Cinematic</div>
            <div class="ml-hud-state" id="hudState">HOLD</div>
            <div id="hudLoss">LOSS TOL: 25% | PK: 5%</div>
            <div id="hudCmds">BUDGET: 8 (+4 AUTO)</div>
            <div class="ml-hud-bar"><i id="hudBar"></i></div>
          </div>
        </div>

        <div class="vf-center" id="vfReticle">
          <i class="reticle-corner tl"></i><i class="reticle-corner tr"></i>
          <i class="reticle-corner bl"></i><i class="reticle-corner br"></i>
          <div class="total-caption" id="vfSituationCaption">Total Time to Lock Focus</div>
          <div class="total-time" id="vfTotalTime">1.16 s</div>
          <div class="total-sub" id="vfSubSummary">0.45 s anti-hunting wait + 0.71 s lens focus</div>
          <button type="button" class="sim-btn" id="btnSimulate">
            <svg width="13" height="13" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true"><path d="M8 5v14l11-7z"/></svg>
            <span id="btnSimText">Preview Focus Lock</span>
          </button>
        </div>

        <div class="vf-bottom">
          <div class="vf-exp">
            <span>1/50</span>
            <span>F1.8</span>
            <span>ISO 800</span>
            <span id="vfMetric">SAD • 50ms</span>
          </div>
          <div style="display:flex;align-items:center;gap:7px;">
            <span id="vfConfirmLabel">AF LOCK</span>
            <i class="af-confirm-dot" id="vfConfirmDot"></i>
          </div>
        </div>
      </div>
    </div>

    <!-- Right-hand Camera Controls -->
    <div class="dial-panel">
      <div class="ctrl-group">
        <div class="ctrl-label"><span>1. Preset (Scenario)</span><span id="lblScenarioHint" style="color:#e2e8f0;text-transform:none;">Fixed camera</span></div>
        <div class="seg-row" id="grpScenario">
          <button type="button" class="seg-btn active" data-val="Vlog">Vlog</button>
          <button type="button" class="seg-btn" data-val="Subject">Subject</button>
          <button type="button" class="seg-btn" data-val="Movement">Movement</button>
          <button type="button" class="seg-btn" data-val="Static">Static</button>
        </div>
      </div>

      <div class="ctrl-group">
        <div class="ctrl-label"><span>2. AF Profile</span><span id="lblProfileHint" style="color:#e2e8f0;text-transform:none;">Smooth Step 2</span></div>
        <div class="seg-row" id="grpProfile">
          <button type="button" class="seg-btn" data-val="Stable">Stable</button>
          <button type="button" class="seg-btn" data-val="Balanced">Balanced</button>
          <button type="button" class="seg-btn" data-val="Fast">Fast</button>
          <button type="button" class="seg-btn active" data-val="Cinematic">Cinematic</button>
        </div>
      </div>

      <div class="ctrl-group">
        <div class="ctrl-label"><span>3. Lighting</span><span id="lblLightHint" style="color:#e2e8f0;text-transform:none;">Center ROI</span></div>
        <div class="seg-row cols-2" id="grpLighting">
          <button type="button" class="seg-btn active" data-val="Normal">Normal</button>
          <button type="button" class="seg-btn" data-val="Low Light">Low Light</button>
        </div>
      </div>

      <div class="ctrl-group">
        <div class="ctrl-label"><span>What Happened in Front of the Lens?</span></div>
        <div class="seg-row cols-3" id="grpSituation">
          <button type="button" class="seg-btn" data-val="origin">Already Sharp</button>
          <button type="button" class="seg-btn active" data-val="moderate">Small Move</button>
          <button type="button" class="seg-btn" data-val="reapproach">Re-approach (STM)</button>
          <button type="button" class="seg-btn" data-val="sudden">Deep / Sudden Blur</button>
          <button type="button" class="seg-btn" data-val="limit">Search Limit</button>
          <button type="button" class="seg-btn" data-val="far">Extreme Defocus</button>
        </div>
      </div>

      <!-- Advanced-only Extra Timing Knobs -->
      <div class="ctrl-group adv-only" id="advKnobs" hidden>
        <div class="ctrl-label"><span>Episode Cooldown (Timing Menu)</span><span id="lblCdVal" style="color:var(--ml-orange);">1000 ms</span></div>
        <div class="seg-row cols-5" id="grpCooldown">
          <button type="button" class="seg-btn active" data-val="1000">1000</button>
          <button type="button" class="seg-btn" data-val="750">750</button>
          <button type="button" class="seg-btn" data-val="500">500</button>
          <button type="button" class="seg-btn" data-val="300">300</button>
          <button type="button" class="seg-btn" data-val="200">200</button>
        </div>
      </div>

      <div class="verdict-card" id="verdictBox">
        <strong>How it feels on camera</strong>
        <span id="verdictText"></span>
      </div>
    </div>
  </section>

  <!-- 3 Plain-Language KPI Cards -->
  <section class="kpi-row" aria-label="Key Speed Metrics">
    <div class="card">
      <div class="kpi-top">
        <span>Wait Before Moving Lens</span>
        <span class="badge-mini" id="kpiWaitTag">Anti-Hunting</span>
      </div>
      <div class="kpi-val" id="kpiWaitVal" style="color:var(--wait-purple);">450 ms</div>
      <div class="kpi-desc" id="kpiWaitDesc">Confirms blur is real so the lens doesn't twitch when you blink or turn your head.</div>
    </div>

    <div class="card">
      <div class="kpi-top">
        <span>Single Lens Step Cycle</span>
        <span class="badge-mini s2" id="kpiStepTag">Step 2</span>
      </div>
      <div class="kpi-val" id="kpiStepVal" style="color:var(--motor-blue);">136 ms</div>
      <div class="kpi-desc" id="kpiStepDesc">78 ms physical STM motor call + 58 ms wait for a fresh settled video frame.</div>
    </div>

    <div class="card">
      <div class="kpi-top">
        <span>Focus sensitivity (HOLD Loss)</span>
        <span class="badge-mini" id="kpiHoldTag">Peak 5%</span>
      </div>
      <div class="kpi-val" id="kpiHoldVal" style="color:var(--af-green);">25% drop</div>
      <div class="kpi-desc" id="kpiHoldDesc">Sharpness must drop by 25% before SmoothAF leaves HOLD and starts refocusing.</div>
    </div>
  </section>

  <!-- Main Visual Charts: Donut Breakdown + Profile Speed Ranking -->
  <section class="charts-grid">
    <!-- Chart 1: Donut + Timeline -->
    <div class="card">
      <div class="section-head">
        <h2>Where Every Millisecond Goes</h2>
        <span id="donutTotalLabel">1,156 ms total</span>
      </div>

      <div class="donut-wrap">
        <svg id="donutSvg" width="170" height="170" viewBox="0 0 170 170" aria-label="Time breakdown donut chart"></svg>
        <div class="phase-list" id="phaseLegend"></div>
      </div>

      <div class="timeline-strip">
        <div class="ctrl-label" style="margin-bottom:6px;"><span>Millisecond Sequence Timeline</span><span id="tlEndLabel">0 ms &rarr; 1,156 ms</span></div>
        <div class="tl-bar" id="timelineBar"></div>
        <div class="tl-ticks" id="timelineTicks"></div>
      </div>
    </div>

    <!-- Chart 2: Compare All 4 Profiles Bar Chart -->
    <div class="card">
      <div class="section-head">
        <h2 id="compareTitle">Compare Profiles in Vlog (Normal)</h2>
        <span>Click any bar to load it</span>
      </div>
      <div class="rank-list" id="profileBars"></div>
      <div style="display:flex;flex-wrap:wrap;gap:14px;margin-top:14px;font-size:0.75rem;color:var(--muted);">
        <span style="display:inline-flex;align-items:center;gap:6px;"><i class="swatch" style="background:var(--wait-purple)"></i>Wait / Guard</span>
        <span style="display:inline-flex;align-items:center;gap:6px;"><i class="swatch" style="background:var(--motor-blue)"></i>Lens Motor</span>
        <span style="display:inline-flex;align-items:center;gap:6px;"><i class="swatch" style="background:var(--settle-amber)"></i>Frame Settle &amp; Retries</span>
        <span style="display:inline-flex;align-items:center;gap:6px;"><i class="swatch" style="background:var(--af-green)"></i>Lock Confirm</span>
      </div>
    </div>
  </section>

  <!-- Chart 3: Why Step 2 Feels Faster & Smoother Than Step 3 -->
  <section class="card">
    <div class="section-head">
      <h2>Why Step 2 Feels 3&times; Faster Per Move Than Step 3 (EF 50mm f/1.8 STM)</h2>
      <span>Measured on camera across __CMD_TOTAL__ physical commands</span>
    </div>
    <div class="step-compare">
      <div class="motor-box">
        <div style="display:flex;justify-content:space-between;align-items:center;">
          <strong>Step 2 Micro-Move <span class="badge-mini s2" style="margin-left:6px;">Vlog &amp; All Cinematic</span></strong>
          <span style="font-family:var(--mono);font-weight:800;color:var(--af-green);">136 ms / move</span>
        </div>
        <div class="motor-meter">
          <div style="width:19.1%;background:var(--motor-blue);" title="78 ms lens_focus()"></div>
          <div style="width:14.2%;background:var(--settle-amber);" title="58 ms frame settle"></div>
        </div>
        <div class="kpi-desc"><strong>78 ms</strong> lens motor + <strong>58 ms</strong> frame settle (+0.34 ms VRAM read). Smooth focus pulls without sudden jumps.</div>
      </div>

      <div class="motor-box">
        <div style="display:flex;justify-content:space-between;align-items:center;">
          <strong>Step 3 Coarse Move <span class="badge-mini s3" style="margin-left:6px;">Subject / Movement / Static</span></strong>
          <span style="font-family:var(--mono);font-weight:800;color:var(--guard-red);">409 ms / move</span>
        </div>
        <div class="motor-meter">
          <div style="width:85.8%;background:var(--guard-red);" title="351 ms lens_focus()"></div>
          <div style="width:14.2%;background:var(--settle-amber);" title="58 ms frame settle"></div>
        </div>
        <div class="kpi-desc"><strong>351 ms</strong> blocking lens call (4.5&times; slower motor time) + <strong>58 ms</strong> settle. Used only when sharpness drops below 50% in non-Vlog presets.</div>
      </div>
    </div>
  </section>

  <!-- ADVANCED MODE ONLY: Real Camera Log Telemetry + All 32 Presets Table -->
  <section class="adv-only" id="advTelemetrySection" hidden>
    <div class="adv-banner" style="margin-bottom:18px;">
      <div><strong>Advanced Telemetry Active</strong> — Showing measured camera log distributions (<code>SMTH054..069</code>), background scan durations, and all 32 preset combinations.</div>
      <span style="font-family:var(--mono);font-size:0.77rem;color:#fde68a;">Safety Timeout: 8,000 ms | Neutral Backoff (&ge;3x): 2,000 ms</span>
    </div>

    <div class="charts-grid" style="margin-bottom:18px;">
      <div class="card">
        <div class="section-head">
          <h2>Measured Episode Breakdown (Camera Logs)</h2>
          <span>Real medians from SMTH054..069</span>
        </div>
        <div class="rank-list">
          <div class="phase-item">
            <div class="phase-item-top"><span>CONVERGED (n=__CONV_N__, med 4 cmds)</span><span class="phase-ms">__CONV_MED__ ms</span></div>
            <div class="rank-track" style="margin:7px 0 4px;">
              <div class="rank-seg" style="width:__CONV_LPCT__%;background:var(--motor-blue);"></div>
              <div class="rank-seg" style="width:__CONV_WPCT__%;background:var(--settle-amber);"></div>
            </div>
            <div class="phase-sub">__CONV_LPCT__% physical <code>lens_focus()</code> (__CONV_LMED__ ms) vs __CONV_WPCT__% settle, retries &amp; 2&times;50ms peak confirm (__CONV_WMED__ ms).</div>
          </div>

          <div class="phase-item">
            <div class="phase-item-top"><span>SEARCH_LIMIT (n=__LIM_N__, med __LIM_CMDS__ cmds)</span><span class="phase-ms">__LIM_MED__ ms</span></div>
            <div class="rank-track" style="margin:7px 0 4px;">
              <div class="rank-seg" style="width:__LIM_LPCT__%;background:var(--motor-blue);"></div>
              <div class="rank-seg" style="width:__LIM_WPCT__%;background:var(--settle-amber);"></div>
            </div>
            <div class="phase-sub">Followed by configurable <code>Episode Cooldown</code> (default 1,000 ms; 2,000 ms after 3 consecutive flat sweeps).</div>
          </div>

          <div class="phase-item">
            <div class="phase-item-top"><span>Frame Retries (22.9% of commands) &amp; VRAM Cost</span><span class="phase-ms">+57..60 ms</span></div>
            <div class="phase-sub">Flat plateau retry: <strong>__R_FLAT__%</strong> &bull; Spike (&gt;50% jump): <strong>__R_SPIKE__%</strong> &bull; Lighting shift: <strong>__R_LIGHT__%</strong> &bull; VRAM read: <strong>0.34 ms</strong> (BG OFF) / <strong>2.23 ms</strong> (BG ON).</div>
          </div>
        </div>
      </div>

      <div class="card">
        <div class="section-head">
          <h2>Learn Background &amp; Cooldown Reference</h2>
          <span>Pre-session &amp; inter-episode timers</span>
        </div>
        <div class="rank-list">
          <div class="phase-item">
            <div class="phase-item-top"><span>Quick Scan (1 plane, 0 moves)</span><span class="phase-ms">~5.0 s</span></div>
            <div class="phase-sub">5.0 s countdown to step out of frame; zero lens movement.</div>
          </div>
          <div class="phase-item">
            <div class="phase-item-top"><span>Standard Scan (7 planes, 12 Step-2 moves)</span><span class="phase-ms">~6.6 – 7.2 s</span></div>
            <div class="phase-sub">5.0 s countdown + 12 Step-2 calls (~78 ms) + 6&times;100 ms return pauses.</div>
          </div>
          <div class="phase-item">
            <div class="phase-item-top"><span>Full Scan (17 planes, 32 Step-2 moves)</span><span class="phase-ms">~9.1 – 10.5 s</span></div>
            <div class="phase-sub">5.0 s countdown + 32 Step-2 calls + 16&times;100 ms return pauses.</div>
          </div>
          <div class="phase-item">
            <div class="phase-item-top"><span>Code Note: <code>smoothaf_vlog_profile()</code> Gate</span><span class="phase-ms">0 vs 200..400 ms</span></div>
            <div class="phase-sub">In <code>Subject</code>, <code>Movement</code>, and <code>Static</code>, <code>Stable/Balanced/Fast</code> use 0 ms resume delay; <code>Cinematic</code> keeps 250 ms confirm + 750 ms drop shield everywhere.</div>
          </div>
        </div>
      </div>
    </div>

    <!-- All 32 Presets Matrix -->
    <div class="card">
      <div class="section-head">
        <h2>Complete 32-Preset Engineering Matrix</h2>
        <span>Click any row to preview in the viewfinder above &bull; Click headers to sort</span>
      </div>
      <div class="filter-bar">
        <select id="fltScenario" aria-label="Filter by Scenario">
          <option value="">All Scenarios (4)</option>
          <option value="Vlog">Vlog</option>
          <option value="Subject">Subject</option>
          <option value="Movement">Movement</option>
          <option value="Static">Static</option>
        </select>
        <select id="fltProfile" aria-label="Filter by Profile">
          <option value="">All Profiles (4)</option>
          <option value="Stable">Stable</option>
          <option value="Balanced">Balanced</option>
          <option value="Fast">Fast</option>
          <option value="Cinematic">Cinematic</option>
        </select>
        <select id="fltLighting" aria-label="Filter by Lighting">
          <option value="">All Lighting (2)</option>
          <option value="Normal">Normal</option>
          <option value="Low Light">Low Light</option>
        </select>
      </div>
      <div class="table-wrap">
        <table id="presetTable">
          <thead>
            <tr>
              <th data-k="scenario">Scenario</th>
              <th data-k="profile">Profile</th>
              <th data-k="lighting">Lighting</th>
              <th data-k="max_step" class="num">Step</th>
              <th data-k="budget" class="num">Budget</th>
              <th data-k="loss_pct" class="num">HOLD / Peak</th>
              <th data-k="pre_move_normal_ms" class="num">Wait Before Move</th>
              <th data-k="sudden_drop_guard_ms" class="num">Drop Shield</th>
              <th data-k="cmd_clean_ms" class="num">1 Move</th>
              <th data-k="reaction_plus_4cmd_mod_ms" class="num">Small Move</th>
              <th data-k="reaction_plus_4cmd_deep_ms" class="num">Deep Blur</th>
              <th data-k="far_mode">Far Focus</th>
              <th data-k="pre_far_delay_ms" class="num">Pre-Far + Far Max</th>
            </tr>
          </thead>
          <tbody></tbody>
        </table>
      </div>
    </div>
  </section>

  <div class="foot-note">
    Generated __GENERATED_AT__ &bull; SmoothAF Hardware Timing Model (Canon EOS 600D / 1.0.2 + EF 50mm f/1.8 STM). Switch between <strong>Simple</strong> and <strong>Advanced</strong> at top right.
  </div>
</div>

<script>
const PRESETS = __PRESETS_JSON__;
const HW = __HW_JSON__;
const CONSTS = __CONSTS_JSON__;

const state = {
  mode: 'simple',
  scenario: 'Vlog',
  profile: 'Cinematic',
  lighting: 'Normal',
  situation: 'moderate',
  cooldown: 1000,
  sortKey: 'scenario_idx',
  sortAsc: true,
  simTimer: null
};

function fmtMs(ms) {
  return ms >= 1000 ? (ms / 1000).toFixed(2) + ' s' : Math.round(ms) + ' ms';
}

function getActivePreset() {
  return PRESETS.find(p =>
    p.scenario === state.scenario &&
    p.profile === state.profile &&
    p.lighting === state.lighting
  ) || PRESETS[0];
}

function computeBreakdown(p, situation, cooldownMs) {
  const step3 = p.max_step === 3;
  const llExtra = p.low_light ? 2 : 0;
  if (situation === 'origin') {
    const wait = p.hold_detect_ms + p.saf_resume_delay_ms;
    const motor = 4 * HW.step2_med_ms;
    const settle = 4 * (HW.settle_med_ms + 14) + llExtra;
    return {
      caption: 'Already in Focus (Origin Peak — 4 AUTO Probe Checks)',
      segments: [
        { label: 'Wait to Confirm Blur', ms: wait, color: '#a78bfa', desc: p.hold_detect_ms + ' ms HOLD check + ' + p.saf_resume_delay_ms + ' ms profile cushion' },
        { label: '4x AUTO Probe (Step 2)', ms: motor, color: '#38bdf8', desc: 'Tests left & right around origin and returns to peak' },
        { label: 'Frame Settle & Retries', ms: settle, color: '#f59e0b', desc: 'Settled frame reads confirming both sides are worse' },
        { label: 'Origin Peak Confirm', ms: HW.converged_confirm_med_ms, color: '#22c55e', desc: 'Locks HOLD at origin without extra hill-climbing' }
      ]
    };
  }
  if (situation === 'moderate') {
    const wait = p.hold_detect_ms + p.saf_resume_delay_ms;
    const motor = 4 * HW.step2_med_ms;
    const settle = 4 * (HW.settle_med_ms + 14) + llExtra;
    const confirm = HW.converged_confirm_med_ms;
    return {
      caption: 'Total Time to Lock Focus (Small Move — 4 Cmds)',
      segments: [
        { label: 'Wait to Confirm Blur', ms: wait, color: '#a78bfa', desc: p.hold_detect_ms + ' ms HOLD check + ' + p.saf_resume_delay_ms + ' ms anti-hunting cushion' },
        { label: 'Lens Motor Moving', ms: motor, color: '#38bdf8', desc: '4 smooth Step-2 micro-moves (' + HW.step2_med_ms + ' ms each)' },
        { label: 'Frame Settle & Retries', ms: settle, color: '#f59e0b', desc: 'Waiting ~' + HW.settle_med_ms + ' ms per move for a clean video frame' },
        { label: 'Sharpness Lock Confirm', ms: confirm, color: '#22c55e', desc: '2 stationary checks before locking HOLD' }
      ]
    };
  }
  if (situation === 'reapproach') {
    const wait = p.hold_detect_ms + p.saf_resume_delay_ms;
    const motor = 6 * HW.step2_med_ms;
    const settle = 6 * (HW.settle_med_ms + 14) + llExtra;
    return {
      caption: 'Asymmetric Reversal + Re-approach (EF 50mm STM, 6 Cmds)',
      segments: [
        { label: 'Wait to Confirm Blur', ms: wait, color: '#a78bfa', desc: p.hold_detect_ms + ' ms HOLD check + ' + p.saf_resume_delay_ms + ' ms profile cushion' },
        { label: 'Climb + Reversal + Re-approach', ms: motor, color: '#38bdf8', desc: '5 search/reversal moves + 1 Step-2 forward re-approach' },
        { label: 'Frame Settle & Retries', ms: settle, color: '#f59e0b', desc: 'Saves +1,000 ms cooldown by recovering in the same episode' },
        { label: 'Sharpness Lock Confirm', ms: HW.converged_confirm_med_ms, color: '#22c55e', desc: '2 stationary checks before locking HOLD' }
      ]
    };
  }
  if (situation === 'sudden') {
    const shield = p.sudden_drop_guard_ms || p.hold_detect_ms;
    const wait = shield + p.saf_resume_delay_ms;
    const eachMotor = step3 ? HW.step3_med_ms : HW.step2_med_ms;
    const motor = 4 * eachMotor;
    const settle = 4 * (HW.settle_med_ms + 14) + llExtra;
    const confirm = HW.converged_confirm_med_ms;
    return {
      caption: 'Sudden Occlusion or Deep Blur (< 50% sharpness)',
      segments: [
        { label: p.sudden_drop_guard_ms ? 'Sudden-Drop Shield + Confirm' : 'Blur Detection Wait', ms: wait, color: '#f43f5e', desc: p.sudden_drop_guard_ms ? (p.sudden_drop_guard_ms + ' ms shield ignores hands/objects crossing the frame') : 'Reacts immediately without a sudden-drop delay' },
        { label: 'Lens Motor (Step ' + p.max_step + ')', ms: motor, color: '#38bdf8', desc: '4 moves at Step ' + p.max_step + ' (' + eachMotor + ' ms per call)' },
        { label: 'Frame Settle & Retries', ms: settle, color: '#f59e0b', desc: 'Post-move frame stabilization + retry allowance' },
        { label: 'Sharpness Lock Confirm', ms: confirm, color: '#22c55e', desc: 'Stationary confirmation before HOLD' }
      ]
    };
  }
  if (situation === 'limit') {
    const wait = p.hold_detect_ms + p.saf_resume_delay_ms;
    const totalCmds = 4 + p.budget;
    const motor = step3 ? (4 * HW.step3_med_ms + p.extreme_travel * HW.step3_med_ms + (p.budget - p.extreme_travel) * HW.step2_med_ms) : (totalCmds * HW.step2_med_ms);
    const settle = totalCmds * (HW.settle_med_ms + 14) + llExtra;
    return {
      caption: 'Search Limit Exhausted (4 AUTO + ' + p.budget + ' Local Cmds + Cooldown)',
      segments: [
        { label: 'Wait to Confirm Blur', ms: wait, color: '#a78bfa', desc: p.hold_detect_ms + ' ms HOLD check + ' + p.saf_resume_delay_ms + ' ms profile cushion' },
        { label: 'Full Budget Motor (' + totalCmds + ' cmds)', ms: motor, color: '#38bdf8', desc: 'Exhausts local search budget (hard cap 8,000 ms)' },
        { label: 'Frame Settle & Retries', ms: settle, color: '#f59e0b', desc: 'Post-move frame reads + ~22.9% retry overhead' },
        { label: 'Episode Cooldown', ms: cooldownMs, color: '#f43f5e', desc: 'Configurable wait (' + cooldownMs + ' ms) before next retry' }
      ]
    };
  }
  // Extreme defocus -> Pre-Far local retries + Far Focus recovery (typical 6 moves in Far)
  let cdSum = 0;
  for (let i = 1; i <= p.far_flat; i++) {
    cdSum += (i >= 3 ? CONSTS.neutral_backoff_ms : cooldownMs);
  }
  const preSweeps = p.far_flat * (step3 ? 1150 : 850);
  const farMoves = p.far_mode === 'Cinematic' ? 8 : 5;
  const farMotor = farMoves * (p.far_mode === 'Cinematic' ? HW.step2_med_ms : HW.step3_med_ms);
  const farSettle = farMoves * (HW.settle_med_ms + 14) + HW.converged_confirm_med_ms;
  return {
    caption: 'Extreme Flat Defocus -> Far Focus (' + p.far_mode + ')',
    segments: [
      { label: p.far_flat + 'x Local Probe Sweeps', ms: preSweeps, color: '#a78bfa', desc: 'Tests local focus ' + p.far_flat + 'x before authorizing long travel' },
      { label: 'Between-Episode Cooldowns', ms: cdSum, color: '#f43f5e', desc: 'Pauses between failed sweeps (' + cooldownMs + ' ms cooldown / 2000 ms 3rd backoff)' },
      { label: 'Far Focus Motor (' + p.far_mode + ')', ms: farMotor, color: '#38bdf8', desc: farMoves + ' progressive ' + (p.far_mode === 'Cinematic' ? 'Step-2' : 'Step-3') + ' recovery moves (budget up to ' + p.far_budget + ')' },
      { label: 'Settle & Peak Confirm', ms: farSettle, color: '#22c55e', desc: 'Frame stabilization and return-to-peak verification' }
    ]
  };
}

function buildVerdict(p) {
  const stepNote = p.max_step === 2
    ? 'Uses only smooth 78 ms Step-2 micro-moves (zero jarring Step-3 jumps).'
    : 'Uses fast Step 2 on small shifts, but switches to 351 ms Step 3 on deep blur.';
  const guardNote = p.sudden_drop_guard_ms >= 1500
    ? ' Waits 1.5 s on sudden drops so passing hands never ruin focus.'
    : p.sudden_drop_guard_ms >= 750
    ? ' Includes a 0.75 s shield against brief obstructions and head turns.'
    : ' Reacts in 0.20 s with no sudden-drop shield for maximum agility.';
  const llNote = p.low_light ? ' Low Light adds +3% HOLD tolerance and Edge Assist.' : '';
  return stepNote + guardNote + llNote;
}

function renderDonut(segments, total) {
  const svg = document.getElementById('donutSvg');
  const cx = 85, cy = 85, r = 62, stroke = 20;
  const circ = 2 * Math.PI * r;
  let offset = 0;
  const arcs = segments.filter(s => s.ms > 0).map(s => {
    const frac = s.ms / Math.max(1, total);
    const len = frac * circ;
    const dash = len + ' ' + (circ - len);
    const el = '<circle cx="' + cx + '" cy="' + cy + '" r="' + r + '" fill="none" stroke="' + s.color + '" stroke-width="' + stroke + '" stroke-dasharray="' + dash + '" stroke-dashoffset="' + (-offset) + '" transform="rotate(-90 ' + cx + ' ' + cy + ')"/>';
    offset += len;
    return el;
  }).join('');

  // Subtle camera aperture inner ring
  svg.innerHTML =
    '<circle cx="' + cx + '" cy="' + cy + '" r="' + r + '" fill="none" stroke="#222730" stroke-width="' + stroke + '"/>' +
    arcs +
    '<circle cx="' + cx + '" cy="' + cy + '" r="46" fill="#101317" stroke="#2b313b" stroke-width="1"/>' +
    '<text x="' + cx + '" y="' + (cy - 4) + '" text-anchor="middle" fill="#f8fafc" font-family="monospace" font-size="16" font-weight="800">' + fmtMs(total) + '</text>' +
    '<text x="' + cx + '" y="' + (cy + 14) + '" text-anchor="middle" fill="#9aa3b0" font-size="10" font-weight="600">TOTAL</text>';
}

function renderAll() {
  const p = getActivePreset();
  const bd = computeBreakdown(p, state.situation, state.cooldown);
  const total = bd.segments.reduce((acc, s) => acc + s.ms, 0);
  const waitMs = bd.segments[0].ms;
  const activeMs = total - waitMs;

  // Viewfinder HUD
  document.getElementById('vfStepBadge').textContent = p.max_step === 2 ? 'STEP 2 ONLY' : 'MAX STEP 3 / FINE 2';
  document.getElementById('vfFarBadge').textContent = 'FAR: ' + p.far_mode.toUpperCase() + ' (' + p.far_budget + ', ' + p.far_flat + 'x)';
  document.getElementById('hudPreset').textContent = p.scenario + ' / ' + p.profile + (p.low_light ? ' / Low' : '');
  document.getElementById('hudLoss').textContent = 'HOLD: ' + p.loss_pct + '% | PEAK: ' + p.peak_pct + '%';
  document.getElementById('hudCmds').textContent = 'BUDGET: ' + p.budget + ' (+4 AUTO)';
  document.getElementById('hudBar').style.width = Math.min(100, Math.round((p.loss_pct / 35) * 100)) + '%';
  document.getElementById('vfSituationCaption').textContent = bd.caption;
  document.getElementById('vfTotalTime').textContent = fmtMs(total);
  document.getElementById('vfSubSummary').textContent = fmtMs(waitMs) + ' wait + ' + fmtMs(activeMs) + ' active focus';
  document.getElementById('vfMetric').textContent = 'SAD • 50ms' + (p.low_light ? ' • EDGE' : '');

  // Control Hints & Verdict
  document.getElementById('lblScenarioHint').textContent = p.bg_supported ? 'Step 2 + Learn BG' : (p.max_step === 3 ? 'Allows Step 3' : 'Step 2 only');
  document.getElementById('lblProfileHint').textContent = p.saf_resume_delay_ms + ' ms confirm cushion';
  document.getElementById('lblLightHint').textContent = p.low_light ? '+3% HOLD & Edge Assist' : 'Center 64x64 ROI';
  document.getElementById('lblCdVal').textContent = state.cooldown + ' ms';
  document.getElementById('verdictText').textContent = buildVerdict(p);

  // 3 KPI Cards
  document.getElementById('kpiWaitVal').textContent = fmtMs(p.pre_move_normal_ms);
  document.getElementById('kpiWaitTag').textContent = p.sudden_drop_guard_ms ? ('Shield ' + fmtMs(p.sudden_drop_guard_ms)) : 'Instant Gate';
  document.getElementById('kpiWaitDesc').textContent = p.hold_detect_ms + ' ms blur check + ' + p.saf_resume_delay_ms + ' ms profile confirmation before moving the motor.';

  document.getElementById('kpiStepVal').textContent = p.cmd_clean_ms + ' ms';
  const stepTag = document.getElementById('kpiStepTag');
  stepTag.textContent = p.max_step === 2 ? 'Step 2 Only' : 'Step 3 Deep / Step 2 Mod';
  stepTag.className = 'badge-mini ' + (p.max_step === 2 ? 's2' : 's3');
  document.getElementById('kpiStepDesc').textContent = p.max_step === 2
    ? '78 ms STM motor call + 58 ms frame settle (~150 ms with occasional frame retries).'
    : '136 ms on small shifts (Step 2), or 409 ms on deep blur (351 ms Step 3 + 58 ms settle).';

  document.getElementById('kpiHoldVal').textContent = p.loss_pct + '% drop';
  document.getElementById('kpiHoldTag').textContent = 'Peak Tol ' + p.peak_pct + '%';
  document.getElementById('kpiHoldDesc').textContent = 'Stays locked in HOLD until contrast drops by ' + p.loss_pct + '%, preventing micro-hunting.';

  // Donut + Legend + Timeline
  document.getElementById('donutTotalLabel').textContent = total.toLocaleString() + ' ms (' + fmtMs(total) + ')';
  renderDonut(bd.segments, total);

  document.getElementById('phaseLegend').innerHTML = bd.segments.map(s => {
    const pct = Math.round((100 * s.ms) / Math.max(1, total));
    return '<div class="phase-item">' +
      '<div class="phase-item-top">' +
        '<span class="phase-name"><i class="swatch" style="background:' + s.color + '"></i>' + s.label + '</span>' +
        '<span class="phase-ms">' + fmtMs(s.ms) + ' (' + pct + '%)</span>' +
      '</div>' +
      '<div class="phase-sub">' + s.desc + '</div>' +
    '</div>';
  }).join('');

  document.getElementById('tlEndLabel').innerHTML = '0 ms &rarr; ' + fmtMs(total);
  document.getElementById('timelineBar').innerHTML = bd.segments.filter(s => s.ms > 0).map(s => {
    const pct = (100 * s.ms / Math.max(1, total)).toFixed(1);
    return '<div class="tl-seg" style="width:' + pct + '%;background:' + s.color + '" title="' + s.label + ': ' + fmtMs(s.ms) + '">' +
      (parseFloat(pct) >= 14 ? fmtMs(s.ms) : '') +
    '</div>';
  }).join('');
  document.getElementById('timelineTicks').innerHTML =
    '<span>0 ms (Blur starts)</span><span>' + fmtMs(Math.round(total / 2)) + '</span><span>' + fmtMs(total) + ' (HOLD Lock)</span>';

  // Chart 2: Compare All 4 Profiles in Current Scenario & Lighting
  document.getElementById('compareTitle').textContent = 'Compare All 4 Profiles in ' + state.scenario + ' (' + state.lighting + ')';
  const siblings = ['Fast', 'Balanced', 'Cinematic', 'Stable'].map(profName => {
    const item = PRESETS.find(x => x.scenario === state.scenario && x.profile === profName && x.lighting === state.lighting);
    const b = computeBreakdown(item, state.situation, state.cooldown);
    const tot = b.segments.reduce((a, s) => a + s.ms, 0);
    return { item, b, tot };
  });
  const maxSib = Math.max(...siblings.map(x => x.tot), 1);

  document.getElementById('profileBars').innerHTML = siblings.map(({ item, b, tot }) => {
    const sel = item.profile === state.profile ? ' selected' : '';
    const stClass = item.max_step === 2 ? 's2' : 's3';
    const segHtml = b.segments.map(s => {
      const w = (100 * s.ms / maxSib).toFixed(1);
      return '<div class="rank-seg" style="width:' + w + '%;background:' + s.color + '" title="' + s.label + ': ' + fmtMs(s.ms) + '"></div>';
    }).join('');
    return '<div class="rank-row' + sel + '" data-prof="' + item.profile + '">' +
      '<div class="rank-head">' +
        '<span class="rank-title">' + item.profile +
          '<span class="badge-mini ' + stClass + '">Step ' + item.max_step + '</span>' +
          '<span class="badge-mini">HOLD ' + item.loss_pct + '%</span>' +
        '</span>' +
        '<strong style="font-family:var(--mono);">' + fmtMs(tot) + '</strong>' +
      '</div>' +
      '<div class="rank-track">' + segHtml + '</div>' +
    '</div>';
  }).join('');

  document.querySelectorAll('#profileBars .rank-row').forEach(el => {
    el.addEventListener('click', () => {
      setProfile(el.dataset.prof);
    });
  });

  if (state.mode === 'advanced') {
    renderTable(p);
  }
}

function renderTable(activePreset) {
  const fs = document.getElementById('fltScenario').value;
  const fp = document.getElementById('fltProfile').value;
  const fl = document.getElementById('fltLighting').value;
  const rows = PRESETS.filter(x =>
    (!fs || x.scenario === fs) &&
    (!fp || x.profile === fp) &&
    (!fl || x.lighting === fl)
  ).slice().sort((a, b) => {
    const av = a[state.sortKey], bv = b[state.sortKey];
    if (typeof av === 'number' && typeof bv === 'number') return state.sortAsc ? av - bv : bv - av;
    return state.sortAsc ? String(av).localeCompare(String(bv)) : String(bv).localeCompare(String(av));
  });

  document.querySelector('#presetTable tbody').innerHTML = rows.map(r => {
    const isAct = r.id === activePreset.id ? ' class="active-row"' : '';
    const stBadge = r.max_step === 2 ? '<span class="badge-mini s2">2/2</span>' : '<span class="badge-mini s3">3/2</span>';
    return '<tr' + isAct + ' data-sc="' + r.scenario + '" data-pr="' + r.profile + '" data-li="' + r.lighting + '">' +
      '<td><strong>' + r.scenario + '</strong></td>' +
      '<td>' + r.profile + '</td>' +
      '<td>' + r.lighting + '</td>' +
      '<td class="num">' + stBadge + '</td>' +
      '<td class="num">' + r.budget + ' (+4)</td>' +
      '<td class="num">' + r.loss_pct + '% / ' + r.peak_pct + '%</td>' +
      '<td class="num">' + fmtMs(r.pre_move_normal_ms) + '</td>' +
      '<td class="num">' + (r.sudden_drop_guard_ms ? fmtMs(r.sudden_drop_guard_ms) : '0 ms') + '</td>' +
      '<td class="num">' + r.cmd_clean_ms + ' ms</td>' +
      '<td class="num">' + fmtMs(r.reaction_plus_4cmd_mod_ms) + '</td>' +
      '<td class="num">' + fmtMs(r.reaction_plus_4cmd_deep_ms) + '</td>' +
      '<td>' + r.far_mode + ' (' + r.far_budget + ', ' + r.far_flat + 'x)</td>' +
      '<td class="num">' + fmtMs(r.pre_far_delay_ms) + ' + ' + fmtMs(r.far_max_ms) + '</td>' +
    '</tr>';
  }).join('');

  document.querySelectorAll('#presetTable tbody tr').forEach(tr => {
    tr.addEventListener('click', () => {
      state.scenario = tr.dataset.sc;
      state.profile = tr.dataset.pr;
      state.lighting = tr.dataset.li;
      syncSegmentButtons();
      renderAll();
      document.querySelector('.camera-deck').scrollIntoView({ behavior: 'smooth', block: 'nearest' });
    });
  });
}

function syncSegmentButtons() {
  const map = {
    grpScenario: state.scenario,
    grpProfile: state.profile,
    grpLighting: state.lighting,
    grpSituation: state.situation,
    grpCooldown: String(state.cooldown)
  };
  Object.entries(map).forEach(([id, val]) => {
    document.querySelectorAll('#' + id + ' .seg-btn').forEach(btn => {
      btn.classList.toggle('active', btn.dataset.val === val);
    });
  });
}

function setProfile(prof) {
  state.profile = prof;
  syncSegmentButtons();
  renderAll();
}

function bindGroup(id, key, isInt) {
  document.querySelectorAll('#' + id + ' .seg-btn').forEach(btn => {
    btn.addEventListener('click', () => {
      state[key] = isInt ? parseInt(btn.dataset.val, 10) : btn.dataset.val;
      syncSegmentButtons();
      renderAll();
    });
  });
}

function setMode(mode) {
  state.mode = mode;
  const adv = mode === 'advanced';
  document.getElementById('btnModeSimple').classList.toggle('active', !adv);
  document.getElementById('btnModeSimple').setAttribute('aria-selected', String(!adv));
  document.getElementById('btnModeAdv').classList.toggle('active', adv);
  document.getElementById('btnModeAdv').setAttribute('aria-selected', String(adv));
  document.querySelectorAll('.adv-only').forEach(el => { el.hidden = !adv; });
  renderAll();
}

// Live Viewfinder Focus Lock Animation
document.getElementById('btnSimulate').addEventListener('click', () => {
  if (state.simTimer) {
    clearTimeout(state.simTimer);
    state.simTimer = null;
  }
  const p = getActivePreset();
  const bd = computeBreakdown(p, state.situation, state.cooldown);
  const reticle = document.getElementById('vfReticle');
  const hudState = document.getElementById('hudState');
  const statusTxt = document.getElementById('vfStatusText');
  const tally = document.getElementById('vfTally');
  const confirmDot = document.getElementById('vfConfirmDot');
  const btnTxt = document.getElementById('btnSimText');

  // Scale down real duration slightly if > 3s so preview stays snappy while proportional
  const realTotal = bd.segments.reduce((a, s) => a + s.ms, 0);
  const scale = realTotal > 2600 ? 2600 / realTotal : 1;

  const steps = [
    { cls: 'sim-wait', hud: 'BLUR WAIT', status: 'CHECKING BLUR...', color: '#a78bfa', dur: bd.segments[0].ms * scale },
    { cls: 'sim-move', hud: 'MOVING', status: 'DRIVING LENS (STEP ' + p.max_step + ')', color: '#38bdf8', dur: bd.segments[1].ms * scale },
    { cls: 'sim-settle', hud: 'SETTLING', status: 'FRAME SETTLE & CONFIRM', color: '#f59e0b', dur: (bd.segments[2].ms + (bd.segments[3] ? bd.segments[3].ms : 0)) * scale },
    { cls: 'sim-lock', hud: 'HOLD', status: 'LV • AF LOCKED (' + fmtMs(realTotal) + ')', color: '#22c55e', dur: 0 }
  ];

  let idx = 0;
  confirmDot.style.opacity = '0.2';
  btnTxt.textContent = 'Focusing...';

  function nextStep() {
    const st = steps[idx];
    reticle.className = 'vf-center ' + st.cls;
    hudState.textContent = st.hud;
    hudState.style.color = st.color;
    statusTxt.textContent = st.status;
    tally.style.background = st.color;
    tally.style.boxShadow = '0 0 8px ' + st.color;
    if (idx < steps.length - 1) {
      idx++;
      state.simTimer = setTimeout(nextStep, Math.max(180, st.dur));
    } else {
      confirmDot.style.opacity = '1';
      btnTxt.textContent = 'Preview Focus Lock';
      state.simTimer = null;
    }
  }
  nextStep();
});

document.getElementById('btnModeSimple').addEventListener('click', () => setMode('simple'));
document.getElementById('btnModeAdv').addEventListener('click', () => setMode('advanced'));

bindGroup('grpScenario', 'scenario', false);
bindGroup('grpProfile', 'profile', false);
bindGroup('grpLighting', 'lighting', false);
bindGroup('grpSituation', 'situation', false);
bindGroup('grpCooldown', 'cooldown', true);

['fltScenario', 'fltProfile', 'fltLighting'].forEach(id =>
  document.getElementById(id).addEventListener('change', () => renderTable(getActivePreset()))
);

document.querySelectorAll('#presetTable th[data-k]').forEach(th => {
  th.addEventListener('click', () => {
    const k = th.dataset.k;
    if (state.sortKey === k) state.sortAsc = !state.sortAsc;
    else { state.sortKey = k; state.sortAsc = true; }
    renderTable(getActivePreset());
  });
});

renderAll();
</script>
</body>
</html>
"""


def render_html(presets: list[dict], hw: dict, consts: dict[str, int]) -> str:
    generated_at = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
    replacements = {
        "__PRESETS_JSON__": json.dumps(presets, ensure_ascii=True),
        "__HW_JSON__": json.dumps(hw, ensure_ascii=True),
        "__CONSTS_JSON__": json.dumps(consts, ensure_ascii=True),
        "__GENERATED_AT__": generated_at,
        "__CMD_TOTAL__": f"{hw['recent_cmds_total']:,}",
        "__CONV_N__": str(hw["converged_n"]),
        "__CONV_MED__": str(hw["converged_med_ms"]),
        "__CONV_LPCT__": str(hw["converged_lens_pct"]),
        "__CONV_WPCT__": str(hw["converged_wait_pct"]),
        "__CONV_LMED__": str(hw["converged_lens_med_ms"]),
        "__CONV_WMED__": str(hw["converged_wait_med_ms"]),
        "__LIM_N__": str(hw["limit_n"]),
        "__LIM_CMDS__": str(hw["limit_cmds_med"]),
        "__LIM_MED__": str(hw["limit_med_ms"]),
        "__LIM_LPCT__": str(hw["limit_lens_pct"]),
        "__LIM_WPCT__": str(hw["limit_wait_pct"]),
        "__R_FLAT__": str(hw["retry_flat_pct"]),
        "__R_SPIKE__": str(hw["retry_spike_pct"]),
        "__R_LIGHT__": str(hw["retry_light_pct"]),
    }
    out = HTML_TEMPLATE
    for token, val in replacements.items():
        out = out.replace(token, val)
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-o", "--output", type=pathlib.Path, default=DEFAULT_OUT,
                        help=f"Output HTML file path (default: {DEFAULT_OUT})")
    args = parser.parse_args()

    consts = load_source_constants()
    hw = collect_hardware_metrics()
    presets = [
        compute_preset(s_idx, p_idx, l_idx, consts)
        for s_idx in range(len(SCENARIOS))
        for p_idx in range(len(PROFILES))
        for l_idx in range(len(LIGHTINGS))
    ]
    out_path = args.output if args.output.is_absolute() else (ROOT / args.output)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(render_html(presets, hw, consts), encoding="utf-8")
    print(f"Preset timing report written ({len(presets)} presets): {out_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
