# SmoothAF na T3i · revisão dos logs

> [Guia atual de Vlog, Learn Background, Focus Map e AF Logging](VLOG-TRACKING.md). O texto abaixo documenta a versão anterior do menu.

Base revisada em 17/12/2026 — branch `codex/continuous-af`, commit publicado `b79e08d`. Esta proposta altera a coleta de dados, a exportação e os diagnósticos. Mantém o preset rápido, os comandos da lente, as esperas e as regras de segurança do AF. Ainda requer compilação Legacy e teste na 600D 1.0.2.

## Antes de mexer na câmera

Se o cartão ou a câmera estiver dando erro de leitura, escrita ou contato, priorize a cópia dos dados com um leitor confiável e adie o teste até ter mídia e conexão estáveis. Um erro no caminho de armazenamento pode prejudicar o próprio Magic Lantern. A coleta em RAM elimina as escritas do logger durante o AF com FIO desligado. A Canon e o Magic Lantern ainda podem acessar o cartão. Gravar vídeo também escreve no cartão.

**Se já instalou a versão publicada**, a nova ação de salvar ainda não existe nela. Para uma verificação sem exportar, mantenha Logger FIO Enable desligado e filme a tela de AF Performance com o celular. Guarde AF State, AF Session, Next EP Block, EP Result, AF Fail Streak e Lens Calls. Não faça uma troca de cartão só para repetir esse diagnóstico.

## Um teste curto com a versão desta revisão

1. Selecione AF Operation → Tracking Preset. Em Logger / FIO, ative Persistent Logger e mantenha Logger FIO Enable OFF. Debug Logging é outro histórico em RAM. Não precisa ligá-lo.
2. Use LiveView **fotográfico**, lente em AF, luz estável e um alvo com texto ou bordas na região central. Movie sem REC bloqueia o motor nesta versão. Para o primeiro teste preserve o enquadramento e evite o half shutter.
3. Pressione Start AF uma vez. No modo ativo ele liga Enable e Monitoring automaticamente. Comece com desfoque moderado. Ao chegar em HOLD, aguarde uns 3 segundos e mude a distância do alvo uma vez. Observe se o foco volta e para. Se não sair de WAIT SCENE ou ACQ LIMIT, anote o estado e encerre. Evite enfileirar várias sessões.
4. Pressione Stop e aguarde a tarefa parar. Mantenha Persistent Logger ON. Confira Logger Fill Level e Logger Dropped. Há **255 eventos úteis** na RAM, vários por movimento. Pare antes de atingir o limite. O módulo descarta novos registros quando enche. Desligar a câmera apaga a RAM.
5. Se o armazenamento estiver confiável, com REC e Logger FIO Enable desligados, pressione Logger / FIO → Save RAM Log **uma vez**. Aguarde o fim de SAVING. CLOSED 003 indica que o módulo chamou o fechamento de ML/LOGS/SMTH003.LOG. O índice varia. Confira o arquivo no computador. Fechar o arquivo não comprova a integridade física dos dados.
6. Guarde o arquivo original, mesmo incompleto. Anote lente, distância focal, luz, modo, HDMI e o instante aproximado em que moveu o alvo. Se houver erro, anote o código, fotografe a tela e evite insistir no SD. Não retire o cartão com a câmera ligada.

| Indicação | Interpretação |
|---|---|
| HOLD | Referência válida e monitor estável. O algoritmo ainda observa a imagem. |
| WAIT SCENE | Duas buscas neutras voltaram à origem. O monitor espera mudança persistente de contraste ou nova referência. |
| ACQ LIMIT | As tentativas de aquisição daquela referência se esgotaram. |
| SAFETY PAUSE | Falhas consecutivas pausaram o controle. Investigue o episódio anterior. |
| BUSY / EMPTY / NEW DATA | Tarefa, gravação ou FIO ativos, fila vazia ou novos dados desde a exportação anterior, respectivamente. |
| DROPS | O arquivo foi fechado, mas houve perdas no logger desde que foi inicializado. |
| ERROR -1 / -2 / -3 | Cartão indisponível, nome numerado indisponível ou falha de criação. O limite padrão contempla SMTH000.LOG a SMTH999.LOG. |
| ERROR -4 / -5 / -6 | Falha de escrita, ausência de progresso ou lote maior que o limite. Uma escrita interrompida pode deixar um prefixo parcial. Uma nova tentativa explícita pode repetir o lote em outro arquivo. |
| TASK ERROR | Não foi possível iniciar a tarefa de gravação. |

