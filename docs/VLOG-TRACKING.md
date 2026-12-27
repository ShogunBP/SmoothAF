# SmoothAF para vlog com câmera fixa

O objetivo é manter o último foco quando a pessoa sai de cena e retomar a busca quando ela reaparece. O módulo compara regiões da imagem com o cenário vazio. Uma pessoa parada pode continuar diferente do fundo. O detector não identifica rostos e pode confundir objetos, sombras ou mudanças de luz com o assunto.

## Preparação na T3i

1. Fixe a câmera, ajuste o enquadramento, a luz e o zoom. Comece com o foco próximo da posição em que você vai falar. Deixe a lente em AF e desative outros controladores de foco.
2. Selecione `Simple → Vlog → Stable` nos seletores de cenário e perfil, com `Lighting = Normal`. Se o preset estiver marcado com asterisco, alterne o perfil e volte para Stable para aplicar os valores novos. Isso substitui os ajustes manuais do preset.
3. Em `Settings`, escolha `AF Logging = Auto Save` e ligue `Overlay Enable`. Com Global Draw do ML ligado, selecione `Vlog Tracking → Focus Map → Tracking`.
4. No LiveView, com `Enable ON`, monitor parado e gravação desligada, abra `Settings → Vlog Tracking` ou `Advanced → AF Operation → Scene Tracking`. Escolha `Scan Mode` e pressione SET em `Learn Background`. Há cinco segundos para sair do quadro. Mantenha o cenário vazio até aparecer `READY` com o número de planos.
5. O aprendizado concluído liga `Use Background`. Inicie `Monitoring` para medir e pressione novamente para ativar o AF. A seleção pelo fundo atua em Smart Vlog contínuo. Confira se aparece `LOG SD` durante a sessão. A gravação continua sujeita às permissões de Movie Active do módulo.

| Scan Mode | Planos | Comandos planejados | Uso |
|---|---:|---:|---|
| Quick | 1 | 0 | Primeira verificação sem mover a lente durante a leitura |
| Standard | 7 | 12 | Teste de aproximar e afastar no estúdio |
| Full | 17 | 32 | Faixa maior em volta do foco inicial, após validar Standard |

Standard e Full usam Step 2. A varredura tenta voltar ao ponto inicial compensando os comandos em sentido oposto. Folga mecânica e fim de curso podem mudar a posição final. Full também é uma varredura relativa. A posição indicada pela lente serve só para desempate.

Pressionar SET de novo em Learn ou usar STOP cancela a operação. O início de REC também interrompe a sequência. Um comando em curso pode terminar. Após interrupção, confira o foco antes de repetir. Nenhuma varredura parcial é ativada.

A referência fica **somente na RAM**. Ela contém dados de brilho, contraste, detalhe e variação em 9 × 7 regiões. O algoritmo reduz a influência de áreas instáveis durante o aprendizado, como LEDs piscando. Mudanças grandes no cenário ou no zoom exigem novo aprendizado. Se as dimensões do LiveView mudarem, a referência será descartada quando o rastreamento tentar usá-la. Use `Clear Background` com o monitor parado para limpar. Para comparar com o AF anterior sem apagar a memória, desligue `Use Background`.

## HOLD e visualização

| Perfil Vlog | HOLD Loss Normal | Low Light | Confirmação adicional de perda | Proteção em queda brusca |
|---|---:|---:|---:|---:|
| Stable | 30% | 33% | 400 ms | 1.500 ms |
| Balanced | 22% | 25% | 200 ms | 750 ms |
| Fast | 14% | 17% | Nenhuma | Nenhuma |

Esses tempos se aplicam à retomada automática com referência válida. O controlador continua medindo durante a confirmação e cancela a retomada se o detalhe voltar. A perda percentual é relativa ao score de referência. A lente ainda pode usar passos maiores para recuperar desfoque acentuado. A expansão rápida de um objeto no centro favorece aquela região temporariamente. Uma garrafa com superfície lisa ainda pode precisar de uma borda visível.

- `ROI` mostra o retângulo de medição.
- `Edges` destaca em branco os blocos com maior resposta dentro da região. É uma amostragem de detalhe, independente da opção Edge Assist.
- `Tracking` marca as regiões diferentes do fundo em amarelo e o alvo com a cor de estado. O fundo pode aparecer em azul onde a paleta permitir. Sem referência ativa, mostra a região de medição.
- `HOLD BACKGROUND` indica ausência de alvo. A leitura continua sem enviar novos comandos de foco enquanto essa condição durar.

Confira o alinhamento no LCD e no HDMI. O desenho usa o bitmap nominal de 720 × 480. O HTML gerado é uma simulação visual das opções e não reproduz as decisões do firmware.

## Logs

No Simple, use `Settings → AF Logging`. No Advanced, use `Logs → AF Logging`.

| Opção | Resultado |
|---|---|
| OFF | Desliga eventos e depuração |
| RAM Only | Coleta eventos em memória limitada. Após STOP e com REC desligado, use Export Pending Log antes de desligar a câmera |
| Auto Save | Grava os eventos de AF automaticamente em ML/LOGS/SMTHnnn.LOG |
| Diagnostic | Auto Save com histórico adicional de depuração em RAM, consultável em Logs → Log Diagnostics → RAM Log Viewer |
| Custom | Indica combinação manual de opções avançadas, inclusive preferências anteriores |

`Log Status` confirma o estado efetivo. READY aguarda a sessão. SD ou DBG SD indicam arquivo aberto. Verifique `Logs → Current File` durante o monitoramento e `Logs → Storage` para contadores. Em PENDING, SAVING ou CLOSING, aguarde a conclusão. ERR indica falha, FULL indica buffer perto do limite e DROP indica eventos perdidos. Após STOP, verifique se há eventos pendentes antes de desligar. O histórico de Debug é separado do arquivo de AF.

## Comparação na mesma compilação

1. Com Use Background OFF, fale parado, incline-se para a frente, volte e saia do quadro. Anote o nome do log.
2. Repita com Standard e Use Background ON. Observe se a lente fica parada diante do cenário vazio e se a região acompanha seu retorno.
3. Mostre uma garrafa no centro e retire. Repita com LEDs ligados e compare Stable com Fast. Se necessário, desligue o mapa para avaliar o custo do desenho.
4. Compare os arquivos com `python -B tools/analisar_af.py caminho1.LOG caminho2.LOG`. Observe BACKGROUND_MATCH, TARGET_LOST, TARGET_RETURN, ROI_CHANGE, HOLD_ENTER, HOLD_EXIT, HOLD_HISTORY, HOLD_RECHECK, REFOCUS_CANCEL, STEP_REASON e FAR_REASON. A similaridade do fundo mede a fração de regiões estáveis semelhantes. Ela não mede a nitidez.

Os testes de host usam imagens e motor simulados. Tempo real de resposta, comportamento da lente, estabilidade em REC e alinhamento do mapa precisam de validação na câmera.
