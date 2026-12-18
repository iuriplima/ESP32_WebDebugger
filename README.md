# ESP32 Web Debugger

Depurador que roda dentro do próprio ESP32 e aparece numa página no navegador, pelo Wi-Fi.
Sem cabo de depuração: mostra onde cada núcleo está, as tarefas do FreeRTOS, variáveis ao vivo
(com edição), pontos de parada por software, e o que aconteceu antes de um travamento ou reset.

> **Estado:** compila para ESP32, ESP32-S3 e ESP32-C3. **Ainda não foi testado na placa.**

## Compilar e gravar

O projeto usa a plataforma `espressif32@6.10.0` com o framework Arduino (Arduino-ESP32 2.0.17).
A versão fica fixa no `platformio.ini` de propósito: com o que já está instalado, a compilação
não baixa nada.

```
pio run -e esp32dev              # ou esp32s3 / esp32c3
pio run -e esp32dev -t upload
pio device monitor -e esp32dev
```

Depois é só **conectar o celular ou o PC na rede `ESP-DEBUG-xxxx`** (senha `debug1234`): a página
abre sozinha (portal cativo), já com os nomes de funções e variáveis. Se o sistema não abrir,
entre em `http://192.168.4.1`; o endereço também aparece no monitor serial.

Os nomes vêm do próprio firmware: o `scripts/webdbg_symbols.py` acrescenta ao `firmware.bin`, depois
do fim da imagem, a tabela de símbolos do `.elf` compactada (uns 80 kB). O bootloader ignora esses
bytes, então o firmware e os endereços não mudam. Num firmware compilado sem esse script, o botão
**Carregar .elf** faz o mesmo à mão (`.pio/build/<env>/firmware.elf`).

## O que a página mostra

| Aba | Conteúdo |
|---|---|
| **Tarefas** | Cada tarefa do FreeRTOS: estado, núcleo, prioridade, CPU %, sobra de pilha, onde está agora, função em que passa mais tempo e o último `DBG_TRACE()` |
| **Onde está** | Por núcleo: o que está rodando agora, % por tarefa e as funções que mais aparecem. Avisa "parece preso" quando uma função ocupa 90%+ do núcleo por 2 s |
| **Variáveis** | Procura variáveis globais e `static` pelo nome, mostra o valor ao vivo (com gráfico) e permite alterar. Tipos: inteiros, float, bool, texto, hex, vetores (`índice=valor` para alterar um item) |
| **Código** | Os arquivos do projeto, com realce. Clicar no ○ da primeira linha de uma função liga um ponto de parada: a tarefa que entrar nela fica parada até clicar em Continuar (o resto segue rodando), e o topo da página mostra quem parou, quem chamou e a pilha. Os ◇ são os `DBG_POINT`. Uma faixa azul mostra em que linhas o processador passa mais tempo |
| **Pontos de parada** | Lista dos pontos de função ativos e dos `DBG_POINT("nome")`, com passagens e situação |
| **Caixa-preta e core dump** | As últimas amostras de cada núcleo antes do último reset (sobrevivem ao reset na memória RTC), e o core dump da flash com a pilha de chamadas. Dá para baixar o core dump |
| **Memória** | Leitura de qualquer endereço de RAM ou flash de dados, por endereço ou nome de variável |

## Testar com a demonstração

A demo (`src/demo.c`) tem três tarefas mexendo em variáveis (`g_contador`, `g_temperatura`,
`g_acel`, `g_mensagem`...). Para ver o depurador trabalhando, altere `g_demo_modo` na aba Variáveis:

- **`1`**: a tarefa `trabalho` entra num laço infinito em `funcao_que_trava()`. A aba "Onde está"
  mostra o núcleo 1 preso nessa função. Uns 5 s depois o watchdog reinicia o chip, e a aba
  "Caixa-preta" mostra que o núcleo estava em `funcao_que_trava`, na tarefa `trabalho`.
- **`2`**: a tarefa escreve num ponteiro nulo. O chip reinicia e a aba "Core dump" mostra a
  exceção e a pilha de chamadas até `funcao_que_quebra`.

## Usar no seu projeto

1. Copie a pasta `lib/webdbg` e os scripts `embed_web.py` e `webdbg_symbols.py`, e acrescente no
   `platformio.ini`:
   ```ini
   extra_scripts =
       pre:scripts/embed_web.py
       post:scripts/webdbg_symbols.py
   ; pontos de parada clicando na funcao (aba Codigo): so os fontes do projeto ganham o gancho
   build_src_flags = -finstrument-functions -finstrument-functions-exclude-file-list=.platformio
   ```
