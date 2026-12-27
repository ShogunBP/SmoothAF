#!/usr/bin/env python3
"""Leitor de sessões AF em TSV. Forneça os arquivos na ordem de gravação."""
import argparse
from collections import Counter
from pathlib import Path
from statistics import median

RESULTS = ("NONE", "IMPROVED", "WORSE", "UNCERTAIN", "CONVERGED", "TIMEOUT",
           "BLOCKED", "LENS_FAILED", "NO_IMPROVEMENT", "CANCELLED", "NO_MOVEMENT",
           "SEARCH_LIMIT", "DRY_RUN", "BEST_RECOVERED", "BEST_NOT_RECOVERED")
TRACK = ("OUTRO", "WAIT SCENE", "HOLD", "ACQ LIMIT", "SAFETY PAUSE")


def label(values, code):
    return values[code] if 0 <= code < len(values) else str(code)


def analyze(paths):
    warnings = []
    session = False
    starts = ends = sessions = 0
    episode = None
    commands = []
    for path in paths:
        with path.open("rb") as log:
            for number, raw in enumerate(log, 1):
                where = f"{path.name} linha {number}"
                try:
                    fields = raw.decode("ascii").strip().split("\t")
                    if len(fields) != 9 or not raw.endswith(b"\n"):
                        raise ValueError
                    ts, event, eid = int(fields[0]), fields[1], int(fields[2])
                    data = list(map(int, fields[3:]))
                except ValueError:
                    warnings.append(f"{where} inválida ou incompleta")
                    continue
                if event == "SESSION_START":
                    if session:
                        warnings.append(f"{where} nova sessão sem SESSION_END anterior")
                    session, episode, starts, ends = True, None, 0, 0
                    sessions += 1
                    steps_total, probes, results = Counter(), Counter(), Counter()
                    lighting_retries = spike_retries = far_starts = 0
                    print(f"Sessão {sessions}  build {data[0] & 0xffffffff:08x}  "
                          f"limite {data[2]}  AUTO {data[3]}  timeout {data[1]} ms")
                elif event == "SESSION_END":
                    if not session or episode is not None or starts != ends or ends != data[2]:
                        warnings.append(f"{where} sessão ou episódios incompletos")
                    print(f"Fim da sessão  {data[1]} ms  {ends} episódios  motivo {data[0]}")
                    if session:
                        for step in sorted(steps_total):
                            print(f"  Step {step}  {steps_total[step]} comandos  "
                                  f"{probes[step]} sondagens AUTO")
                        print(f"  Convergências {results[4]}  limites {results[11]}  "
                              f"releituras por luz {lighting_retries}  picos {spike_retries}  Far Focus {far_starts}")
                    if data[3] or data[4]:
                        warnings.append(f"Contadores acumulados de perdas {data[3]}, contenção {data[4]}")
                    session, episode = False, None
                elif event == "EPISODE_START":
                    if not session or episode is not None:
                        warnings.append(f"{where} início sem sessão ou episódio anterior aberto")
                    starts += 1
                    episode, baseline, commands = eid, data[1], []
                elif event == "PRESET":
                    print(f"  Seleção preset {label(('Vlog', 'Subject', 'Movement', 'Static'), data[0])} / "
                          f"{label(('Stable', 'Balanced', 'Fast', 'Cinematic'), data[1])} / "
                          f"{label(('Normal', 'Low Light'), data[2])}  pico {data[3]}% HOLD {data[4]}% "
                          f"travel/budget {str(data[5] >> 16) + '/' + str(data[5] & 65535) if data[5] >= 0 else 'N/A (Classic)'}")
                elif event == "PRESET_CONTEXT":
                    print(f"  Contexto: controlador={data[0]} adaptativo={data[1]} métrica={label(('SAD', 'Laplacian'), data[2])} preset={'igual' if data[3] else 'personalizado'} pendente={data[4]} operação={data[5]}")
                elif event == "AF_CONFIG":
                    controller = "Smart AF" if data[1] else label(
                        ("Current Vlog", "Legacy HC", "Adaptive HC", "Normal AF"), data[0])
                    print(f"  EP {eid}  {controller}  {label(('SAD', 'Laplacian'), data[2])}  "
                          f"intervalo {data[3]} ms  estabilização {data[4]} ms  passo inicial {data[5]}")
                elif event == "AF_TUNING":
                    print(f"  EP {eid}  tolerância {data[0]}%  perda HOLD {data[1]}%  "
                          f"passos {data[2]}..{data[3]}  Far modo {label(('OFF', 'Fast', 'Cinematic'), data[4])}  ROI {data[5]}")
                elif event in ("HOLD_ENTER", "HOLD_EXIT"):
                    state = label(("OFF", "inicial", "estável", "possível desfoque", "incerto"), data[3])
                    print(f"  {ts} ms  EP {eid}  {event}  score {data[0]}  ref {data[1]}  média {data[2]}  monitor {state}  luz {data[4]}  ROI {data[5]}")
                elif event in ("HOLD_RECHECK", "REFOCUS_CANCEL"):
                    print(f"  {ts} ms  EP {eid}  {event}  score {data[0]}  ref {data[1]}  média {data[2]}  perda {data[3]}%  luz {data[4]}")
                elif event == "HOLD_HISTORY":
                    count = min(4, max(0, data[4]))
                    print(f"  EP {eid}  histórico antes da saída {data[4-count:4]}  perda {data[5]}%")
                elif event == "STEP_REASON":
                    print(f"  EP {eid}  sondagem {data[0]}  score {data[1]}  ref {data[2]}  aproximação {data[4]}  limites {data[5]}")
                elif event == "FAR_REASON":
                    print(f"  EP {eid}  Far por {label(('score baixo','limite anterior (legado)','perda severa confirmada'), data[0])}  score {data[1]}  ref {data[2]}")
                elif event == "BACKGROUND_SCAN":
                    print(f"  Fundo: habilitado {data[0]}, scan status {data[1]}, planos {data[2]}/{data[3]}, resolução {data[4]}x{data[5]}")
                elif event == "SAMPLE_TIMING":
                    print(f"  EP {eid}  timing Step {data[4]} score {data[0]} medição {data[1]} ms retorno+amostra {data[2]} ms lente {data[3]} ms fase {data[5]}")
                elif event == "FAR_GATE":
                    print(f"  EP {eid}  Far decisão {label(('rejeitado','score baixo','perda severa'), data[0])}  score {data[1]} ref {data[2]} válida {data[3]} tentativas {data[4]} modo {data[5]}")
                elif event == "FAR_PROGRESS":
                    print(f"  EP {eid}  Far fase {data[0]} comandos {data[1]} score {data[2]} melhor {data[3]} posição {data[4]} resultado {data[5]}")
                elif event == "BACKGROUND_MATCH":
                    print(f"  {ts} ms  fundo {data[0]}%  plano {data[1]}  alvo {data[2]}  ausente {data[3]}  aproximação {data[4]}  posição {data[5]}")
                elif event == "ROI_CHANGE":
                    print(f"  {ts} ms  ROI {data[0]} → {data[1]}  origem {data[2]},{data[3]}")
                elif event in ("TARGET_LOST", "TARGET_RETURN"):
                    print(f"  {ts} ms  {event}  região {data[2]}  fundo {data[3]}%")
                elif event == "FAR_START" and session:
                    far_starts += 1
                    print(f"  EP {eid}  Far Focus iniciado  score {data[0]}  limites seguidos {data[1]}")
                elif event == "TRACKING":
                    print(f"  {ts} ms  {label(TRACK, data[0])}  score {data[1]}  referência {data[2]}")
                elif event in ("TIMEOUT", "LIMIT", "BLOCKED", "CANCELLED", "SAFETY_PAUSED",
                               "ENVIRONMENTAL", "MOVIE_GATE_REJECT", "WRITE_ERROR"):
                    print(f"  {ts} ms  EP {eid}  {event}  {data}")
                    if event == "WRITE_ERROR":
                        warnings.append(f"{where} falha de escrita")
                elif event == "COMMAND":
                    if episode != eid:
                        warnings.append(f"{where} comando sem episódio (verifique Focus Test)")
                        continue
                    if session:
                        steps_total[data[2]] += 1
                    commands.append(dict(ts=ts, lens=data[3], step=data[1] * data[2],
                                         sample=None, retry=0, failed=False))
                elif event in ("MEASUREMENT", "SAMPLE_RETRY", "COMMAND_ORIGIN"):
                    if episode != eid or not commands:
                        continue
                    cmd = commands[-1]
                    if event == "COMMAND_ORIGIN":
                        cmd["failed"] = data[4] == 0
                        if session and data[1] == 2:
                            probes[data[3]] += 1
                    elif event == "SAMPLE_RETRY":
                        cmd["retry"] += 1
                        if session and data[2] == 1:
                            lighting_retries += 1
                        elif session and data[2] == 2:
                            spike_retries += 1
                        cmd["sample"] = None
                    elif cmd["sample"] is None and data[4] and data[5]:
                        cmd["sample"] = (ts - cmd["ts"]) & 0xffffffff
                elif event == "EPISODE_END":
                    if episode != eid:
                        warnings.append(f"{where} final sem início correspondente")
                        continue
                    ends += 1
                    if session:
                        results[data[0]] += 1
                    episode = None
                    if len(commands) != data[5]:
                        warnings.append(f"EP {eid} com {len(commands)} comandos registrados e "
                                        f"{data[5]} contabilizados, confira rejeições da lente")
                    lens = [c["lens"] for c in commands]
                    samples = [c["sample"] for c in commands if c["sample"] is not None]
                    steps = " ".join(f"{c['step']:+d}" for c in commands)
                    print(f"EP {eid}  {label(RESULTS, data[0])}  inicial {baseline}  "
                          f"melhor {data[1]}  final {data[3]}  passos [{steps}]")
                    if commands:
                        wait = f"{median(samples):g} ms" if samples else "sem dados"
                        print(f"  Medianas  lente {median(lens):g} ms  retorno até amostra {wait}  "
                              f"releituras {sum(c['retry'] for c in commands)}  "
                              f"sem amostra {len(commands)-len(samples)}  "
                              f"rejeitados {sum(c['failed'] for c in commands)}")
    if session:
        warnings.append("Falta SESSION_END")
    if not sessions:
        warnings.append("Nenhuma sessão AF com SESSION_START")
    for warning in warnings:
        print(f"AVISO  {warning}")
    return int(bool(warnings))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=Path)
    try:
        raise SystemExit(analyze(parser.parse_args().logs))
    except OSError as exc:
        parser.error(str(exc))
