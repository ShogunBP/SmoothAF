# SmoothAF

**Enfoque rápido. Movimiento mínimo.**

**Idiomas:** [English](README.md) · [Português (BR)](README.pt-BR.md) · Español

> **Estado:** Módulo experimental de autoenfoque por contraste para **Canon EOS 600D / Rebel T3i** (Firmware **1.0.2**, **Magic Lantern Legacy Lua Fix**), probado físicamente con el objetivo **Canon EF 50mm f/1.8 STM**. Versión final promovida: [`v1.0`](artifacts/versions/v1.0/ARTIFACT_METADATA.md) (`artifacts/VERSION = 1`), con mejoras activas en `main` (menú Simple/Advanced, matriz de 32 presets, perfiles `Vlog` y `Cinematic` exclusivamente en Step 2, `Far Focus` independiente, `Learn Background`, re-aproximación por reversión asimétrica en el 50mm STM, `Episode Cooldown` configurable y registro opcional en RAM/FIO).

- [Informe Interactivo de Velocidad y Tiempos de Presets (HTML)](docs/preset-timing-report.html)
- [Instalación y Recuperación STOP/PANIC](INSTALL.md) · [Limitaciones Conocidas](KNOWN_ISSUES.md) · [Changelog](CHANGELOG.md)
- [Arquitectura](docs/ARCHITECTURE.md) · [Pruebas y Validación](docs/TESTING.md) · [Desarrollo](docs/DEVELOPMENT.md) · [Política de Artifacts](docs/ARTIFACTS_POLICY.md)
- Guías Adicionales (PT-BR): [Vlog y Learn Background](docs/VLOG-TRACKING.md) · [Logs en RAM y SD](docs/SmoothAF-logs.md) · [Archivo Interno (`docs/dev/`)](docs/dev/README.md)

---

## Descripción General

SmoothAF es un módulo experimental de autoenfoque por contraste para Magic Lantern LiveView. Mide la nitidez dentro de una región limitada de 64×64 UYVY/YUV422 (`SAD` por defecto en los presets, con `Laplacian` seleccionable manualmente) y ejecuta episodios de enfoque acotados sin modificar `AUTOEXEC.BIN`, el firmware de Canon ni el funcionamiento interno nativo del objetivo.

La seguridad es conservadora por diseño:

- `Enable` siempre vuelve a `OFF` al cargar el módulo; no se inicia ninguna tarea ni se envía ningún comando al objetivo al arrancar.
- El movimiento físico requiere activación manual (`Monitoring`: 1.ª pulsación = monitor pasivo, 2.ª = AF armado, 3.ª = apagado) o autorización explícita durante grabación H.264 normal. La grabación RAW/custom y otros controladores AF de Canon permanecen bloqueados.
- Cada búsqueda impone presupuestos máximos de comandos, un tiempo límite de seguridad de 8.000 ms, `STOP` cooperativo y propiedad exclusiva de una sola tarea.

---

## Características Principales

- **Menú Simple / Advanced y Matriz de 32 Presets:** Selección independiente de **Preset** (`Vlog`, `Subject`, `Movement`, `Static`), **AF Profile** (`Stable`, `Balanced`, `Fast`, `Cinematic`) y **Lighting** (`Normal`, `Low Light`), con indicadores dinámicos `*` (personalizado) y `PENDING`.
- **Perfiles `Vlog` y `Cinematic` solo en Step 2:** Todos los presets `Vlog` (`Stable`, `Balanced`, `Fast`, `Cinematic`) y todos los escenarios en `Cinematic` fijan `Max Step = 2`, `Medium Step = 2` y `Fine Step = 2`, evitando saltos lentos y bruscos de Step 3 (`~351 ms` frente a `~78 ms` de Step 2 en el EF 50mm f/1.8 STM).
- **`Far Focus` Independiente (`OFF`, `Fast`, `Cinematic`):**
  - `Cinematic` (predeterminado en `Vlog` y todos los perfiles `Cinematic`): recuperación progresiva solo con Step 2 (`Far Budget = 16` por defecto, configurable `4..24`).
  - `Fast` (`Subject`/`Movement`/`Static` en `Stable`/`Balanced`/`Fast`): búsqueda gruesa con Step 3 + ajuste fino con Step 2 (`Far Budget = 8` por defecto).
  - Activado únicamente ante señal realmente baja, pérdida severa de referencia o `Far Flat Retry` configurable (`OFF`, `1x`, `2x`, `3x`).
