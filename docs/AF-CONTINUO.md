# SmoothAF contínuo na T3i

Este repositório contém código experimental para a 600D/T3i 1.0.2 com Magic Lantern Legacy Lua Fix. Os resultados abaixo são de software. Não há um novo módulo ARM validado.

## Teste de baixa luz

1. No **Simple**, selecione **Preset**, **AF Profile** e **Lighting** (padrão Vlog / Stable / Normal). Pressione **Monitoring** duas vezes: monitor passivo, depois AF ativo. Para baixa luz, escolha Low Light (SAD e Edge Assist experimental).
2. Nos submenus Smart e Classic, ajuste **Peak Tolerance %** (1–10, padrão 5, mínimo absoluto de 24 pontos) e **HOLD Loss %** (10–40, padrão 15). Aumentar a primeira aceita um retorno menos preciso. Aumentar a segunda exige perda maior para retomar. Os valores são capturados por episódio. A direção, a métrica e os tempos continuam compartilhados.
3. No Smart, **Fine Step** define o mínimo e **Max Step** limita os passos. No Classic, **Min Step** e **Vlog Step** cumprem papel equivalente. O teto prevalece. **Far Focus Recovery** tem OFF, Fast (Step 3 e Step 2) e Cinematic (somente Step 2, inclusive com Max Step 2). A recuperação distante exige sinal confiável realmente baixo, ou perda grave (score abaixo de 50% de uma referência válida, além da perda HOLD, com evidência de desfoque ou tentativa anterior). Uma tentativa neutra sem referência comparável não basta. Até 8 comandos Fast ou 12 Cinematic são reservados; uma cena plana ainda pode levar a WAIT SCENE.
4. Em **AF Operation**, **Spike Filter** pede uma releitura após um salto acima de 50% no caminho rápido. **Edge Assist Exp** vem desligado. Ao iniciar o monitor com centro fraco (score abaixo de 2048), pode escolher uma janela adjacente de 64×64 com contraste pelo menos 50% maior. A região fica fixa até reiniciar o monitor e pode selecionar o fundo. Sem textura utilizável, o AF pode continuar aguardando.
5. **Logger / FIO → Persistent Logger** vem ligado em instalações novas. Confira o valor se havia OFF salvo. Deixe **Logger FIO Enable** desligado. Após STOP e com REC desligado, use **Save RAM Log** uma vez. No PC, rode `python tools/analisar_af.py SMTH032.LOG` com o nome real do arquivo. Cada SESSION_START abre uma sessão. AF_TUNING mostra os ajustes efetivos e a região (−1 esquerda, 0 centro, 1 direita, 2 pendente). FAR_START registra a tentativa, e COMMAND_ORIGIN permite confirmar se houve comando. SAMPLE_RETRY distingue sinal plano, luz e pico.

## O que fazia o foco parar

