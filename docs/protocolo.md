# Protocolo entre a página e o ESP32

A página abre um websocket em `ws://<ip>/ws` e manda comandos em JSON. Cada comando leva um `id`;
a resposta devolve o mesmo `id` com `"ok": true` e os dados, ou `"ok": false` e `"err"`.

```json
→ {"id": 7, "cmd": "read", "addr": 1073470524, "len": 4}
← {"id": 7, "ok": true, "addr": 1073470524, "hex": "2a000000"}
```

Números de endereço vão em decimal (JSON não tem hex). Dados binários vão como texto hex, na ordem
da memória (little-endian).

## Comandos

| Comando | Parâmetros | Resposta |
|---|---|---|
| `info` | — | `chip`, `cores`, `arch` (`xtensa`/`riscv`), `idf`, `app`, `ver`, `built`, `elf_sha256`, `reset`, `reset_str`, `uptime_ms`, `tick_hz`, `heap_free`, `heap_min`, `heap_largest`, `net`, `write`, `samples_cap`, `bb`, `fbp` (o projeto tem os ganchos dos pontos de parada), `step` (aceita passo a passo: `-fsanitize-coverage=trace-pc`), `bootstop` (parar no início: 0 não, 1 sempre, 2 só no próximo boot) |
| `tasks` | — | `tick`, `tasks[]` |
| `samples` | `since: [seq0, seq1]` | `cores[]`: `first` (nº da 1ª amostra), `n`, `hex` (n × 24 dígitos) |
| `read` | `addr`, `len` (≤ 1024) | `hex` |
| `readm` | `items: [[addr, len], ...]` (≤ 64 itens, ≤ 4096 bytes no total) | `vals[]`: hex ou `null` se o endereço não puder ser lido |
| `write` | `addr`, `hex` | — (só RAM de dados; desligável com `WEBDBG_ALLOW_WRITE=0`) |
| `points` | — | `points[]` (DBG_POINT): `p` (id), `name`, `file`, `path`, `line`, `hits`, `en`, `paused` (nome da tarefa parada ou `null`); `fbp[]`: endereços de parada ativos; `stops[]`: tarefas paradas: `i` (posição), `h`, `task`, `fn` (endereço de parada), `caller` (0 nos pontos por linha), `ms`, `step` (0 = parou num ponto; 1/2/3/5 = chegou por um passo; 4 = pausada; 6 = parada no início), `canstep` (aceita passo), `n` (número da parada: muda a cada parada, mesmo no mesmo endereço), `bt[]` (pilha, só Xtensa), `fsp` (ponteiro de pilha da função parada), `regs[]` (Xtensa: a0..a7; RISC-V: s0..s11; vazio se não capturados); `steps[]`: tarefas andando um passo: `h`, `task`, `mode`, `ms` |
| `point` | `p`, `en` | ativa/desativa o DBG_POINT |
| `go` | `p` | solta a tarefa parada no DBG_POINT |
| `fbp` | `set: [end, ...]` (≤ 32) | troca a lista de endereços de parada. Cada endereço é o de retorno de uma chamada a `__sanitizer_cov_trace_pc` (o `bp` do `/symbols.json` diz a linha de cada um); num firmware com `-finstrument-functions`, o endereço da função |
| `fgo` | `i` (`-1` = todas) | solta a tarefa parada num ponto de parada |
| `fstep` | `i`, `mode` (1 entrar, 2 próxima linha, 3 sair, 5 executar até aqui), `to` (no modo 5: endereços da linha, até 8) | solta a tarefa para andar um passo; ela para de novo no próximo bloco conforme o modo (erro se a parada não aceita passo) |
| `lp` | `set: [{a: endereço, v: [[endereço da variável, bytes], ...]}, ...]` (até 16 pontos, 4 variáveis de até 8 bytes, 32 no total, só RAM interna) | troca os pontos de log |
| `lplog` | `since` (número do registro) | `n` (pontos de log ativos), `next`, `lost` (registros sobrescritos antes de serem lidos), `now` (tick), `recs: [[número, endereço, tarefa (0 = interrupção), tick, bytes das variáveis em hex], ...]` (até 48 por vez) |
| `cov` | `on`, `n` (blocos do projeto, para o tamanho da tabela), `reset` | liga ou desliga a contagem de passagens por bloco; `on`, `size`, `full` (tabela cheia) |
| `covget` | `from` (posição na tabela) | `on`, `full`, `next` (-1 = fim), `hex`: pares (endereço, contagem) em u32 little-endian, até 256 por vez |
| `trail` | `last` (o de antes do reset), `on` (opcional: liga/desliga a gravação) | `on`, `cores[]`: por núcleo, trios (endereço, tarefa, repetições seguidas) do mais antigo ao mais novo, ou `null` se não há |
| `bootstop` | `mode` (0 não para, 1 sempre, 2 só no próximo boot) | grava na NVS se o boot para no começo do `setup()`; a parada vem com `step` 6 |
| `fpause` | `h` (tarefa) | pausa uma tarefa rodando: ela para no próximo bloco do projeto que executar (`steps[]` com `mode` 4 enquanto não chega) |
| `fstepx` | `h` (tarefa; `0` = todas) | desiste do passo: a tarefa segue sem parar |
| `blackbox` | — | `valid`, `reason`, `reason_str`, `uptime_ms`, `cores[]` (`seq`, `n`, `hex`), `names[]` (`[tcb, "nome"]`) |
| `coredump` | — | `present`, `size`, `valid`, `task`, `pc`, `elf_sha256`; Xtensa: `cause`, `vaddr`, `bt[]`, `corrupted`; RISC-V: `mcause`, `mtval`, `ra`, `sp`, `stack` (hex) |
| `coredump_erase` | — | — |
| `restart` | — | reinicia o chip 300 ms depois de responder |

### Tarefa (`tasks[]`)

| Campo | Significado |
|---|---|
| `h` | handle (endereço do TCB) |
| `name`, `state`, `prio` | nome, estado (0 rodando, 1 pronta, 2 bloqueada, 3 suspensa, 4 apagada) e prioridade |
| `aff` | núcleo fixo (-1 = qualquer) |
| `on` | núcleo em que está rodando agora (-1 = não está) |
| `stack` | menor sobra de pilha já registrada, em bytes |
| `pc`, `ra` | onde está: amostra mais recente (se rodando) ou frame salvo na última troca de contexto |
| `tf`, `tl`, `ta` | último `DBG_TRACE()`: arquivo, linha e há quantos ms |

A CPU % de cada tarefa a página calcula pelas amostras (fração do último segundo em que cada
tarefa estava rodando em cada núcleo), porque o Arduino 2.x não liga o contador de tempo do FreeRTOS.

### Amostras

Cada amostra são 3 palavras de 32 bits little-endian: `pc`, `ra` (endereço de retorno, 0 se
desconhecido) e o TCB da tarefa. A página guarda `first + n` de cada núcleo e manda de volta no
próximo `since`; se ela atrasar, o ESP devolve a partir da mais antiga que ainda tem.

## Outras rotas HTTP

| Rota | Conteúdo |
|---|---|
| `GET /` | a página |
| `GET /coredump.bin` | o core dump cru da flash, para `esp-coredump info_corefile -t raw -c coredump.bin firmware.elf` |
| `GET /symbols.json` | nomes, fontes do projeto e mapa endereço → linha (gzip), acrescentados ao `firmware.bin` pelo `lib/webdbg/tools/webdbg_symbols.py`; `bp` = trincas (endereço de parada, arquivo, linha); 404 se o firmware não tiver |