- **Corrección de Reversión Asimétrica en el EF 50mm f/1.8 STM:** Incluye `Peak Tolerance %` (acepta cresta suave sin reversión innecesaria), continuación tras `BRACKET` y una re-aproximación en la dirección original (`reapproach_active`) cuando una reversión salta más allá del pico peor que el sobrepaso previo.
- **`Learn Background` y Mapa de Enfoque en LiveView (`Vlog`):** Escaneo del fondo vacío en cuadrícula 9×7 (`Quick` 1 plano / `Standard` 7 planos / `Full` 17 planos) con rechazo de deriva de exposición, preservación parcial ante tope mecánico, prioridad al sujeto central y superposición `ROI` / `Edges` / `Tracking`.
- **`Timing` y `Episode Cooldown` Configurables:** Ajuste independiente de `Sample Int` (`50..1000 ms`), `Post-Move Settle` (`50 / 80 / 120 ms`) y `Episode Cooldown` (`1000 / 750 / 500 / 300 / 200 ms`, `1000 ms` por defecto para evitar hunting).
- **`AF Logging` Estructurado:** `OFF`, `RAM Only` (exportable mediante `Save RAM Log`), `Auto Save`, `Diagnostic` o `Custom` mediante buffer circular MPSC en RAM (256 registros) y tarea FIO dedicada (`ML/LOGS/SMTHnnn.LOG`), además de `tools/analisar_af.py`.
- **Simulador HTML de Menú e Informe de Tiempos:** Herramientas locales reproducibles (`tools/generate_menu.py` y `tools/generate_preset_timing_report.py`).

---

## Informe de Velocidad y Tiempos de los Presets

Panel interactivo completo con gráficos de fases, modo `Simple` vs `Advanced` y tabla de los **32 presets**:
👉 **[Abrir Informe Interactivo de Velocidad y Tiempos (`docs/preset-timing-report.html`)](docs/preset-timing-report.html)**

Para regenerarlo localmente en el directorio autorizado de informes (`artifacts/reports/preset-timing/preset-timing-report.html`):

```powershell
python -B tools/generate_preset_timing_report.py
```

### 1. En Qué Se Consume Cada Milisegundo (Canon EOS 600D / 1.0.2 + EF 50mm f/1.8 STM)

La siguiente tabla separa **mediciones reales de hardware** (`logs/SMTH000..069` y sesiones recientes del 29/12 `logs/SMTH054..069`) de las **reglas fijas del código C**.

| Componente / Fase | Latencia Medida en Hardware (SMTH054..069) | Regla en Código / Arquitectura |
|---|---|---|
| **`lens_focus()` Step 2** | **78 ms mediana** (89,7 ms media, IQR 71–111 ms, `n=7.484`; `80 ms` en los 70 logs `n=12.931`) | Llamada síncrona bloqueante; exclusiva de `Vlog` y todos los perfiles `Cinematic` |
| **`lens_focus()` Step 3** | **351 ms mediana** (346,0 ms media, `n=533`; `352 ms` en los 70 logs `n=2.165`) | **~4,5× más lenta** por llamada que Step 2; permitida en `Subject`/`Movement`/`Static` (`Stable`/`Balanced`/`Fast`) si `score < ref/2` |
| **Estabilización (`Settle`) + Lectura** | **58 ms mediana** (60,3 ms media, p90 74 ms, `n=8.004`) | Espera nominal de `50 ms` tras volver `lens_focus()`, comprobada en intervalos de `<= 20 ms` |
| **Ciclo de 1 Comando** | **~136 ms limpio** / **~150 ms amortizado** (Step 2)<br>**~409 ms limpio** / **~423 ms amortizado** (Step 3) | Motor + settle + lectura VRAM + tasa amortizada de `SAMPLE_RETRY` |
| **Relecturas (`SAMPLE_RETRY`)** | Plano **17,9%** (+57 ms med), Pico **3,7%** (+60 ms med), Luz **1,3%** (+59 ms med) en `8.017` cmds | Relectura adicional de `+50..100 ms` en meseta plana, salto `>50%` o cambio de luminancia `>=32` |
| **Lectura VRAM (`SAD`)** | BG OFF: **0 ms med / 0,34 ms media** (`n=382`)<br>BG ON: **2 ms med / 2,23 ms media** (`n=167`) | ROI 64×64 UYVY (`Edge Assist` lee 3 ventanas una sola vez al inicio si centro `SAD < 2048`) |
| **Confirmación de Pico (`HOLD`)** | **106 ms mediana** (último comando → `CONVERGED` `EPISODE_END`, `n=319`) | `CANDIDATE` requiere **2 lecturas estacionarias consecutivas** de 50 ms antes de fijar `HOLD` |
| **Episodio `CONVERGED` Real** | **795 ms mediana** (IQR 611–1.032 ms, mediana 4 cmds, `n=319`) | **432 ms (59,9%) `lens_focus()`** vs **293 ms (40,1%) settle + retries + confirmación** |
| **Episodio `SEARCH_LIMIT` Real** | **1.534 ms mediana** (mediana 9 cmds, `n=206`) | **48,2% `lens_focus()`** vs **51,8% settle + retries** |
| **Episodio `Far Focus` Real** | **796 ms mediana** (mediana 4 cmds, **456 ms** lente + **340 ms** espera/retries, `n=388`) | Activado por señal baja, pérdida severa (`< ref/2`) o `Far Flat Retry` (`1x/2x/3x`) |
| **Detección de Salida de `HOLD`** | **~150–200 ms** en intervalo de `50 ms` | 4 muestras inactivas consecutivas por debajo de `100 - HOLD Loss %` |
| **Cooldowns / Backoffs** | Post-convergencia: **100 ms**<br>`Episode Cooldown`: **1.000 ms** defecto (`200..1000 ms`)<br>Backoff neutro / adquisición: **2.000 ms** | Backoff neutro se activa con `neutral_limit_streak >= 3`; timeout rígido de episodio = **8.000 ms** |
| **Escaneo `Learn Background`** | `Quick`: **~5,0 s** (0 moves)<br>`Standard`: **~6,5–7,2 s** (12 Step 2)<br>`Full`: **~9,1–10,5 s** (32 Step 2) | Incluye cuenta regresiva fija de **5.000 ms** (`5 × 1.000 ms`) + pausas de retorno de `100 ms` |

