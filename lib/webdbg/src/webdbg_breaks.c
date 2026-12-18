/*
 * webdbg_breaks.c: pontos de parada ligados pela pagina (aba Codigo) e passo a passo.
 *
 * Os fontes do projeto sao compilados com -fsanitize-coverage=trace-pc (o extra_script.py liga): o
 * compilador chama __sanitizer_cov_trace_pc no inicio de cada bloco de codigo. Se o endereco do bloco
 * estiver na lista de pontos ativos, a tarefa que chegou nele fica parada (dormindo) ate a pagina
 * mandar continuar; as outras tarefas seguem rodando. Nada disto vale para interrupcoes.
 * (__cyg_profile_func_enter atende quem compilar com -finstrument-functions: ponto na entrada da funcao.)
 *
 * Passo a passo: o "Continuar" pode vir com um passo. A tarefa segue e para de novo no proximo bloco
 * que ELA executar, conforme o ponteiro de pilha (a pilha cresce para baixo): "Entrar" para em qualquer
 * bloco; "Proxima linha" so num bloco com a pilha igual ou acima da de onde saiu (mesma funcao, ou quem
 * chamou depois do retorno), pulando o que as funcoes chamadas executam; "Sair" so com a pilha acima.
 * O gancho e sempre a mesma funcao, entao o ponteiro de pilha lido nele compara as funcoes que o chamam.
 *
 * Estas funcoes rodam a cada bloco executado do projeto: o caminho comum (nenhum ponto nem passo ativo)
 * so le duas variaveis. Ficam na IRAM porque funcoes IRAM_ATTR do projeto tambem sao instrumentadas.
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
static DRAM_ATTR volatile bool s_tpc_seen;   /* o projeto foi compilado com -fsanitize-coverage=trace-pc */
static DRAM_ATTR webdbg_step_t s_steps[WEBDBG_MAX_STOPS];
static DRAM_ATTR volatile int s_step_count;
static uint32_t s_seq;
static webdbg_stop_t s_stops[WEBDBG_MAX_STOPS];
static DRAM_ATTR portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static inline __attribute__((always_inline)) uint32_t cur_sp(void)
{
    uint32_t sp;
#if __XTENSA__
    __asm__ volatile("mov %0, a1" : "=r"(sp));
#else
    __asm__ volatile("mv %0, sp" : "=r"(sp));
#endif
    return sp;
}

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

/* A tarefa atual estava andando um passo e chegou num bloco onde deve parar? Devolve o passo (e o
 * desliga) ou 0. Numa interrupcao nunca: a tarefa "atual" ali e a que foi interrompida. */
IRAM_ATTR NOINSTR static int step_hit(uint32_t sp)
{
    if (xPortInIsrContext()) {
        return 0;
    }
    void *me = xTaskGetCurrentTaskHandle();
    for (int k = 0; k < WEBDBG_MAX_STOPS; k++) {
        webdbg_step_t *s = &s_steps[k];
        if (s->task != me) {
            continue;
        }
        int mode = s->mode;
        bool stop = mode == WEBDBG_STEP_INTO || (mode == WEBDBG_STEP_OVER && sp >= s->sp) ||
                    (mode == WEBDBG_STEP_OUT && sp > s->sp);
        if (!stop) {
            return 0;
        }
        taskENTER_CRITICAL(&s_mux);
        if (s->task == me) {   /* a pagina pode ter cancelado agora */
            s->task = NULL;
            s_step_count--;
        } else {
            mode = 0;
        }
        taskEXIT_CRITICAL(&s_mux);
        return mode;
    }
    return 0;
}

static void step_drop(void *task)
{
    taskENTER_CRITICAL(&s_mux);
    for (int k = 0; k < WEBDBG_MAX_STOPS; k++) {
        if (s_steps[k].task && (!task || s_steps[k].task == task)) {
            s_steps[k].task = NULL;
            s_step_count--;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
}

static void step_arm(void *task, uint32_t sp, int mode)
{
    taskENTER_CRITICAL(&s_mux);
    for (int k = 0; k < WEBDBG_MAX_STOPS; k++) {
        if (!s_steps[k].task) {
            s_steps[k].sp = sp;
            s_steps[k].mode = (uint8_t)mode;
            s_steps[k].since = xTaskGetTickCount();
            s_steps[k].task = task;
            s_step_count++;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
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

/* sp: ponteiro de pilha no gancho (0 = esta parada nao aceita passo); step: parou por um passo */
NOINSTR static void pause_here(uint32_t fn, uint32_t caller, uint32_t sp, int step)
{
    if (xPortInIsrContext() || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return;
    }
    void *me = xTaskGetCurrentTaskHandle();
    if (!step && s_step_count) {
        step_drop(me);   /* andava um passo e caiu num ponto de parada antes: fica so a parada */
    }
    webdbg_stop_t *st = NULL;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < WEBDBG_MAX_STOPS; i++) {
        if (!s_stops[i].task) {
            st = &s_stops[i];
            st->task = me;
            st->seq = ++s_seq;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    if (!st) {
        return;   /* muitas tarefas paradas ao mesmo tempo: deixa passar */
    }
    st->fn = fn;
    st->caller = caller;
    st->sp = sp;
    st->step = (uint8_t)step;
    st->step_req = 0;
    st->release = false;
    st->since = xTaskGetTickCount();
    capture_backtrace(st);
    /* Espera dormindo: o resto do sistema (e o servidor da pagina) continua rodando. Parada de ponto
     * acaba tambem se o ponto for desligado; parada de passo so com o "Continuar". */
    while (!st->release && (step || fbp_enabled(fn))) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    int req = st->release ? st->step_req : 0;
    if (req && sp) {
        step_arm(me, sp, req);   /* antes de soltar a posicao: a pagina ve "andando", nunca "sumiu" */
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
        pause_here((uint32_t)this_fn, (uint32_t)call_site, 0, 0);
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
    s_tpc_seen = true;
    if (s_fbp_count == 0 && s_step_count == 0) {
        return;   /* caminho comum: nenhum ponto nem passo ativo */
    }
    uint32_t site = (uint32_t)__builtin_return_address(0);
    uint32_t sp = cur_sp();
    int step = s_step_count ? step_hit(sp) : 0;
    if (step || (s_fbp_count && fbp_enabled(site))) {
        /* quem chamou a funcao do bloco nao e conhecido aqui: a pilha (Xtensa) mostra */
        pause_here(site, 0, sp, step);
    }
}

/* ---- usado pelo servidor ---------------------------------------------------------------------- */
bool webdbg_fbp_available(void)
{
    return s_fbp_seen || s_tpc_seen;
}

bool webdbg_step_available(void)
{
    return s_tpc_seen;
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

bool webdbg_stop_step(int idx, int mode)
{
    if (idx < 0 || idx >= WEBDBG_MAX_STOPS || mode < WEBDBG_STEP_INTO || mode > WEBDBG_STEP_OUT) {
        return false;
    }
    webdbg_stop_t *st = &s_stops[idx];
    if (!st->task || !st->sp) {
        return false;   /* posicao livre, ou parada de -finstrument-functions (sem passo) */
    }
    st->step_req = (uint8_t)mode;   /* antes do release: a tarefa le os dois nessa ordem */
    st->release = true;
    return true;
}

const webdbg_step_t *webdbg_steps(void)
{
    return s_steps;
}

void webdbg_step_cancel(void *task)
{
    step_drop(task);
}
