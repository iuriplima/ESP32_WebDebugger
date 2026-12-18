# ESP32 Web Debugger

Depurador que roda dentro do próprio ESP32 e aparece numa página no navegador, pelo Wi-Fi.
Sem cabo de depuração: mostra onde cada núcleo está, as tarefas do FreeRTOS, variáveis ao vivo
(com edição), o código do projeto com pontos de parada, e o que aconteceu antes de um travamento
ou reset.

**[▶ Abrir a demonstração no navegador](https://iuriplima.github.io/ESP32_WebDebugger/)**: a página
de verdade, com um ESP32 simulado e o código da demo. Não precisa de placa.

> **Estado:** compila para ESP32, ESP32-S3 e ESP32-C3. A primeira versão rodou na placa da ECU
> (ESP32-S3); a aba Código, os pontos de parada, o passo a passo e a partida automática ainda não foram testados na placa.

## Como colocar no seu projeto

São dois passos. Não precisa mexer em nenhum arquivo do código.

### 1. Copiar a pasta

Copie a pasta **`lib/webdbg`** deste repositório para dentro da pasta **`lib/`** do seu projeto,
inteira, com tudo o que tem dentro:

```
SeuProjeto/
├── platformio.ini
├── src/
│   └── main.cpp
└── lib/
    └── webdbg/              <- a pasta copiada
        ├── library.json
        ├── extra_script.py
        ├── src/
        ├── tools/
        └── web/
```

Se o projeto guarda as bibliotecas em outra pasta (com `lib_extra_dirs`, por exemplo
`lib_extra_dirs = esp32/lib`), copie para essa pasta: `esp32/lib/webdbg`.

### 2. Acrescentar uma linha no `platformio.ini`

No ambiente (`[env:...]`) do ESP32 que você grava, acrescente:

```ini
lib_deps = webdbg
```

Exemplo de ambiente completo:

```ini
[env:esp32dev]
platform = espressif32@6.10.0
board = esp32dev
framework = arduino
monitor_speed = 115200
; Depurador web. Para tirar, comente a linha de baixo.
lib_deps = webdbg
```

Se o ambiente já tem um `lib_deps`, acrescente o `webdbg` na lista, numa linha própria:

```ini
lib_deps =
    outra_biblioteca
    webdbg
```

### 3. Gravar e abrir

Compile e grave como sempre (Upload). Depois:

- **Se o projeto não usa Wi-Fi:** conecte o celular ou o PC na rede **`ESP-DEBUG-xxxx`** (senha
  `debug1234`). A página abre sozinha; se não abrir, entre em `http://192.168.4.1`.
- **Se o projeto já cria a própria rede Wi-Fi:** conecte na rede do projeto. A página abre sozinha
  quando o projeto usa o `WebServer` do Arduino; se não abrir, entre em `http://<ip-do-esp>:8080`.

O endereço também aparece no monitor serial, numa linha que começa com `[webdbg]`.

### Para tirar

Comente a linha no `platformio.ini` e grave de novo:

```ini
; lib_deps = webdbg
```

O firmware volta a ser o de antes. A pasta `lib/webdbg` pode ficar no projeto: sem a linha, o
depurador não entra no firmware. (Se o código usar `DBG_TRACE`/`DBG_POINT`, só essas macros ficam,
sem efeito.)

**Requisitos:** ESP32, ESP32-S3 ou ESP32-C3, framework Arduino no PlatformIO. Testado com a
plataforma `espressif32@6.10.0` (Arduino-ESP32 2.0.17).

## O que a biblioteca faz sozinha

Com a linha ativa, a biblioteca faz sozinha (pelo `lib/webdbg/extra_script.py`):

- **sobe o depurador** logo depois do `initArduino()`, antes do `setup()` (o linker embrulha o
  `initArduino`; nada no seu código);
- **escolhe a rede:** espera até 5 s. Se o projeto ligar o Wi-Fi nesse tempo, usa a rede dele na
  porta 8080 (a 80 costuma ser do servidor web do projeto). Se não, cria a rede própria
  `ESP-DEBUG-xxxx` (senha `debug1234`) na porta 80;
- **portal cativo:** ao entrar na rede, o celular ou o PC abre a página sozinho. Com a rede própria,
  o depurador cuida de tudo. Com a rede do projeto, ele se pendura no `WebServer` do projeto
  quando o projeto chama `begin()` (as rotas do projeto não mudam);
- **pontos de parada:** compila os fontes do projeto (`src/` e as bibliotecas de dentro dele, como
  `lib/`) com `-fsanitize-coverage=trace-pc`;
- **nomes e código na página:** acrescenta ao `firmware.bin`, depois do fim da imagem, os nomes, os
  fontes do projeto e o mapa endereço → linha (o bootloader ignora esses bytes).

Opcional, no código: `DBG_TRACE();` registra "arquivo:linha" como o último ponto por onde a tarefa
passou, e `DBG_POINT("nome");` cria um ponto de parada com nome e contador de passagens. Eles precisam do
`#include "webdbg.h"`. Com o `lib_deps` comentado, o projeto continua compilando, mas o depurador não
sobe.

### Opções

Ficam em `lib/webdbg/src/webdbg_config.h` e se mudam por `build_flags`, sem editar o arquivo:

```ini
build_flags =
    -DWEBDBG_AP_PASS=\"outrasenha\"
    ; forcar a rede propria, mesmo que o projeto use Wi-Fi:
    -DWEBDBG_WIFI_MODE=0
    ; conectar numa rede existente:
    -DWEBDBG_WIFI_MODE=1 -DWEBDBG_STA_SSID=\"MinhaRede\" -DWEBDBG_STA_PASS=\"senha\"
    ; porta fixa:
    -DWEBDBG_PORT=8081
    ; so leitura:
    -DWEBDBG_ALLOW_WRITE=0
```

Sem o `lib_deps` (por exemplo, para controlar a hora em que sobe), dá para chamar `webdbg_start()`
no código; aí os pontos de parada e os nomes no `.bin` não são ligados.

## Esta demonstração

O projeto usa a plataforma `espressif32@6.10.0` com o framework Arduino (Arduino-ESP32 2.0.17).
A versão fica fixa no `platformio.ini` de propósito: com o que já está instalado, a compilação
não baixa nada.

```
pio run -e esp32dev              # ou esp32s3 / esp32c3
pio run -e esp32dev -t upload
pio device monitor -e esp32dev
```

A demo não usa Wi-Fi, então o depurador cria a rede própria: conecte na `ESP-DEBUG-xxxx` e a página
abre sozinha. `src/demo.c` tem três tarefas mexendo em variáveis (`g_contador`, `g_temperatura`,
`g_acel`, `g_mensagem`...). Altere `g_demo_modo` na aba Variáveis:

- **`1`**: a tarefa `trabalho` entra num laço infinito em `funcao_que_trava()`. A aba "Onde está"
  mostra o núcleo 1 preso nessa função. Uns 5 s depois o watchdog reinicia o chip, e a aba
  "Caixa-preta" mostra que o núcleo estava em `funcao_que_trava`, na tarefa `trabalho`.
- **`2`**: a tarefa escreve num ponteiro nulo. O chip reinicia e a aba "Core dump" mostra a
  exceção e a pilha de chamadas até `funcao_que_quebra`.

### Demonstração online

O [link da demonstração](https://iuriplima.github.io/ESP32_WebDebugger/) abre esta mesma página com
um ESP32 simulado no navegador (`demo/demo.js`): as tarefas, as variáveis e o código são os da demo,
com os nomes e endereços reais do firmware. Os pontos de parada, o `g_demo_modo` (travar ou falhar),
a caixa-preta e o core dump funcionam como na placa.

A página publicada não consegue falar com uma placa de verdade: o GitHub Pages é https, e o navegador
bloqueia uma página https de abrir o websocket sem criptografia do ESP32. Com a placa, a página vem
da própria placa (entrando na rede dela).

Para atualizar a demonstração depois de mudar a página ou a demo:

```
pio run -e esp32dev
python demo/build_site.py        # gera demo/_site
```

e publicar o conteúdo de `demo/_site` no branch `gh-pages` do repositório.

## O que a página mostra

| Aba | Conteúdo |
|---|---|
| **Tarefas** | Cada tarefa do FreeRTOS: estado, núcleo, prioridade, CPU %, sobra de pilha, onde está agora, função em que passa mais tempo e o último `DBG_TRACE()`. O ⏸ pausa a tarefa no próximo ○ que ela executar |
| **Código** | Os arquivos `.c`/`.cpp` do projeto, com realce. Clicar no ○ de uma linha liga um ponto de parada nela: a tarefa que chegar na linha fica parada antes de executá-la até clicar em Continuar (o resto segue rodando), e o topo da página mostra quem parou, onde, a pilha, o caminho até ali e os parâmetros e variáveis locais da função parada. Uma barra fixa no topo do código, como a do VS Code, tem ▶ Continuar, ⏸ Pausar (escolhendo a tarefa), ⤼ Próxima linha, ↘ Entrar e ↗ Sair, acesos só quando fazem sentido, e **⟲ Reiniciar parado no início**: o ESP32 reinicia e para no começo do `setup()`, como um depurador, esperando o ▶ (a caixa **sempre parar no início** faz isso em todo boot). Parada, a tarefa anda passo a passo como no VS Code: **Próxima linha** (F10), **Entrar** (F11), **Sair da função** (Shift+F11) e **Continuar** (F5); o botão direito numa linha tem **Executar até aqui**. Passar o mouse sobre uma variável global, `static` ou local da tarefa parada mostra o valor atual, com o tipo dela (struct, vetor, texto, float...). Pelo mesmo menu, **Ponto de log** (◉): a tarefa passa sem parar e cada passagem aparece num log ao vivo, com a hora, a tarefa e até 4 variáveis escolhidas. A caixa **linhas que rodaram** marca o número da linha em verde se ela já executou (o mouse mostra quantas vezes) e em vermelho se ainda não, com a porcentagem por arquivo. Os ◇ são os `DBG_POINT`. Uma faixa azul mostra em que linhas o processador passa mais tempo |
| **Onde está** | Por núcleo: o que está rodando agora, % por tarefa e as funções que mais aparecem. Avisa "parece preso" quando uma função ocupa 90%+ do núcleo por 2 s |
| **Variáveis** | Procura variáveis globais e `static` pelo nome, mostra o valor ao vivo (com gráfico) e permite alterar. Tipos: inteiros, float, bool, texto, hex, vetores (`índice=valor` para alterar um item) |
| **Pontos de parada** | Lista das linhas com ponto de parada, dos pontos de log e dos `DBG_POINT("nome")`, com passagens e situação |
| **Caixa-preta e core dump** | As últimas amostras de cada núcleo antes do último reset (sobrevivem ao reset na memória RTC), o **caminho até o reset** (as últimas linhas do projeto que cada núcleo executou, com laços agrupados) e o core dump da flash com a pilha de chamadas. Dá para baixar o core dump |
| **Memória** | Leitura de qualquer endereço de RAM ou flash de dados, por endereço ou nome de variável |

O botão 🌙 no topo liga o modo noturno (sem escolher, a página segue o tema do sistema).

Os nomes de função vêm com "arquivo:linha" clicável, que abre a linha na aba Código. Num firmware
sem os dados embutidos, o botão **Carregar .elf** traz os nomes à mão
(`.pio/build/<env>/firmware.elf`).

## Como funciona

- **Amostragem de PC:** a cada tick do FreeRTOS (1 ms) um gancho na interrupção do tick lê, no
  frame salvo da tarefa interrompida, o PC e o endereço de retorno. Isso roda nos dois núcleos e
  alimenta "Onde está", a CPU %, a faixa de tempo por linha e a caixa-preta. O gancho fica na IRAM
  para não travar durante gravações na flash.
- **Pontos de parada:** com `-fsanitize-coverage=trace-pc`, o compilador chama
  `__sanitizer_cov_trace_pc` no início de cada bloco de código do projeto (entrada de função, cada
  `if`/`else`, volta de laço, `case`...). Na compilação, o script acha no `.elf` o endereço de cada
  chamada e a linha dela; clicar numa linha manda ao ESP32 os endereços dos blocos que começam ali.
  Se o endereço estiver na lista, a tarefa dorme ali até o Continuar.
- **Passo a passo:** o Continuar pode levar um passo. A tarefa segue e para no próximo bloco que
  ela mesma executar, escolhido pelo ponteiro de pilha lido no gancho (a pilha cresce para baixo):
  "Entrar" para em qualquer bloco; "Próxima linha" só com a pilha igual ou acima da de onde saiu
  (a mesma função, ou quem chamou depois do retorno), pulando o que as funções chamadas fazem;
  "Sair" só com a pilha acima. As outras tarefas seguem rodando. "Pausar" (aba Tarefas) e "Executar
  até aqui" usam o mesmo mecanismo: param no próximo bloco, ou só num dos blocos da linha escolhida.
- **Parar no início:** a escolha fica na NVS do ESP32. No boot, antes do `setup()`, o depurador arma
  uma parada no primeiro bloco do projeto que a `loopTask` executar. Como o `setup()` parado não liga
  o Wi-Fi do projeto, o depurador sobe a mesma rede que o projeto usou da última vez (também guardada
  na NVS) com o depurador na mesma porta; quando o `setup()` roda, ele liga a rede igual. Sem rede
  guardada, sobe a rede própria do depurador.
- **Pontos de log:** no mesmo gancho de bloco; se o endereço é de um ponto de log, o ESP32 copia as
  variáveis escolhidas e grava hora e tarefa num buffer circular de 128 registros (vale também em
  interrupção), e a página busca os novos a cada meio segundo.
- **Caminho até a falha:** o gancho de bloco guarda os últimos 128 blocos de cada núcleo (endereço,
  tarefa e quantas vezes seguidas) num anel na `.noinit`, RAM interna que o boot não zera: depois de
  panic ou watchdog, o anel de antes do reset continua lá e é copiado no início do boot.
- **Linhas que rodaram:** ligada, o gancho de bloco soma 1 numa tabela (endereço do bloco → vezes),
  alocada na RAM interna na primeira vez; a página busca a tabela e soma por linha.
- **Variáveis locais:** na parada, o ESP32 guarda os registradores da função parada (Xtensa:
  força as janelas de registradores para a pilha e lê `a0`..`a7`; RISC-V: o gancho em assembly salva
  `s0`..`s11`). A página avalia onde o DWARF diz que cada variável está naquele endereço (registrador,
  pilha pelo CFA do `.debug_frame`, constante) e lê a memória que precisar.
- **Caixa-preta:** as últimas 64 amostras de cada núcleo e os nomes das tarefas ficam numa área
  da memória RTC que não é zerada no reset.
- **Dados de depuração:** `lib/webdbg/tools/webdbg_symbols.py` lê do `.elf` a tabela de símbolos e,
  do DWARF, a tabela de linhas, as opções de compilação de cada arquivo e
  (`lib/webdbg/tools/webdbg_dwarf.py`) os tipos, as variáveis globais e as locais de cada função, com
  onde ficam. O ESP32 serve isso em `/symbols.json`.
- **Página:** um único arquivo (`lib/webdbg/web/index.html`, sem internet, sem bibliotecas
  externas) embutido no firmware. Ela conversa com o ESP32 por websocket; o protocolo está em
  [docs/protocolo.md](docs/protocolo.md).

## Limitações conhecidas

- **Pontos de parada:** nas linhas onde começa um bloco de código (as que têm ○). Declarações,
  comentários, continuação de uma expressão e linhas que o otimizador juntou com outras não têm.
  No máximo 32 endereços ligados ao mesmo tempo (uma linha pode ter mais de um). Bibliotecas
  baixadas (`.pio/libdeps`) e o framework ficam sem os ganchos. Não ponha ponto em código que roda
  com interrupções desligadas ou dentro de seção crítica.
- **Parar no início:** com a caixa "sempre parar no início", nenhum boot roda o projeto até alguém dar
  ▶ na página; não deixe ligada fora da bancada. No boot parado, o portal cativo não abre a página
  sozinho na rede do projeto (quem atende a porta 80 é o servidor do projeto, que ainda não subiu):
  entre em `http://192.168.4.1:8080`. Na primeira vez num projeto que usa Wi-Fi, ligue uma vez
  normalmente para o depurador guardar a rede.
- **Pontos de log:** até 16 endereços; as variáveis registradas são globais ou `static` na RAM interna,
  de até 8 bytes cada (32 no total). Se uma linha passar muito rápido, os registros mais antigos
  são sobrescritos antes da página buscar (ela avisa quantos perdeu). Gastam uns 7 kB de RAM.
- **Caminho até a falha:** fica ligado por padrão (é o que pega um crash inesperado), o que faz o
  gancho de bloco gravar 2 ou 3 palavras a cada bloco do projeto. Para deixar o gancho mais leve,
  `build_flags = -DWEBDBG_TRAIL=0`. Não sobrevive a falta de energia; um laço de 2 a 6 linhas que se
  repete ocupa o anel inteiro (aparece como ↻).
- **Linhas que rodaram:** a contagem é aproximada (os dois núcleos somam sem trava, para não pesar) e
  só conta a partir de quando foi ligada. A tabela gasta 8 bytes por bloco, com folga (até 64 kB),
  e fica alocada até o próximo reset. Enquanto ligada, cada bloco do projeto roda um pouco mais devagar.
- **Variáveis locais:** só da função onde a tarefa parou (não dos níveis de cima da pilha). Com a
  otimização `-Os`, parte delas o compilador tira do ponto ou deixa num registrador que a chamada do
  gancho usa; aparecem como "otimizada" ou "sem valor aqui", como no GDB. Para ver quase todas,
  compile o projeto com `build_flags = -Og` enquanto depura. A leitura dos registradores no Xtensa
  (janelas de registradores) segue o ABI e o DWARF conferidos no `.elf`, mas ainda não foi validada na
  placa.
- **Passo a passo:** anda de ○ em ○, não de linha em linha: linhas seguidas sem desvio formam um só
  bloco. Se a tarefa voltar para código fora do projeto (por exemplo, sair do `loop()` ou de uma
  tarefa), o passo só termina quando ela entrar de novo no código do projeto; a página mostra
  "andando…" e o botão **Deixar seguir** desiste do passo.
- **Partida automática:** se o projeto só ligar o Wi-Fi depois de 5 s, o depurador já terá criado a
  rede própria. Nesse caso force o modo com `-DWEBDBG_WIFI_MODE=2` (espera o Wi-Fi do projeto) ou
  aumente `-DWEBDBG_AUTO_WAIT_MS`. O portal só se pendura no `WebServer` do Arduino.
- **A leitura do PC no tick** se baseia em como o FreeRTOS do ESP-IDF salva o contexto (conferido
  nos fontes do port); falta validar em bancada, principalmente no ESP32-C3.
- No Arduino 2.x a lista de tarefas usa o "snapshot" do FreeRTOS, que não trava o kernel: uma
  tarefa criada ou apagada exatamente durante a leitura pode faltar numa atualização.
- O watchdog do Arduino é fixo em 5 s e a otimização é `-Os`. Variáveis locais não aparecem; as
  globais e `static` sim.
- `DBG_POINT` e `DBG_TRACE` não podem ser usados dentro de interrupção.
- Uma tarefa parada (num ponto ou entre passos) que esteja vigiada pelo watchdog dispara o watchdog.
- A página lê e escreve a memória do chip: deixe a senha do AP ou use `WEBDBG_ALLOW_WRITE=0`, e
  não deixe o depurador ligado em produção.

## Estrutura

```
lib/webdbg/                 a biblioteca (copie esta pasta)
    library.json            manifesto + extraScript
    extra_script.py         liga tudo quando "webdbg" esta no lib_deps
    src/                    o depurador (C/C++)
    web/index.html          a pagina
    tools/webdbg_symbols.py dados de depuracao no firmware.bin
src/                        demonstracao (main.cpp + demo.c)
demo/                       demonstracao online: ESP32 simulado (demo.js) e montagem do site
docs/                       protocolo entre pagina e ESP32
```
