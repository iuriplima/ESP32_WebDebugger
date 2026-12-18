/*
 * webdbg_breaks.c: pontos de parada ligados pela pagina (aba Codigo).
 *
 * Os fontes do projeto sao compilados com -fsanitize-coverage=trace-pc (o extra_script.py liga): o
 * compilador chama __sanitizer_cov_trace_pc no inicio de cada bloco de codigo. Se o endereco do bloco
 * estiver na lista de pontos ativos, a tarefa que chegou nele fica parada (dormindo) ate a pagina
 * mandar continuar; as outras tarefas seguem rodando. Nada disto vale para interrupcoes.
 * (__cyg_profile_func_enter atende quem compilar com -finstrument-functions: ponto na entrada da funcao.)
 *
 * Estas funcoes rodam a cada bloco executado do projeto: o caminho comum (nenhum ponto ativo) so le
 * uma variavel. Ficam na IRAM porque funcoes IRAM_ATTR do projeto tambem sao instrumentadas.
 */
#include <string.h>
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "webdbg_priv.h"
#if __XTENSA__
#include "esp_debug_helpers.h"
#endif

#define NOINSTR __attribute__((no_instrument_function))

static DRAM_ATTR uint32_t s_fbp[WEBDBG_MAX_FBP];
static DRAM_ATTR volatile int s_fbp_count;
static DRAM_ATTR volatile bool s_fbp_seen;   /* o projeto foi compilado com -finstrument-functions */
static webdbg_stop_t s_stops[WEBDBG_MAX_STOPS];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

IRAM_ATTR NOINSTR static bool fbp_enabled(uint32_t fn)
{
    int n = s_fbp_count;
    for (int i = 0; i < n; i++) {
        if (s_fbp[i] == fn) {
            return true;
        }
    }
    return false;
}

NOINSTR static void capture_backtrace(webdbg_stop_t *st)
{
    st->depth = 0;
#if __XTENSA__
    esp_backtrace_frame_t fr;
    esp_backtrace_get_start(&fr.pc, &fr.sp, &fr.next_pc);
    while (st->depth < WEBDBG_STOP_BT) {
        uint32_t pc = fr.pc;
        if (pc & 0x80000000u) {
            pc = (pc & 0x3fffffffu) | 0x40000000u;
        }
        st->bt[st->depth++] = pc;
        if (!fr.next_pc || !esp_backtrace_get_next_frame(&fr)) {
            break;
        }
    }
#endif
}

NOINSTR static void pause_here(uint32_t fn, uint32_t caller)
{
    if (xPortInIsrContext() || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return;
    }
    webdbg_stop_t *st = NULL;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < WEBDBG_MAX_STOPS; i++) {
        if (!s_stops[i].task) {
            st = &s_stops[i];
            st->task = xTaskGetCurrentTaskHandle();
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    if (!st) {
        return;   /* muitas tarefas paradas ao mesmo tempo: deixa passar */
    }
    st->fn = fn;
    st->caller = caller;
    st->release = false;
    st->since = xTaskGetTickCount();
    capture_backtrace(st);
    /* Espera dormindo: o resto do sistema (e o servidor da pagina) continua rodando. */
    while (!st->release && fbp_enabled(fn)) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    st->task = NULL;
}

IRAM_ATTR NOINSTR void __cyg_profile_func_enter(void *this_fn, void *call_site)
{
    s_fbp_seen = true;
    if (s_fbp_count == 0) {
        return;   /* caminho comum: nenhum ponto ativo */
    }
    if (fbp_enabled((uint32_t)this_fn)) {
        pause_here((uint32_t)this_fn, (uint32_t)call_site);
    }
}

IRAM_ATTR NOINSTR void __cyg_profile_func_exit(void *this_fn, void *call_site)
{
    (void)this_fn;
    (void)call_site;
}

/* -fsanitize-coverage=trace-pc: o compilador chama isto no inicio de cada bloco de codigo (cada if,
 * else, volta de laco, case, entrada de funcao...). O endereco de retorno identifica o bloco; a pagina
 * sabe a linha de cada um (tools/webdbg_symbols.py), e um ponto ligado numa linha poe na lista os
 * enderecos dos blocos que comecam nela. A tarefa para ANTES de executar a linha. */
IRAM_ATTR NOINSTR void __sanitizer_cov_trace_pc(void)
{
    s_fbp_seen = true;
    if (s_fbp_count == 0) {
        return;   /* caminho comum: nenhum ponto ativo */
    }
    uint32_t site = (uint32_t)__builtin_return_address(0);
    if (fbp_enabled(site)) {
        /* quem chamou a funcao do bloco nao e conhecido aqui: a pilha (Xtensa) mostra */
        pause_here(site, 0);
    }
}

/* ---- usado pelo servidor ---------------------------------------------------------------------- */
bool webdbg_fbp_available(void)
{
    return s_fbp_seen;
}

int webdbg_fbp_set(const uint32_t *addrs, int n)
{
    if (n > WEBDBG_MAX_FBP) {
        n = WEBDBG_MAX_FBP;
    }
    taskENTER_CRITICAL(&s_mux);
    s_fbp_count = 0;   /* primeiro zera: o gancho nunca le posicoes pela metade */
    for (int i = 0; i < n; i++) {
        s_fbp[i] = addrs[i];
    }
    s_fbp_count = n;
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

int webdbg_fbp_get(uint32_t *out, int max)
{
    int n = s_fbp_count < max ? s_fbp_count : max;
    memcpy(out, s_fbp, n * sizeof(uint32_t));
    return n;
}

const webdbg_stop_t *webdbg_stops(void)
{
    return s_stops;
}

void webdbg_stop_release(int idx)
{
    if (idx < 0) {
        for (int i = 0; i < WEBDBG_MAX_STOPS; i++) {
            s_stops[i].release = true;
        }
    } else if (idx < WEBDBG_MAX_STOPS) {
        s_stops[idx].release = true;
    }
}