| Sintoma | Caminho encontrado | Mudança |
|---|---|---|
| O AF liga e para no REC | Em `smoothaf_movie_recording_transition`, o mesmo evento que iniciava o monitor H.264 mandava encerrar a sessão recém-criada. O fim normal do clipe também podia deixar o cancelamento global ativo. | O fim da gravação e a mudança para RAW/custom encerram a sessão automática. STOP e PANIC continuam independentes. |
| A lente melhora um pouco e para | `Current Vlog` encerra o episódio contínuo na primeira melhora. Esse resultado não qualifica a referência inicial. Três tentativas podem acabar sem referência. | O preset usa Adaptive HC. O comportamento histórico continua disponível no menu. |
| A busca volta para o mesmo lado | Após o retorno à origem, Adaptive HC invertia a direção de novo. Mínimo e máximo também eram idênticos. | Continua para o lado oposto. No contínuo com passo 3, retorna com a magnitude anterior e testa 2 perto do pico. |
| Começa longe e não sai do lugar | A primeira variação pequena era tratada como fim da subida. O antigo Far Focus Recovery exigia score abaixo de 256 e usava passo fino 1. | No Adaptive contínuo, admite até três movimentos iniciais com sinal quase plano, reservando o retorno. AUTO alterna o primeiro lado entre episódios. O preset desliga a recuperação antiga. |
| Começa nítido e procura de novo | A referência exigia melhora mesmo se o ponto inicial já fosse um máximo local. | AUTO pode confirmar a origem se os dois lados piorarem além da tolerância, a luz ficar estável e a última leitura reproduzir a inicial. Uma curva plana não basta. |
| A busca expira antes do limite | O relógio de amostragem ocioso controlava a espera pelo resultado e a próxima decisão. Uma leitura antes de estabilizar podia contaminar a referência. | No preset rápido, o monitor aproveita a leitura feita 50 ms depois da chamada da lente para decidir e já enviar o próximo passo. Uma variação dentro da tolerância pede nova leitura aos 100 ms. A chamada síncrona da lente acrescenta tempo. O prazo continua em 8 s a partir da primeira chamada. |
| Pausa após esgotar os comandos | O bloqueio por orçamento passava pela rotina de falhas. Havia também dois caminhos de conclusão capazes de contar o mesmo episódio duas vezes. | Limite de busca é neutro no contínuo. Conclusão e confirmação usam a mesma rotina. Duas falhas consecutivas, inclusive timeouts, ainda podem pausar por segurança. |
| HOLD não libera ou volta a caçar | A média precisava cair abaixo de 75% e a referência antiga podia sobreviver ao novo pico. | Mantida a detecção de perda forte. No Adaptive contínuo, quatro amostras ociosas com valor bruto e média abaixo de 85% também liberam o HOLD. A primeira tentativa moderada usa passo 2. A convergência atualiza a referência. |
| O menu indica limite durante a espera | O diagnóstico bloqueava qualquer repetição na mesma referência, mesmo com tentativas restantes. O intervalo alterado no menu podia ficar desatualizado até reiniciar a câmera. | Diagnóstico considera as tentativas reais e o intervalo é aplicado ao iniciar o monitor. |

## Preset e uso

O preset configura o Smart AF; Classic permanece no Advanced. Ao carregar o módulo, somente Enable necessariamente volta a OFF. Não há simulação de half shutter, chamada ao AF nativo nem ajuste de ISO.

1. Escolha cenário, perfil e iluminação. As 32 combinações usam AUTO contínuo, intervalo e estabilização de 50 ms e filtro de picos. Cinematic usa Step 2 exclusivamente, pico 5%, HOLD 25% (28% Low Light), Far Cinematic; Vlog Stable usa Far Cinematic, e os demais perfis anteriores usam Far Fast. PENDING indica aplicação no próximo limite seguro. A seleção por si só não inicia o motor.
2. Em LiveView, pressione **Monitoring** para medir sem movimentar a lente. Pressione novamente para armar o AF. Uma terceira pressão enquanto armado encerra monitor e AF e desliga Enable. STOP também encerra e desliga Enable. AF Mode OFF permanece passivo. A lente precisa estar em AF.
3. Em H.264, com Enable ON e modo automático ativo, REC inicia uma sessão se o monitor estiver desligado. Se já estiver passivo, REC arma o AF e o fim do clipe devolve o monitor ao estado passivo. Se o AF já estiver ativo manualmente, REC não assume sua propriedade. As exclusões existentes permanecem. Movie Active Exp continua sendo a permissão experimental de Adaptive HC.
4. Em **AF Performance**, observe AF State, AF Session, EP Result, Lens Calls, AF CMDs This EP, AUTO Probe CMDs, Algorithm CMDs, AF Fail Streak e Next EP Block. HOLD significa referência válida e monitor estável. ACQ LIMIT significa aquisição esgotada. PAUSED exige investigar o erro e encerrar a sessão antes de tentar novamente.

## Cinematic e Learn Background

