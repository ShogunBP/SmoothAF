# SmoothAF

**Foco rápido. Movimento mínimo.**

**Idiomas:** [English](README.md) · Português (BR) · [Español](README.es.md)

> **Status:** Módulo experimental de autofoco por contraste para **Canon EOS 600D / Rebel T3i** (Firmware **1.0.2**, **Magic Lantern Legacy Lua Fix**), testado fisicamente com a **Canon EF 50mm f/1.8 STM**. Versão final promovida: [`v1.0`](artifacts/versions/v1.0/ARTIFACT_METADATA.md) (`artifacts/VERSION = 1`), com melhorias ativas na `main` (menu Simple/Advanced, matriz de 32 presets, perfis `Vlog` e `Cinematic` exclusivamente em Step 2, `Far Focus` independente, `Learn Background`, re-aproximação para reversão assimétrica na 50mm STM, `Episode Cooldown` configurável e logs opcionais em RAM/FIO).

- [Relatório Interativo de Velocidade e Tempos dos Presets (HTML)](docs/preset-timing-report.html)
- [Instalação e Recuperação STOP/PANIC](INSTALL.md) · [Limitações Conhecidas](KNOWN_ISSUES.md) · [Changelog](CHANGELOG.md)
- [Arquitetura](docs/ARCHITECTURE.md) · [Testes e Validação](docs/TESTING.md) · [Desenvolvimento](docs/DEVELOPMENT.md) · [Política de Artifacts](docs/ARTIFACTS_POLICY.md)
- Guias Adicionais: [Vlog e Learn Background](docs/VLOG-TRACKING.md) · [Logs em RAM e SD](docs/SmoothAF-logs.md) · [Arquivo Interno (`docs/dev/`)](docs/dev/README.md)

---

## Visão Geral

O SmoothAF é um módulo experimental de autofoco por contraste para o LiveView do Magic Lantern. Ele mede nitidez dentro de uma ROI limitada de 64×64 UYVY/YUV422 (`SAD` como padrão dos presets, com `Laplacian` selecionável manualmente) e executa episódios de foco limitados sem alterar `AUTOEXEC.BIN`, firmware da Canon ou rotinas internas da lente.

A segurança é conservadora por construção:

- `Enable` sempre inicia em `OFF` ao carregar o módulo; nenhuma tarefa é criada e nenhum comando vai para a lente no boot.
- O movimento físico depende de habilitação manual (`Monitoring`: 1º toque = monitor passivo, 2º toque = AF armado, 3º toque = desliga) ou autorização explícita durante gravação H.264 normal. Gravação RAW/custom e outros controladores AF da Canon permanecem bloqueados.
- Toda busca possui orçamento máximo de comandos, timeout de segurança de 8.000 ms, `STOP` cooperativo e controle exclusivo por uma única tarefa.

---

## Principais Recursos

- **Menu Simple / Advanced e Matriz de 32 Presets:** Escolha independente de **Preset** (`Vlog`, `Subject`, `Movement`, `Static`), **AF Profile** (`Stable`, `Balanced`, `Fast`, `Cinematic`) e **Lighting** (`Normal`, `Low Light`), com indicadores `*` (personalizado) e `PENDING`.
- **Perfis `Vlog` e `Cinematic` somente em Step 2:** Todos os presets `Vlog` (`Stable`, `Balanced`, `Fast`, `Cinematic`) e todos os cenários em `Cinematic` limitam `Max Step = 2`, `Medium Step = 2` e `Fine Step = 2`, eliminando saltos lentos e bruscos de Step 3 (`~351 ms` vs `~78 ms` no Step 2 na EF 50mm f/1.8 STM).
- **`Far Focus` Independente (`OFF`, `Fast`, `Cinematic`):**
  - `Cinematic` (padrão em `Vlog` e em todos os perfis `Cinematic`): recuperação progressiva somente em Step 2 (`Far Budget = 16` padrão, configurável `4..24`).
  - `Fast` (`Subject`/`Movement`/`Static` em `Stable`/`Balanced`/`Fast`): busca grossa em Step 3 + refino em Step 2 (`Far Budget = 8` padrão).
  - Acionado apenas por sinal realmente baixo, perda severa de referência ou `Far Flat Retry` configurável (`OFF`, `1x`, `2x`, `3x`).
