# SmoothAF

[Guia atual de Vlog, Learn Background, Focus Map e AF Logging](docs/VLOG-TRACKING.md)

**Experimental** · [Revisão do AF contínuo, preset e testes na T3i](docs/AF-CONTINUO.md) · [Logs em RAM e exportação manual](docs/SmoothAF-logs.md)

**SmoothAF v0.8.0-beta.1 - Experimental pre-release**

**Fast focus. Minimal movement.**

SmoothAF is an experimental autofocus module for Magic Lantern, designed to achieve fast, accurate and smooth focusing with minimal lens movement. The v0.8.0-beta.1 release is validated only on the Canon EOS 600D / Rebel T3i target documented below; it aims to reduce focus hunting through efficient contrast detection, optimized focus control and lightweight algorithms without claiming compatibility with other cameras.

## Overview

SmoothAF performs single-shot contrast-based focus experiments in LiveView. It reads a bounded YUV422 region, scores image contrast, and uses a bounded hill-climbing search to probe focus direction. The module is conservative: no focus movement occurs while loading, activation is manual, and every search is limited.

This repository is an independently organized source distribution designed to integrate with a Magic Lantern Legacy Lua Fix tree. It does not replace Magic Lantern or its loader.

## Features

- Contrast autofocus using SAD and Laplacian metrics.
- Bounded hill-climbing search.
- Configurable Step Size.
- `Enable` remains off at module load; lens movement is always manual and bounded.
- Read-only periodic Vlog Monitor with SAD/Laplacian, ROI, blur, and performance counters.
- Movie Dry Run probe for normal H.264 recording; it never calls the lens adapter.
- Diagnostic measurement and one-step focus command.
- Runtime status plus one fixed-RAM telemetry record for score, timing, direction, step, state, error, and reason.
- Optional persistent structured logging with a fixed RAM ring and disabled-by-default FIO consumer; no physical SD validation is claimed.
- Reproducible host and ARM builds with Docker.

## Compatibility

Validated target:

- Canon EOS 600D / Rebel T3i.
- Canon firmware 1.0.2.
- Magic Lantern Legacy Lua Fix.
- Canon EF 50mm f/1.8 STM used in physical testing.

No compatibility claim is made for other cameras, firmware versions, Magic Lantern branches, or lenses.

## Installation

See [INSTALL.md](INSTALL.md) for the complete manual installation, checksum, backup, recovery and STOP/PANIC procedure. Make an SD-card backup first. Copy the verified release module manually to:

```text
ML/MODULES/smoothaf.mo
```

The Legacy loader accepts `.mo` files from `ML/MODULES` and derives the module name from the filename, so the renamed artifact must be named `smoothaf.mo`. Confirm that the module appears in the Magic Lantern module list before enabling it. This repository never copies files to the card automatically.

On failure, power the camera off, remove the module using a computer or card reader, and boot without it. Do not replace `AUTOEXEC.BIN`, firmware, or the loader.

## Building

Requirements:

- Windows PowerShell 5.1 or PowerShell 7.
- Docker Desktop with a running daemon.
- Docker Desktop with permission to build the `smoothaf-legacy-build:bookworm` image from `docker/Dockerfile`.
- A compatible Magic Lantern Legacy Lua Fix source tree for integration.
- The private `600D_102.SYM` file supplied separately by the camera owner. It is intentionally not tracked here.

From the repository root:

```powershell
.\build-smoothaf.ps1              # opens interactive menu (build, ARM verify, tests, promote, validate)
.\build-smoothaf.ps1 -Build       # non-interactive sequential release build (OBS OFF)
.\build-smoothaf.ps1 -ArmVerify   # non-interactive ARM verification release build (OBS ON)
.\build-smoothaf.ps1 -TestOnly    # run host tests only
.\build-smoothaf.ps1 -PromoteVersion [-FromRelease v0.01]
```

Running `.\build-smoothaf.ps1` without flags opens an interactive menu that asks which action to run and, when promoting a version, lists all valid clean releases eligible to become the next `v<major>.0`. The build creates the Docker image, runs the host tests with `-TestOnly`, copies the project into a temporary Legacy tree, generates module strings, builds the ARM module with `make clean all` (never `nodep`), checks dependencies, and computes SHA-256. The build never accesses an SD card or modifies a Magic Lantern tree permanently. Every ARM build is published sequentially under `artifacts/releases/v<major>.<seq>/` (e.g., `v0.01`, `v0.02`), and promotion writes the authorized clean release to `artifacts/versions/v<major>.0/` (tracked in Git) while advancing `artifacts/VERSION`.

## Usage

1. Load the module and confirm that no lens movement occurs during loading.
2. Confirm `Enable` is off.
3. Use `Focus Tests > Measure` for a read-only measurement.
4. Enable the module manually.
5. Use `Focus Tests > Focus Step` for one controlled step.
6. Set `Step Size` only after considering the tested-lens limitations.
7. Use `Focus Test` only after the single-step path is stable.
8. Read `Status` for score, timing, blocking reason, task result, and `lens_focus()` diagnostics.
9. Use `Stop` when needed. A synchronous lens command already in flight may finish.

Do not unload or reload the module while a task is active.

## Known Limitations

See [KNOWN_ISSUES.md](KNOWN_ISSUES.md) for the complete experimental-status, compatibility, Movie and recovery limitations.