- Vlog Cinematic funciona também com Use Background OFF. O HOLD depende de nitidez, não de rosto. Sem fundo aprendido, uma entrada/saída de cena pode levar o AF ao fundo.
- Far Fast acompanha a subida de contraste em Step 3 em vez de retornar à origem após o primeiro movimento. Só inverte uma vez se não houver ganho inicial, reserva o retorno ao melhor ponto e tenta Step 2 quando há orçamento. Far Cinematic usa a mesma busca progressiva somente com Step 2; a reserva é de 12 comandos. Retorno ruim não é sucesso; orçamento durante uma subida não é pico confirmado. Nenhuma chamada física sobreposta.
- O scan começa na posição inicial. Quick captura 1 plano sem mover a lente; Standard, 7 planos/até 12 movimentos; Full, 17 planos/até 32 movimentos. Pré-foque na distância onde a pessoa ficará, deixe o cenário vazio, STOP, Enable ON, REC OFF, Learn Background. A varredura continua local, não representa o curso inteiro da lente. Um scan completo retorna por comandos inversos (posição física estimada). Se a API rejeitar um comando, interrompe imediatamente e preserva planos capturados (PARTIAL); a lente pode não estar na origem. Não é possível distinguir fim de curso de erro de comunicação pela resposta da API. STOP/REC, perda de LiveView e falhas de imagem cancelam o scan.
- O rastreador agora estima alteração comum de luminância pela mediana do perímetro, evita trocas de região enquanto há alvo comparável e exige persistência antes de mudar para um candidato distante. Iluminação ambígua pode suspender atuação. Não é detecção de pessoas; oclusões, LEDs e mudanças de luz não uniformes continuam limitantes.
- Logs: FAR_GATE (motivo de habilitação/rejeição), FAR_START (modo e referência), FAR_PROGRESS (score, posição estimada e resultado), BACKGROUND_SCAN (contagem e status), SAMPLE_TIMING (amostras diagnósticas espaçadas do Far Cinematic). BACKGROUND_MATCH tem menos repetição. O formato e IDs anteriores permanecem; os eventos novos são aditivos. Use RAM Only e exporte após STOP; não adicione escrita em SD durante a busca.

## Busca rápida e confirmação

Em ACTIVE CONTINUOUS, Adaptive HC e Smart AF usam o caminho rápido com Sample Int de 50, 75 ou 100 ms. Os presets atuais escolhem Smart AF. Adaptive HC continua disponível em Advanced. Smart AF mantém o orçamento próprio e os ajustes de estágios. A seleção de Post-Move Settle vale para o próximo movimento.

No AUTO contínuo, a primeira sondagem prefere passo 2 se o score ainda atingir metade da referência válida. Na primeira aquisição, usa como indício de detalhe Laplacian maior que um terço do SAD. Essa relação é experimental e depende da cena. Uma busca sem ganho permite nova tentativa com passo 3 quando configurado. Um deslocamento lógico 4 do Smart AF é dividido em 2 + 2, com medição entre comandos. O AF automático aceita apenas passos 2 e 3. O passo 1 continua disponível para teste manual.

Com os padrões, um retorno com até 5% de perda em relação ao pico permite confirmação estacionária. O Smart AF encerra o episódio confirmado e deixa o monitor vigiar a imagem. A queda moderada exige quatro leituras confiáveis consecutivas com score instantâneo e suavizado abaixo de 85% da referência. A detecção de queda forte do monitor continua independente. STOP e Monitoring permitem iniciar uma nova sessão durante WAIT SCENE.

| Etapa | Versão inicial do preset | Preset rápido |
|---|---|---|
| Pausa extra após a API da lente | 80 ms | 0 ms |
| Primeira amostra após o retorno do adaptador | 120 ms | 50 ms |
| Espera após o resultado antes de outro comando | 100 ms | 0 ms |
| Intervalo em HOLD | 250 ms | 50 ms |
| Janela de bloqueio após convergência | 1.000 ms | 100 ms |
| Limite do algoritmo mais sondagem AUTO | 12 + até 4 | 6 + até 4 |