- **Correção de Reversão Assimétrica na EF 50mm f/1.8 STM:** Inclui `Peak Tolerance %` (aceita crista suave sem reversão desnecessária), continuação pós-`BRACKET` e re-aproximação na direção original (`reapproach_active`) quando uma reversão pula além do pico pior que o overshoot anterior.
- **`Learn Background` e Mapa de Foco no LiveView (`Vlog`):** Varredura do cenário vazio em grade 9×7 (`Quick` 1 plano / `Standard` 7 planos / `Full` 17 planos) com tolerância a deriva de exposição, preservação parcial em fim de curso, prioridade ao assunto central e overlay `ROI` / `Edges` / `Tracking`.
- **`Timing` e `Episode Cooldown` Configuráveis:** Ajuste independente de `Sample Int` (`50..1000 ms`), `Post-Move Settle` (`50 / 80 / 120 ms`) e `Episode Cooldown` (`1000 / 750 / 500 / 300 / 200 ms`, padrão `1000 ms` para evitar hunting).
- **`AF Logging` Estruturado:** `OFF`, `RAM Only` (exportável via `Save RAM Log`), `Auto Save`, `Diagnostic` ou `Custom` com ring buffer MPSC em RAM (256 registros) e tarefa FIO dedicada (`ML/LOGS/SMTHnnn.LOG`), além do analisador `tools/analisar_af.py`.
- **Simulador HTML do Menu e Relatório de Tempos:** Ferramentas locais reproduzíveis (`tools/generate_menu.py` e `tools/generate_preset_timing_report.py`).

---

## Relatório de Velocidade e Tempos dos Presets

Painel interativo completo com gráficos de fases, modo `Simple` vs `Advanced` e tabela dos **32 presets**:
👉 **[Abrir Relatório Interativo de Velocidade e Tempos (`docs/preset-timing-report.html`)](docs/preset-timing-report.html)**

Para regenerar localmente na pasta autorizada de relatórios (`artifacts/reports/preset-timing/preset-timing-report.html`):

```powershell
python -B tools/generate_preset_timing_report.py
```

### 1. O Que Ocupa Tempo (Canon EOS 600D / 1.0.2 + EF 50mm f/1.8 STM)

A tabela separa **medições reais de hardware** (`logs/SMTH000..069` e sessões recentes de 29/12 `logs/SMTH054..069`) das **regras fixas do código C**.

| Componente / Fase | Latência Medida em Hardware (SMTH054..069) | Regra no Código / Arquitetura |
|---|---|---|
| **`lens_focus()` Step 2** | **78 ms mediana** (89,7 ms média, IQR 71–111 ms, `n=7.484`; `80 ms` nos 70 logs `n=12.931`) | Chamada síncrona bloqueante; exclusiva de `Vlog` e todos os perfis `Cinematic` |
| **`lens_focus()` Step 3** | **351 ms mediana** (346,0 ms média, `n=533`; `352 ms` nos 70 logs `n=2.165`) | **~4,5× mais lento** por chamada que Step 2; usado em `Subject`/`Movement`/`Static` (`Stable`/`Balanced`/`Fast`) se `score < ref/2` |
| **Estabilização (`Settle`) + Leitura** | **58 ms mediana** (60,3 ms média, p90 74 ms, `n=8.004`) | Espera nominal de `50 ms` após retorno de `lens_focus()`, verificada em fatias de `<= 20 ms` |
| **Ciclo de 1 Comando** | **~136 ms limpo** / **~150 ms amortizado** (Step 2)<br>**~409 ms limpo** / **~423 ms amortizado** (Step 3) | Motor + settle + leitura VRAM + taxa amortizada de `SAMPLE_RETRY` |
| **Releituras (`SAMPLE_RETRY`)** | Plano **17,9%** (+57 ms med), Pico **3,7%** (+60 ms med), Luz **1,3%** (+59 ms med) em `8.017` cmds | Releitura extra de `+50..100 ms` em platô plano, salto `>50%` ou variação de luminância `>=32` |
| **Leitura VRAM (`SAD`)** | BG OFF: **0 ms med / 0,34 ms média** (`n=382`)<br>BG ON: **2 ms med / 2,23 ms média** (`n=167`) | ROI 64×64 UYVY (`Edge Assist` lê 3 janelas uma única vez no início se centro `SAD < 2048`) |
| **Confirmação de Pico (`HOLD`)** | **106 ms mediana** (último comando → `CONVERGED` `EPISODE_END`, `n=319`) | `CANDIDATE` exige **2 leituras estacionárias consecutivas** de 50 ms antes de travar `HOLD` |
| **Episódio `CONVERGED` Real** | **795 ms mediana** (IQR 611–1.032 ms, mediana 4 cmds, `n=319`) | **432 ms (59,9%) `lens_focus()`** vs **293 ms (40,1%) settle + retries + confirmação** |
| **Episódio `SEARCH_LIMIT` Real** | **1.534 ms mediana** (mediana 9 cmds, `n=206`) | **48,2% `lens_focus()`** vs **51,8% settle + retries** |
| **Episódio `Far Focus` Real** | **796 ms mediana** (mediana 4 cmds, **456 ms** lente + **340 ms** espera/retries, `n=388`) | Dispara em sinal baixo, perda severa (`< ref/2`) ou `Far Flat Retry` (`1x/2x/3x`) |
| **Detecção de Saída de `HOLD`** | **~150–200 ms** em intervalo de `50 ms` | 4 amostras ociosas consecutivas abaixo de `100 - HOLD Loss %` |
| **Cooldowns / Backoffs** | Pós-convergência: **100 ms**<br>`Episode Cooldown`: **1.000 ms** padrão (`200..1000 ms`)<br>Backoff neutro / aquisição: **2.000 ms** | Backoff neutro ativa com `neutral_limit_streak >= 3`; timeout rígido de episódio = **8.000 ms** |
| **Varredura `Learn Background`** | `Quick`: **~5,0 s** (0 moves)<br>`Standard`: **~6,5–7,2 s** (12 Step 2)<br>`Full`: **~9,1–10,5 s** (32 Step 2) | Inclui contagem regressiva fixa de **5.000 ms** (`5 × 1.000 ms`) + pausas de retorno de `100 ms` |

