/*
 * webdbg_breaks.c: pontos de parada na entrada de funcoes, ligados pela pagina (aba Codigo).
 *
 * Os arquivos do projeto sao compilados com -finstrument-functions (build_src_flags no platformio.ini):
 * o compilador chama __cyg_profile_func_enter no inicio de cada funcao. Se a funcao estiver na lista
 * de pontos ativos, a tarefa que entrou nela fica parada (dormindo) ate a pagina mandar continuar;
 * as outras tarefas seguem rodando. Nada disto vale para interrupcoes.
 *
 * Estas funcoes rodam a cada chamada de funcao do projeto: o caminho comum (nenhum ponto ativo) so
 * le uma variavel. Ficam na IRAM porque funcoes IRAM_ATTR do projeto tambem sao instrumentadas.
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