O tempo de chamada de `lens_focus(direction, step, 1, 0)` se soma às esperas. O último parâmetro já era zero. O módulo usa uma chamada por vez para manter STOP, o limite de comandos e a relação entre movimento e leitura. Medir enquanto a chamada bloqueia exigiria outra tarefa ou um evento de quadro com dados sincronizados. Um quadro capturado no meio do movimento poderia sugerir um pico na posição errada. A documentação local [RESEARCH.md](RESEARCH.md) também registra limitações da fila assíncrona. O firmware interno de AF da Canon não foi analisado.

Os 50 ms são uma escolha experimental que cobre um período nominal de quadro a 24 fps. Não há identificador de quadro nesse caminho. Uma leitura sem mudança significativa recebe outra oportunidade aos 100 ms, sem emitir comando. Se o score continuar idêntico, o monitor pode reler aos 150 ms. Uma mudança brusca de luz permite uma releitura após 50 ms antes de abandonar o movimento. O prazo do episódio permanece inalterado. Atrasos maiores e ruído ainda podem prejudicar a decisão. A confirmação de pico usa outra leitura estacionária. As proteções após falhas, o prazo e a espera de 2 s após aquisição malsucedida continuam ativos.

AUTO aproveita o primeiro lado com ganho acima da tolerância. Se os dois lados forem planos, o controlador prolonga a sondagem do segundo lado com reserva para voltar. Após duas buscas neutras sem ganho e retorno estimado à origem, **WAIT SCENE** mantém a leitura sem mover a lente. Quatro leituras válidas com mudança superior a um sexto do contraste de espera e à tolerância liberam a nova avaliação. Uma nova referência também libera essa espera. Em **HOLD**, já existe uma referência válida. Em **WAIT SCENE**, o controlador está evitando buscas repetitivas. Uma mudança de alvo sem mudança suficiente de textura pode passar despercebida.

**AF Performance → Lens + Sample** mostra a duração da última chamada da lente e o tempo entre seu retorno e a conclusão da leitura utilizada. Por exemplo, `100 + 50 ms` indica 100 ms de chamada e outros 50 ms até a leitura. A primeira parcela inclui o tempo da API e não mede diretamente o motor. Compare o mesmo alvo, luz e lente em LiveView, HDMI e REC. Anote esse campo, o passo configurado, Lens Calls e EP Result.

## Limites e simplificação

- O adaptador aceita passos 1 a 3. O passo não é uma distância calibrada. Duas chamadas de 3 tampouco equivalem a um passo 4. A busca distante usa movimentos de 3 com leitura entre eles. O preset não pede passo 1. As observações antigas da EF 50 mm f/1.8 STM também não confirmaram deslocamento no passo 2. Calibrar por lente antes de confiar no refino.
- AUTO pode gastar quatro comandos além do limite do algoritmo, até 10 por episódio neste preset. Para testar exatamente um comando, use direção A ou B, ACTIVE, limite 1 e recuperação desligada. O prazo não interrompe uma chamada síncrona em andamento.
- São três tentativas por referência provisória e oito aquisições iniciais por sessão. Após esgotar uma referência, quatro leituras válidas com ganho de contraste acima de um terço e da tolerância podem reabrir a busca. O teto da sessão permanece. O acompanhamento com referência válida não consome essas oito aquisições. Uma cena diferente com contraste semelhante pode passar despercebida.
- O centro de 64 × 64 mede textura, luz e ruído também. Sem quadro válido, luminância média de pelo menos 16 e score de pelo menos 64, a busca não começa. Uma parede lisa e um alvo muito desfocado podem produzir sinais indistinguíveis. Não há rastreamento de rosto.
- Próxima simplificação proposta após comparar os resultados físicos é manter somente preset, iniciar/parar e motivo da espera em uso normal. Mover os quatro algoritmos, métricas e orçamentos para opções avançadas. Separar a leitura do quadro e o comando da lente do controle de sessão. Manter diagnósticos e gravação em cartão fora da decisão de foco. Não remover as opções antigas até comparar lentes.
- Ainda merecem revisão específica a concorrência entre callback de gravação e tarefa, a troca de métrica durante uma busca e o encerramento do loader. O teste lógico não simula interrupções reais. Evite trocar ajustes no meio de um episódio.