### 2. Matriz Resumida de Velocidade e Tempos (Todos os 32 Presets)

Todos os 32 presets compartilham `Metric = SAD`, `Sample Int = 50 ms`, `Post-Move Settle = 50 ms`, `Fine Step = 2`, `Spike Filter = ON` e `Episode Cooldown = 1000 ms` (ajustável `200..1000 ms`).

**Modificador de Iluminação (`Normal` vs `Low Light`):**
- **`Normal` (`lighting = 0`):** `HOLD Loss %` base e `Edge Assist = OFF` (ROI central 64×64).
- **`Low Light` (`lighting = 1`):** **`+3%` de tolerância em `HOLD Loss %`** e **`Edge Assist = ON`** (checagem inicial única de 3 janelas em ~1–2 ms se centro `SAD < 2048`).

| Cenário | Perfil | Step (Max/Fine) | Orçamento (+4 AUTO) | Peak Tol / HOLD Loss (Normal \| Low Light) | Saída HOLD + `saf_resume` | Escudo Queda Brusca | 1 Cmd (Limpo / Amort.) | Blur-to-HOLD Modelado (4 Cmds: Mod \| Prof.) | Far Focus (Budget, Flat) | Atraso Pré-Far | Teto Far Focus |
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

\* *Nota do código (`smoothaf_vlog_profile()`): em `Subject`, `Movement` e `Static`, os perfis `Stable`/`Balanced`/`Fast` herdam histerese de perfil 2 (`0 ms` de atraso no `saf_resume` e `0 ms` de escudo de queda brusca), enquanto `Cinematic` preserva `250 ms` de confirmação e `750 ms` de escudo em todos os cenários.*

---

## Compatibilidade, Instalação e Build

- **Alvo validado:** Canon EOS 600D / Rebel T3i, Firmware `1.0.2`, Magic Lantern Legacy Lua Fix, lente EF 50mm f/1.8 STM.
- **Instalação:** Faça backup do cartão SD e copie `smoothaf.mo` manualmente para `ML/MODULES/smoothaf.mo` (veja [INSTALL.md](INSTALL.md)). Para remover, desligue a câmera e apague o arquivo do cartão.
- **Build & Testes (Docker + PowerShell):**

```powershell
.\build-smoothaf.ps1              # menu interativo
.\build-smoothaf.ps1 -Build       # build ARM sequencial (OBS OFF)
.\build-smoothaf.ps1 -ArmVerify   # build ARM de verificação (OBS ON)
.\build-smoothaf.ps1 -TestOnly    # suíte de testes C e Python no Docker
python -B tools/validate_artifacts.py
```

---

## Licença e Agradecimentos

O SmoothAF integra-se ao Magic Lantern Legacy. Obrigações de licença e atribuição dos componentes ao redor devem ser revisadas antes de redistribuição ([docs/LICENSE-NOTES.md](docs/LICENSE-NOTES.md)). Referências: [Magic Lantern](https://www.magiclantern.fm/) · [Repositório Legacy](https://github.com/reticulatedpines/magiclantern_simplified) · [Issues](https://github.com/ShogunBP/SmoothAF/issues).
