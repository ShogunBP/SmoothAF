# SmoothAF — relatório da implementação Simple / Advanced

> [Guia atual de Vlog, Learn Background, Focus Map e AF Logging](VLOG-TRACKING.md). O texto abaixo documenta a versão anterior do menu.

Base: main `478dfd0018f8c3645c5995be0251a3d3debf3cf7`.
Referência aprovada: `smoothaf-menu-cenarios.html` (protótipo de 26/12/2026).
Este documento descreve alterações de fonte e validações de software; não certifica a execução física na T3i.

## Comparação com o protótipo

| Requisito | Implementação | Evidência / limite |
|---|---|---|
| Menu Mode Simple / Advanced | Preferência persistente; visibilidade especial das entradas do mesmo menu, sem remover/recriar o menu em execução | 9 entradas Simple, 11 Advanced; nomes conferidos |
| Simple | Enable, Menu Mode, Preset, AF Profile, Lighting, Monitoring, Settings, Save RAM Log, STOP | Ordem e nomes idênticos ao HTML aprovado |
| Settings | Movie Active Exp, Peak Tolerance %, HOLD Loss %, Far Focus Recovery, Spike Filter, Edge Assist Exp, Persistent Logger, Logger FIO Enable, Debug Logging, Overlay Enable | 10/10; os três ajustes de foco apontam para Smart ou Classic selecionado |
| Advanced | Todos os grupos anteriores, incluindo Classic, testes, timing e diagnósticos | 11/11; Menu Mode fica imediatamente antes de Monitoring (protótipo: depois), para compartilhar a entrada entre os modos |
| Presets antigos | Removidos Smart Preset e Tracking Preset das entradas de menu | Classic continua selecionável/configurável em Advanced |
| Preset principal | Vlog / Subject / Movement / Static | Aplicação em C a partir do cenário escolhido |
| AF Profile | Stable / Balanced / Fast / Cinematic | Independente do cenário |
| Lighting | Normal / Low Light | Independente; altera métrica, Edge Assist e HOLD Loss; não há detecção facial |
| Monitoring | OFF → MONITOR ON → AF ACTIVE → OFF | Primeiro mede, segundo autoriza AF, terceiro encerra monitor; AF Mode OFF continua passivo; STOP permanece disponível |
| Gravação | REC inicia AF em AUTO com Enable ON e permissão aplicável; monitor passivo já existente pode ser usado, e fim de REC não encerra esse monitor | Simulação do caminho de autorização/ownership; sem teste de firmware |
| Persistência | Menu Mode, seletores, Movie Active Exp, Debug Logging, preferências de logger e overlay | CONFIG_INT / MODULE_CONFIG; Enable, monitor e sessão não são restaurados como ativos no boot. FIO salvo como preferência, sem abrir arquivo por essa preferência no boot |
| Overlay | Quadrado 176×176 em x=536, y=8, canto superior direito (coordenadas 720×480); estado, perfil, etapa/passo, score/ref, comandos e barra, bloqueio/último resultado, RAM/SD, REC/LV | Implementado no bitmap; borda e barra coloridas. O texto e a densidade são adaptados à fonte do ML; escala e cores reais precisam ser verificadas na câmera |
| HTML do build | Gerador extrai as entradas do C e renderiza os modos a partir da definição atual | Geração e comparação estrutural executadas; simulação de estados, não emulação de firmware |
| Logs | Novo evento PRESET com índices selecionados, pico/perda, travel e orçamento configurados; leitor Python atualizado | Evento aditivo, sem mudar o tamanho do registro TSV; AF_CONFIG/AF_TUNING permanecem para parâmetros efetivos. O nome do preset selecionado pode não representar alterações manuais |

Na primeira inicialização, os parâmetros de AF anteriores são preservados. O preset selecionado mostra * se os parâmetros divergirem; selecionar um preset explicitamente aplica os seus valores. Trocar apenas Menu Mode não aplica um preset. Um asterisco ao lado do cenário indica ajustes divergentes; PENDING indica que a troca aguarda o limite de operação do monitor.

## Matriz de presets

Valores iguais aos do HTML aprovado; são pontos de partida experimentais, não uma calibração física.

| Cenário | Stable Normal / Low Light | Balanced Normal / Low Light | Fast Normal / Low Light | Extreme Travel | Orçamento adaptativo |
|---|---:|---:|---:|---:|---:|
| Vlog | 24 / 27% | 17 / 20% | 14 / 17% | 4 | 8 |
| Subject | 22 / 25% | 15 / 18% | 12 / 15% | 4 | 8 |
| Movement | 20 / 23% | 13 / 16% | 10 / 13% | 5 | 10 |
| Static | 26 / 29% | 19 / 22% | 16 / 19% | 4 | 8 |