## Análise no computador

Com Python 3, na pasta do projeto, rode o comando abaixo. O leitor só lê os arquivos. Para uma sessão dividida por rotação, informe os caminhos na ordem de gravação.

```powershell
python tools/analisar_af.py "C:\Logs\SMTH003.LOG"
```

O relatório mostra resultados, passos com sinal, pontuação inicial, melhor e final, tempo da chamada da lente, intervalo do retorno até a leitura válida e confiante, releituras e mudanças de estado. Uma pontuação final de -1 significa que o movimento final não teve confirmação válida. O intervalo é calculado pelos tempos de COMMAND e MEASUREMENT, pulando as amostras marcadas por SAMPLE_RETRY. Não mede o fim mecânico do movimento nem prova nitidez óptica. Em logs antigos sem essa marca, a primeira amostra pode ter sido descartada.

O leitor sinaliza linhas truncadas, limites de sessão ausentes, discrepâncias de comandos e perdas informadas. Sai com código 1 para avisos. Um log completo precisa de SESSION_START e SESSION_END e de EPISODE_START e EPISODE_END para cada busca. O arquivo não inclui imagem e não permite distinguir sozinho um alvo sem textura de um desfoque extremo. Guarde também a observação visual.

## O que a revisão encontrou

| Prioridade | Caminho revisado | Correção proposta |
|---|---|---|
| Alta | A tarefa FIO repetia erros a cada 20 ms. A configuração salva podia religar o SD ao iniciar. | O FIO contínuo inicia desligado em cada carregamento. Uma falha interrompe as tentativas automáticas. Save RAM Log usa a tarefa existente e fecha após esvaziar a fila. |
| Alta | A formatação liberava posições antes da confirmação. Com fila cheia, uma falha podia recuar o cursor sobre registros reutilizados. | As posições ficam reservadas até a confirmação do lote. A escrita reúne até 16 linhas no mesmo buffer de 4 KiB. |
| Alta | Faltava explicar a diferença entre foco mantido, espera por cena, aquisição esgotada e falha. Um bloqueio comum aparecia como limite de sessão. | TRACKING acompanha as mudanças do mesmo estado exibido no menu. BLOCKED, LIMIT, TIMEOUT e SAFETY_PAUSED distinguem os motivos. |
| Alta | Um movimento sem resposta podia herdar a medição anterior. TIMEOUT lia a fase já alterada. O cancelamento podia chegar após o fechamento. | A validade é limpa antes da chamada da lente. A fase é capturada antes de encerrar. O motivo é publicado antes do resumo. |
| Média | ARM manual não criava o par de eventos. A falha no semáforo do histórico podia impedir o registro final. | ACTIVE e DRY RUN publicam o início. No contínuo, apenas a busca efetiva abre episódio. O registro final independe da atualização do histórico da tela. |
| Média | A coluna de espera de COMMAND era sempre zero, sem distinguir uma releitura. O identificador da compilação também era zero no TSV. | SAMPLE_RETRY identifica a leitura ignorada. O leitor calcula os tempos pelos eventos. SESSION_START inclui a impressão FNV-1a da compilação. SESSION_END inclui perdas acumuladas e contenção. |

## Validação e limites

O comando `sh tests/run-host.sh` passou com programas C de teste, 42 cenários do benchmark, verificações de menu, formatos e D1, e 15 simulações do monitor com o logger real. A sessão simulada de 136 eventos usou 9 chamadas de escrita sem escritas parciais e um fechamento. Foram exercitados fila cheia, falha e nova tentativa explícita, cartão ausente, limite de nomes, exportação bloqueada durante REC ou tarefa ativa, semáforo indisponível, timeout e log truncado. A suíte C do logger também passou com AddressSanitizer e UndefinedBehaviorSanitizer, com a detecção de vazamentos indisponível neste ambiente.

O teste do monitor compila trechos do código de produção com relógio, chamadas Canon, menus e concorrência simulados. Não houve compilação do módulo ARM, teste do carregador Legacy, reprodução de um log físico nem teste de HDMI, SD ou lente. A tarefa não consegue cancelar uma chamada de firmware que deixe de retornar. A RAM continua limitada e o desligamento não força uma gravação. O próximo ajuste da busca deve considerar o log da câmera, especialmente a frequência de releituras, o tempo da lente e o pico de contraste antes de cada inversão.