O evento AF_CONFIG registra algoritmo, estágios ativos, métrica, intervalo em ms, estabilização em ms e passo inicial. SAMPLE_RETRY informa score, tempo após a chamada, indicador de mudança de luz e luminosidade média. O leitor mostra comandos e sondagens por passo. Quando a RAM satura, dois espaços ficam reservados para o próximo EPISODE_END e SESSION_END. Consulte os contadores de perdas antes de interpretar uma sessão longa.

## Validação reproduzível

Execute `sh tests/run-host.sh` com GCC e Python 3. A suíte pública inclui os testes C, 42 casos do benchmark, regressão de menu, fixtures, D1 e 17 combinações no teste da tarefa. O teste Python compila o monitor, o adaptador de movimento, o preset e a lógica de início e fim de REC extraídos do módulo. Simula relógio, criação da tarefa, API da lente, imagem e telemetria. O teste de REC verifica autorização experimental desligada, três inícios sem duplicação, fim e mudança direta para RAW/custom.

### Resultados de simulação

Alvo na posição abstrata 12, depois 6, com queda de contraste de 24%. O tempo de recuperação começa na primeira medição do alvo deslocado. Os tempos são do relógio lógico em execuções de 26 s. Sem custo simulado de CPU, concorrência ou acesso à VRAM.

| Preset e condições simuladas | Primeiro foco | Recuperação | Comandos totais |
|---|---:|---:|---:|
| Anterior, API de 100 ms | 4.820 ms | 5.120 ms | 21 |
| Rápido, API de 100 ms | 1.250 ms | 1.400 ms | 15 |
| Rápido, API de 100 ms e imagem atrasada 80 ms | 1.650 ms | 1.900 ms | 15 |
| Rápido, API de 100 ms e imagem atrasada 120 ms | 2.050 ms | 2.400 ms | 15 |
| Smart AF, passo 2, luz transitória, oscilação de 3% e quadro inválido | 1.650 ms | 1.500 ms | 17 |
| Rápido, API de 400 ms | 3.650 ms | 3.800 ms | 15 |
| Rápido, API de 100 ms e alvo espelhado | 950 ms | 1.400 ms | 11 |

A cena plana acima do mínimo terminou com 16 comandos e dois episódios no preset rápido contra 36 e três no anterior. A posição estimada voltou à origem sem falso foco. Quando apareceu um alvo nítido na origem, o monitor saiu de WAIT SCENE e confirmou a referência em mais quatro comandos.

A compilação integral com os cabeçalhos Magic Lantern permanece pendente. O teste do loader exige a árvore Legacy. Os replays B1 e B2-A exigem o arquivo local `logs/SMTH001.LOG`. O build ARM exige também `600D_102.SYM`. Ver [desenvolvimento](DEVELOPMENT.md) e [validação](TESTING.md). Não publique esses arquivos privados.

## Roteiro físico após o build ARM

1. Verificar Build ID, versão do firmware e carregamento. Começar com DRY RUN, alvo texturizado no centro e exposição fixa. Confirmar zero chamadas físicas. Repetir em H.264.
2. Em LiveView, usar ACTIVE com um comando conforme acima. Filmar de fora a resposta aos passos 2 e 3 nas duas direções. Registrar lente, distância, luz e tempo. Confirmar STOP antes do teste contínuo.
3. Com o preset, testar início nítido, desfoque próximo e distante em ambos os sentidos. Manter alvo parado por 30 s, mover o alvo, depois recolocá-lo. Registrar comandos após HOLD, episódios, tempo até o pico, falhas e validade dos quadros. Repetir com HDMI e verificar se o centro de medição continua no alvo.
4. Testar H.264 manual com um comando antes do contínuo. No contínuo, fazer dois clipes curtos, conferir se o segundo começa e se ambos reproduzem sem corrupção. Parar se houver movimentos inesperados, aquecimento anormal ou travamento. Não descarregar o módulo com a tarefa ativa.