### 2. Matriz Resumida de Velocidad y Tiempos (Los 32 Presets)

Todos los 32 presets comparten `Metric = SAD`, `Sample Int = 50 ms`, `Post-Move Settle = 50 ms`, `Fine Step = 2`, `Spike Filter = ON` y `Episode Cooldown = 1000 ms` (ajustable `200..1000 ms`).

**Modificador de Iluminación (`Normal` vs `Low Light`):**
- **`Normal` (`lighting = 0`):** `HOLD Loss %` base y `Edge Assist = OFF` (ROI central 64×64).
- **`Low Light` (`lighting = 1`):** **`+3%` de tolerancia en `HOLD Loss %`** y **`Edge Assist = ON`** (comprobación inicial única de 3 ventanas en ~1–2 ms si centro `SAD < 2048`).

| Escenario | Perfil | Step (Max/Fine) | Presupuesto (+4 AUTO) | Peak Tol / HOLD Loss (Normal \| Low Light) | Salida HOLD + `saf_resume` | Escudo Caída Brusca | 1 Cmd (Limpio / Amort.) | Blur-to-HOLD Modelado (4 Cmds: Mod \| Prof.) | Far Focus (Budget, Flat) | Retraso Pre-Far | Techo Far Focus |
|---|---|---:|---:|---:|---:|---:|---:|---:|---|---:|---:|
| **Vlog** | **Stable** | `2 / 2` | `8` (+4) | `7%` / `30%` \| `33%` | `200 + 400 ms` | `1.500 ms` | `136 / 150 ms` | `1,31 s` \| `1,31 s` | `Cinematic` (`16`, `3x`) | `~9,63 s` | `~2,51 s` |
| **Vlog** | **Balanced** | `2 / 2` | `8` (+4) | `5%` / `22%` \| `25%` | `200 + 200 ms` | `750 ms` | `136 / 150 ms` | `1,11 s` \| `1,11 s` | `Cinematic` (`16`, `2x`) | `~5,75 s` | `~2,51 s` |
| **Vlog** | **Fast** | `2 / 2` | `8` (+4) | `4%` / `14%` \| `17%` | `200 + 0 ms` | `0 ms` | `136 / 150 ms` | `0,91 s` \| `0,91 s` | `Cinematic` (`16`, `1x`) | `~2,88 s` | `~2,51 s` |
| **Vlog** | **Cinematic** | `2 / 2` | `8` (+4) | `5%` / `25%` \| `28%` | `200 + 250 ms` | `750 ms` | `136 / 150 ms` | `1,16 s` \| `1,16 s` | `Cinematic` (`16`, `2x`) | `~5,75 s` | `~2,51 s` |
| **Subject** | **Stable** | `3 / 2` | `8` (+4) | `7%` / `22%` \| `25%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0,91 s` \| `2,00 s` | `Fast` (`8`, `3x`) | `~16,18 s` | `~2,94 s` |
| **Subject** | **Balanced** | `3 / 2` | `8` (+4) | `5%` / `15%` \| `18%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0,91 s` \| `2,00 s` | `Fast` (`8`, `2x`) | `~10,12 s` | `~2,94 s` |
| **Subject** | **Fast** | `3 / 2` | `8` (+4) | `4%` / `12%` \| `15%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0,91 s` \| `2,00 s` | `Fast` (`8`, `1x`) | `~5,06 s` | `~2,94 s` |
| **Subject** | **Cinematic** | `2 / 2` | `8` (+4) | `5%` / `25%` \| `28%` | `200 + 250 ms` | `750 ms` | `136 / 150 ms` | `1,16 s` \| `1,16 s` | `Cinematic` (`16`, `2x`) | `~5,75 s` | `~2,51 s` |
| **Movement** | **Stable** | `3 / 2` | `10` (+4) | `7%` / `20%` \| `23%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0,91 s` \| `2,00 s` | `Fast` (`8`, `3x`) | `~17,90 s` | `~2,94 s` |
| **Movement** | **Balanced** | `3 / 2` | `10` (+4) | `5%` / `13%` \| `16%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0,91 s` \| `2,00 s` | `Fast` (`8`, `2x`) | `~11,26 s` | `~2,94 s` |
| **Movement** | **Fast** | `3 / 2` | `10` (+4) | `4%` / `10%` \| `13%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0,91 s` \| `2,00 s` | `Fast` (`8`, `1x`) | `~5,63 s` | `~2,94 s` |
| **Movement** | **Cinematic** | `2 / 2` | `10` (+4) | `5%` / `25%` \| `28%` | `200 + 250 ms` | `750 ms` | `136 / 150 ms` | `1,16 s` \| `1,16 s` | `Cinematic` (`16`, `2x`) | `~6,35 s` | `~2,51 s` |
| **Static** | **Stable** | `3 / 2` | `8` (+4) | `7%` / `26%` \| `29%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0,91 s` \| `2,00 s` | `Fast` (`8`, `3x`) | `~16,18 s` | `~2,94 s` |
| **Static** | **Balanced** | `3 / 2` | `8` (+4) | `5%` / `19%` \| `22%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0,91 s` \| `2,00 s` | `Fast` (`8`, `2x`) | `~10,12 s` | `~2,94 s` |
| **Static** | **Fast** | `3 / 2` | `8` (+4) | `4%` / `16%` \| `19%` | `200 + 0 ms`* | `0 ms`* | `409 / 423 ms` | `0,91 s` \| `2,00 s` | `Fast` (`8`, `1x`) | `~5,06 s` | `~2,94 s` |
| **Static** | **Cinematic** | `2 / 2` | `8` (+4) | `5%` / `25%` \| `28%` | `200 + 250 ms` | `750 ms` | `136 / 150 ms` | `1,16 s` \| `1,16 s` | `Cinematic` (`16`, `2x`) | `~5,75 s` | `~2,51 s` |

