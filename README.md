# ESP32 Web Debugger

Depurador que roda dentro do próprio ESP32 e aparece numa página no navegador, pelo Wi-Fi.
Sem cabo de depuração: mostra onde cada núcleo está, as tarefas do FreeRTOS, variáveis ao vivo
(com edição), o código do projeto com pontos de parada, e o que aconteceu antes de um travamento
ou reset.

> **Estado:** compila para ESP32, ESP32-S3 e ESP32-C3. A primeira versão rodou na placa da ECU
> (ESP32-S3); a aba Código, os pontos de parada e a partida automática ainda não foram testados na placa.

## Usar em qualquer projeto (Arduino, PlatformIO)

1. Copie a pasta **`lib/webdbg`** para a pasta de bibliotecas do projeto (`lib/`, ou a pasta de
   `lib_extra_dirs`).
2. No ambiente do `platformio.ini`, acrescente **uma linha**:
   ```ini
   lib_deps = webdbg
   ```

Pronto: não precisa mexer no código. Para tirar, **comente essa linha**: o firmware volta a ser
exatamente o de antes.

Com a linha ativa, a biblioteca faz sozinha (pelo `lib/webdbg/extra_script.py`):

- **sobe o depurador** logo depois do `initArduino()`, antes do `setup()` (o linker embrulha o
  `initArduino`; nada no seu código);
- **escolhe a rede:** espera até 5 s. Se o projeto ligar o Wi-Fi nesse tempo, usa a rede dele na
  porta 8080 (a 80 costuma ser do servidor web do projeto). Se não, cria a rede própria
  `ESP-DEBUG-xxxx` (senha `debug1234`) na porta 80;
- **portal cativo:** ao entrar na rede, o celular ou o PC abre a página sozinho. Com a rede própria,
  o depurador cuida de tudo. Com a rede do projeto, ele se pendura no `WebServer` do projeto
  quando o projeto chama `begin()` (as rotas do projeto não mudam);
- **pontos de parada:** compila os fontes do projeto com `-finstrument-functions`;
- **nomes e código na página:** acrescenta ao `firmware.bin`, depois do fim da imagem, os nomes, os
  fontes do projeto e o mapa endereço → linha (o bootloader ignora esses bytes).

Opcional, no código: `DBG_TRACE();` registra "arquivo:linha" como o último ponto por onde a tarefa
passou, e `DBG_POINT("nome");` cria um ponto de parada no meio de uma função. Eles precisam do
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

## O que a página mostra

| Aba | Conteúdo |
|---|---|
| **Tarefas** | Cada tarefa do FreeRTOS: estado, núcleo, prioridade, CPU %, sobra de pilha, onde está agora, função em que passa mais tempo e o último `DBG_TRACE()` |
| **Código** | Os arquivos do projeto, com realce. Clicar no ○ da primeira linha de uma função liga um ponto de parada: a tarefa que entrar nela fica parada até clicar em Continuar (o resto segue rodando), e o topo da página mostra quem parou, quem chamou e a pilha. Os ◇ são os `DBG_POINT`. Uma faixa azul mostra em que linhas o processador passa mais tempo |
| **Onde está** | Por núcleo: o que está rodando agora, % por tarefa e as funções que mais aparecem. Avisa "parece preso" quando uma função ocupa 90%+ do núcleo por 2 s |
| **Variáveis** | Procura variáveis globais e `static` pelo nome, mostra o valor ao vivo (com gráfico) e permite alterar. Tipos: inteiros, float, bool, texto, hex, vetores (`índice=valor` para alterar um item) |
| **Pontos de parada** | Lista dos pontos de função ativos e dos `DBG_POINT("nome")`, com passagens e situação |
| **Caixa-preta e core dump** | As últimas amostras de cada núcleo antes do último reset (sobrevivem ao reset na memória RTC), e o core dump da flash com a pilha de chamadas. Dá para baixar o core dump |
| **Memória** | Leitura de qualquer endereço de RAM ou flash de dados, por endereço ou nome de variável |

Os nomes de função vêm com "arquivo:linha" clicável, que abre a linha na aba Código. Num firmware
sem os dados embutidos, o botão **Carregar .elf** traz os nomes à mão
(`.pio/build/<env>/firmware.elf`).

## Como funciona

- **Amostragem de PC:** a cada tick do FreeRTOS (1 ms) um gancho na interrupção do tick lê, no
  frame salvo da tarefa interrompida, o PC e o endereço de retorno. Isso roda nos dois núcleos e
  alimenta "Onde está", a CPU %, a faixa de tempo por linha e a caixa-preta. O gancho fica na IRAM
  para não travar durante gravações na flash.
- **Pontos de parada:** com `-finstrument-functions`, o compilador chama
  `__cyg_profile_func_enter` no início de cada função do projeto. Se a função estiver na lista
  ligada pela página, a tarefa dorme ali até o Continuar.
- **Caixa-preta:** as últimas 64 amostras de cada núcleo e os nomes das tarefas ficam numa área
  da memória RTC que não é zerada no reset.
- **Dados de depuração:** `lib/webdbg/tools/webdbg_symbols.py` lê do `.elf` a tabela de símbolos e,
  do DWARF, a tabela de linhas e as opções de compilação de cada arquivo. O ESP32 serve isso em
  `/symbols.json`.
- **Página:** um único arquivo (`lib/webdbg/web/index.html`, sem internet, sem bibliotecas
  externas) embutido no firmware. Ela conversa com o ESP32 por websocket; o protocolo está em
  [docs/protocolo.md](docs/protocolo.md).

## Limitações conhecidas

- **Pontos de parada:** só na entrada de funções dos fontes do projeto (bibliotecas de `lib/` ficam
  sem o gancho e aparecem com "·") e nos `DBG_POINT`. Sem JTAG não dá para parar no meio de uma
  linha qualquer, andar passo a passo nem ver variáveis locais. Não ponha ponto numa função
  chamada com interrupções desligadas ou dentro de seção crítica.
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
- Uma tarefa parada num ponto de parada que esteja vigiada pelo watchdog dispara o watchdog.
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
docs/                       protocolo entre pagina e ESP32
```