- Physical tests with the Canon EF 50mm f/1.8 STM found Step Size 3 working and stopping automatically.
- Step Sizes 1 and 2 did not work in the recorded tests with that lens.
- The search can fail when the lens starts very far out of focus.
- `ACTIVE CONTINUOUS` is implemented as an explicitly experimental, bounded path; it is not stable, is not guaranteed to avoid hunting, and is not validated for normal use.
- Other cameras, firmware versions, and lenses are not validated.
- The module is experimental; static build validation does not prove runtime ABI compatibility or physical lens movement.
- `lens_focus()` returning success does not by itself prove physical movement.
- The v0.8.0-beta.1 continuous path remains experimental and must not be interpreted as stable or hunting-free.
- The recorded physical tests reported successful module loading, working menus and micro-adjustments, but did not recover large focus-distance changes reliably.
- Persistent logging and FIO export are optional, disabled by default, and not physically validated; runtime telemetry remains fixed-size RAM state.
- The recorded EF 50mm f/1.8 STM tests used Step Size 3; Step Sizes 1 and 2 did not work in those tests.
- Legacy HC and Adaptive HC results below are not a controlled same-scene comparison and do not establish that Adaptive HC is superior.

### Recorded physical observations

These observations were supplied for an EOS 600D / Rebel T3i with firmware 1.0.2, Magic Lantern Legacy Lua Fix, EF 50mm f/1.8 STM, Step Size 3 and the Laplacian metric. They are not a controlled comparison:

| Mode | Result | Score | Best | Mean | Time | Commands | Reversals |
|---|---|---:|---:|---:|---:|---:|---:|
| Legacy HC | Search Limit | 2677 | 2877 | 74 | 1381 ms | 3 | 1 |
| Adaptive HC | Search Limit | 3059 | 3087 | 55 | 2374 ms | 4 | 3 |

The module loaded on the camera, the menus worked and micro-adjustments were observed. Large changes in focus distance were not recovered reliably. These observations do not validate compatibility with other cameras, firmware, lenses or Legacy revisions.

## Roadmap

Possible future work, not implemented in this release:

- More systematic calibration across supported lenses.
- Better recovery and diagnostics for out-of-focus starting positions.
- Additional hardware validation across supported Legacy ports.
- Improved packaging and release automation.

## Contributing

Keep changes narrow and preserve the manual-activation and bounded-movement safety model. Run host tests and the full Docker build before submitting a change. Do not include SD-card backups, firmware dumps, private symbol tables, credentials, or personal build logs. Report the camera model, firmware, Magic Lantern revision, lens, Step Size, starting-focus condition, and exact diagnostic status when reporting a problem.

## License

SmoothAF is derived from code intended to integrate with Magic Lantern Legacy. License and attribution obligations for surrounding Magic Lantern APIs and copied or adapted components must be reviewed before redistribution. This repository does not add a new project license until those obligations are confirmed. See `docs/LICENSE-NOTES.md`.

## Acknowledgments

SmoothAF acknowledges the Magic Lantern project and its Legacy Lua Fix ecosystem. The module relies on Magic Lantern interfaces including menu registration, LiveView VRAM access, task creation, semaphores, and `lens_focus()`.

Useful references:

- [Magic Lantern](https://www.magiclantern.fm/)
- [Magic Lantern source repository](https://github.com/reticulatedpines/magiclantern_simplified)
- [SmoothAF issue tracker](https://github.com/ShogunBP/SmoothAF/issues)

### Simulador de menu

As novas releases incluem `smoothaf-menu.html`, gerado a partir do menu em
`src/smoothaf.c`. Abra o arquivo no navegador para navegar pelo menu e simular
os overlays. Valores iniciais, presets e estados são aproximados: o HTML não
controla a câmera nem mostra dados reais. Para gerar manualmente:

```sh
python -B tools/generate_menu.py caminho/para/smoothaf-menu.html
```

Ao promover uma release, o HTML daquela release é copiado sem regeneração.
Releases anteriores sem HTML podem ser promovidas normalmente, com aviso.
O simulador é incluído como anexo ao publicar uma versão no GitHub quando
estiver presente. Se a estrutura ou os limites no código mudarem, o gerador
pode exigir atualização e o build interromperá a geração da release.

### Diagnostico do gerenciador de builds

Cada execucao tenta gravar um registro em `artifacts/reports/build-logs/` (ou
no caminho equivalente dentro de `-ArtifactsRoot`). O caminho aparece no inicio.
O registro inclui mensagens e erros exibidos na sessao; revise seu conteudo
antes de compartilha-lo, pois pode conter caminhos locais e dados do repositorio.
Erros de comandos do GitHub indicam a etapa, codigo de saida e mensagem do CLI.
No menu interativo, a tela aguarda Enter apos consultar/publicar versoes ou
apresentar um erro. Em modo nao interativo, erros retornam codigo de saida 1.

O menu interativo possui a opção **[7] Gerar simulador HTML do menu**. Ela
não compila o módulo e grava uma nova prévia em `artifacts/reports/menu-preview/`,
com commit, indicador dirty quando aplicável, data e identificador no nome.
As releases novas geram sua própria cópia em `artifacts/releases/<tag>/smoothaf-menu.html`;
a promoção a copia para `artifacts/versions/<tag>/smoothaf-menu.html`.
Releases antigas sem esse arquivo não recebem uma cópia retroativa.

### Simple / Advanced menu

See [menu redesign and test report](docs/MENU-REDESIGN.md) for the scenario/profile/lighting matrix, monitoring workflow, persistence, and validation limits.