As células de perfil acima representam HOLD Loss. Peak Tolerance: Stable 7%, Balanced 5%, Fast 4%. Normal usa Laplacian e Edge Assist OFF. Low Light usa SAD e Edge Assist ON. Na matriz original, todos usavam Smart, AUTO, Active Continuous, direção AUTO, Spike Filter ON, Far Focus AUTO, intervalo 50 ms e janela pós-movimento 50 ms. O limite físico é Step 3; Medium 3, Fine 2. Extreme Travel 4/5 é deslocamento lógico; não equivale a um novo comando físico. O cooldown existente e as proteções do algoritmo permanecem.

### Perfil Cinematic (extensão posterior)

São 32 combinações (4 cenários × 4 perfis × 2 iluminações). Cinematic: Max/Medium/Fine Step 2, Peak 5%, HOLD 25% Normal / 28% Low Light, Far Focus Cinematic. Vlog Stable: Far Cinematic, os demais perfis anteriores: Far Fast. As escolhas OFF/Fast/Cinematic também aparecem em Advanced Smart e Classic. O HTML gerado usa a mesma matriz; o modelo local de simulação não reproduz o motor.

## Validação

- `sh tests/run-host.sh`: testes host e simulação dos fluxos de foco, autorização, mudança de perfil e exportação RAM aprovados. Novo teste C: 24/24 combinações.
- `tests/test_tracking_task.py`: teste da troca de cenário/perfil/luz, seleção em fronteira segura, três ações de Monitoring, REC com monitor próprio/passivo e preservação de autorização; testes determinísticos anteriores mantidos.
- `tests/test_smoothaf_menu_regression.py`: regressão das entradas, configuração de persistência e caminhos de menu aprovada.
- `tools/generate_menu.py`: gerou HTML; Node executou a parte que constrói o menu e verificou Simple 9/9 na mesma ordem, Settings 10/10, Advanced 11/11 e equivalência das 24 configurações JavaScript. A matriz C foi validada separadamente contra os valores da referência.
- `python -B tools/validate_artifacts.py`: PASS.
- `git diff --check`: PASS.

Não executados: compilação ARM, verificação do loader da versão exata do Legacy Lua Fix (arquivos de referência ausentes nesta cópia), teste visual do navegador (binário Chromium ausente), boot da câmera, persistência física após desligar, gravação real/HDMI, leitura do overlay nos modos reais. Nenhum novo .mo nem release final foi criado. O módulo anterior v1.0 não foi alterado.

## Roteiro de primeira rodada física

1. Antes de instalar, compile localmente com a árvore Legacy Lua Fix já usada no projeto; confira o build ID e o HTML gerado. Mantenha a versão anterior disponível.
2. Na câmera, confirme Simple e Vlog / Stable / Normal. Ative Overlay Enable e Persistent Logger; deixe Logger FIO Enable OFF e Debug Logging OFF para a rodada normal.
3. Execute Monitoring uma vez e confira ausência de movimento; segunda vez confira AF ACTIVE, aquisição e HOLD; terceira vez confira encerramento. Registre desfoque médio, extremo e retorno ao assunto.
4. Troque Lighting para Low Light e confirme o PRESET no log, incluindo movimento longe do foco. Depois compare Vlog / Fast e Movement / Balanced; não altere vários parâmetros manuais ao mesmo tempo.
5. Teste REC com Enable ON, AF permitido e monitor inicialmente desligado. Repita com monitor passivo; após encerrar REC, o monitor deve ficar passivo.
6. Após STOP e término de REC, Save RAM Log. Confira que o log foi fechado. Reinicie a câmera e confirme que as preferências retornaram, Enable está OFF e o AF não se movimenta até autorização.
7. Teste Advanced e compare a lista de grupos e os ajustes manuais. Verifique visualmente o painel no HDMI e LCD. Caso haja instabilidade, interrompa com STOP e guarde os logs antes de trocar o módulo.

O Persistent Logger pode ser alterado durante o monitoramento: a preferência é aplicada ao concluir o episódio atual, com indicação PENDING; a sessão de log abre ou fecha nessa fronteira. PRESET descreve a seleção e PRESET_CONTEXT identifica controlador, métrica, divergência e pendência. O overlay mostra P para pendente e * para configuração personalizada.