2. No `setup()`: `webdbg_start();`
3. Onde quiser acompanhar:
   - `DBG_TRACE();` registra "arquivo:linha" como o último ponto por onde a tarefa passou;
   - `DBG_POINT("nome");` cria um ponto de parada controlado pela página.

As opções ficam em `lib/webdbg/src/webdbg_config.h` e se mudam por `build_flags`, sem editar o
arquivo:

```ini
build_flags =
    -DWEBDBG_AP_PASS=\"outrasenha\"
    ; conectar numa rede existente em vez de criar a propria:
    -DWEBDBG_WIFI_MODE=1 -DWEBDBG_STA_SSID=\"MinhaRede\" -DWEBDBG_STA_PASS=\"senha\"
    ; so leitura:
    -DWEBDBG_ALLOW_WRITE=0
```

**Projeto que já tem Wi-Fi e servidor web:** use `-DWEBDBG_WIFI_MODE=2 -DWEBDBG_PORT=8080`. O
depurador aproveita a rede da aplicação e atende em `http://<ip-do-esp>:8080`, sem disputar a
porta 80. Nesse modo, chame `webdbg_start()` **depois** que a aplicação ligar o Wi-Fi. Para a
página abrir sozinha ao entrar na rede, chame também `webdbg_captive_attach(servidor)` com o
`WebServer` da aplicação: ele registra nesse servidor as rotas que os celulares e PCs usam para
testar a conexão (redirecionando para o depurador) e liga o DNS do portal. As outras rotas da
aplicação continuam funcionando, e a página do depurador ganha um link para a da aplicação.

Para regenerar a página embutida sem o pre-script: `python scripts/embed_web.py`.

## Como funciona

- **Amostragem de PC:** a cada tick do FreeRTOS (1 ms) um gancho na interrupção do tick lê, no
  frame salvo da tarefa interrompida, o PC e o endereço de retorno. Isso roda nos dois núcleos e
  alimenta "Onde está", a CPU % e a caixa-preta. O gancho fica na IRAM para não travar durante
  gravações na flash.
- **Caixa-preta:** as últimas 64 amostras de cada núcleo e os nomes das tarefas ficam numa área
  da memória RTC que não é zerada no reset.
- **Página:** um único arquivo (`lib/webdbg/web/index.html`, sem internet, sem bibliotecas
  externas) embutido no firmware pelo `scripts/embed_web.py`. Ela conversa com o ESP32 por
  websocket; o protocolo está em [docs/protocolo.md](docs/protocolo.md).
- O `.elf` é lido no próprio navegador: a tabela de símbolos vira a lista de funções e variáveis.

## Limitações conhecidas

- **Pontos de parada:** só na entrada de funções dos arquivos compilados com
  `-finstrument-functions` (os do `src`; bibliotecas em `lib/` ficam sem o gancho e aparecem com
  "·") e nos `DBG_POINT`. Sem JTAG não dá para parar no meio de uma linha qualquer, andar passo a
  passo nem ver variáveis locais. Não ponha ponto numa função chamada com interrupções desligadas
  ou dentro de seção crítica. O gancho custa algumas instruções a cada chamada de função do projeto.

- **Não testado na placa ainda.** A leitura do PC no tick se baseia em como o FreeRTOS do ESP-IDF
  salva o contexto (conferido nos fontes do port), mas precisa de validação em bancada,
  principalmente no ESP32-C3.
- No Arduino 2.x a lista de tarefas usa o "snapshot" do FreeRTOS, que não trava o kernel: uma
  tarefa criada ou apagada exatamente durante a leitura pode faltar numa atualização.
- O watchdog do Arduino é fixo em 5 s e a otimização é `-Os`. Variáveis locais não aparecem; as
  globais e `static` sim.
- `DBG_POINT` e `DBG_TRACE` não podem ser usados dentro de interrupção.
- Uma tarefa parada num `DBG_POINT` que esteja vigiada pelo watchdog dispara o watchdog.
- A página lê e escreve a memória do chip: deixe a senha do AP ou use `WEBDBG_ALLOW_WRITE=0`, e
  não deixe o depurador ligado em produção.

## Estrutura

```
lib/webdbg/src/   o depurador (C), reutilizavel
lib/webdbg/web/   a pagina (index.html)
scripts/          embed_web.py: embute a pagina no firmware
src/              demonstracao (main.cpp + demo.c)
docs/             protocolo entre pagina e ESP32
```