\* *Nota del código (`smoothaf_vlog_profile()`): en `Subject`, `Movement` y `Static`, los perfiles `Stable`/`Balanced`/`Fast` heredan histéresis de perfil 2 (`0 ms` de retardo en `saf_resume` y `0 ms` de escudo contra caída brusca), mientras que `Cinematic` conserva `250 ms` de confirmación y `750 ms` de escudo en todos los escenarios.*

---

## Compatibilidad, Instalación y Compilación

- **Objetivo validado:** Canon EOS 600D / Rebel T3i, Firmware `1.0.2`, Magic Lantern Legacy Lua Fix, objetivo EF 50mm f/1.8 STM.
- **Instalación:** Realiza una copia de seguridad de la tarjeta SD y copia `smoothaf.mo` manualmente a `ML/MODULES/smoothaf.mo` (ver [INSTALL.md](INSTALL.md)). Para desinstalar, apaga la cámara y elimina el archivo de la tarjeta.
- **Compilación y Pruebas (Docker + PowerShell):**

```powershell
.\build-smoothaf.ps1              # menú interactivo
.\build-smoothaf.ps1 -Build       # compilación ARM secuencial (OBS OFF)
.\build-smoothaf.ps1 -ArmVerify   # compilación ARM de verificación (OBS ON)
.\build-smoothaf.ps1 -TestOnly    # batería de pruebas C y Python en Docker
python -B tools/validate_artifacts.py
```

---

## Licencia y Agradecimientos

SmoothAF se integra con Magic Lantern Legacy. Las obligaciones de licencia y atribución de los componentes asociados deben revisarse antes de redistribuir ([docs/LICENSE-NOTES.md](docs/LICENSE-NOTES.md)). Referencias: [Magic Lantern](https://www.magiclantern.fm/) · [Repositorio Legacy](https://github.com/reticulatedpines/magiclantern_simplified) · [Issues](https://github.com/ShogunBP/SmoothAF/issues).
