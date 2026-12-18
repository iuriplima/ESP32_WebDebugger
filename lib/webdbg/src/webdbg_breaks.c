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
 * "Pausar" (tarefa rodando) e "Executar ate aqui" usam o mesmo mecanismo: param no proximo bloco, ou
 * so num dos enderecos da linha escolhida.
 *
 * O gancho roda a cada bloco executado do projeto: o caminho comum le uma variavel (webdbg_hot, que diz
 * se ha algo ligado) e volta. Tudo aqui fica na IRAM porque funcoes IRAM_ATTR do projeto tambem sao
 * instrumentadas. No RISC-V o gancho e em assembly (webdbg_hook_rv.S).
 */
#include <string.h>
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "webdbg_priv.h"
#include "esp_heap_caps.h"
#if __XTENSA__
#include "esp_debug_helpers.h"
#include "xtensa/hal.h"
#endif
#if WEBDBG_IDF5
#include "esp_memory_utils.h"
#else
#include "soc/soc_memory_types.h"
#endif

#define NOINSTR __attribute__((no_instrument_function))

/* != 0: ha ponto, passo ou outra coisa ligada e o gancho precisa olhar o bloco (o assembly le isto) */
DRAM_ATTR volatile uint32_t webdbg_hot;

static DRAM_ATTR uint32_t s_fbp[WEBDBG_MAX_FBP];
static DRAM_ATTR volatile int s_fbp_count;
static DRAM_ATTR volatile bool s_fbp_seen;   /* o projeto foi compilado com -finstrument-functions */
static DRAM_ATTR volatile bool s_tpc_seen;   /* o gancho de bloco ja rodou com algo ligado */
static DRAM_ATTR webdbg_step_t s_steps[WEBDBG_MAX_STOPS];
static DRAM_ATTR volatile int s_step_count;
static uint32_t s_seq;
static webdbg_stop_t s_stops[WEBDBG_MAX_STOPS];
static DRAM_ATTR portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR webdbg_lp_t s_lp[WEBDBG_MAX_LP];
static DRAM_ATTR volatile int s_lp_count;
static DRAM_ATTR webdbg_logrec_t s_log[WEBDBG_LOG_N];
static DRAM_ATTR volatile uint32_t s_log_seq;
static DRAM_ATTR portMUX_TYPE s_logmux = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR uint32_t *volatile s_cov;   /* pares (endereco, contagem); endereco 0 = livre */
static DRAM_ATTR uint32_t s_cov_mask, s_cov_shift;
static DRAM_ATTR volatile bool s_cov_on, s_cov_full;
static DRAM_ATTR portMUX_TYPE s_covmux = portMUX_INITIALIZER_UNLOCKED;

IRAM_ATTR NOINSTR void webdbg_trace_pc_slow(uint32_t site, uint32_t sp, const uint32_t *sregs);

/* chamado com s_mux tomado, ou onde a corrida nao importa */
static inline void hot_update(void)
{
    webdbg_hot = (s_fbp_count || s_step_count || s_lp_count || s_cov_on) ? 1 : 0;
}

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
IRAM_ATTR NOINSTR static int step_hit(uint32_t site, uint32_t sp)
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
        bool stop = mode == WEBDBG_STEP_INTO || mode == WEBDBG_STEP_PAUSE ||
                    (mode == WEBDBG_STEP_OVER && sp >= s->sp) || (mode == WEBDBG_STEP_OUT && sp > s->sp);
        if (mode == WEBDBG_STEP_RUNTO) {
            for (int j = 0; j < s->nto; j++) {
                stop |= s->to[j] == site;
            }
        }
        if (!stop) {
            return 0;
        }
        taskENTER_CRITICAL(&s_mux);
        if (s->task == me) {   /* a pagina pode ter cancelado agora */
            s->task = NULL;
            s_step_count--;
            hot_update();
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
    hot_update();
    taskEXIT_CRITICAL(&s_mux);
}

static bool step_arm(void *task, uint32_t sp, int mode, const uint32_t *to, int nto)
{
    bool ok = false;
    taskENTER_CRITICAL(&s_mux);
    for (int k = 0; k < WEBDBG_MAX_STOPS; k++) {
        if (s_steps[k].task == task) {
            break;   /* ja esta andando */
        }
        if (!s_steps[k].task) {
            webdbg_step_t *s = &s_steps[k];
            s->sp = sp;
            s->mode = (uint8_t)mode;
            s->since = xTaskGetTickCount();
            s->nto = 0;
            for (int j = 0; j < nto && j < WEBDBG_RUNTO_MAX; j++) {
                s->to[s->nto++] = to[j];
            }
            s->task = task;
            s_step_count++;
            ok = true;
            break;
        }
    }
    hot_update();
    taskEXIT_CRITICAL(&s_mux);
    return ok;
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

/* Registradores da funcao parada, onde o compilador deixa parametros e variaveis locais.
 * Xtensa (janelas de registradores, chamada call8): forca o "spill" de todas as janelas para a pilha;
 * a0..a3 da funcao ficam nos 16 bytes abaixo do ponteiro de pilha do gancho (area base) e a4..a7 nos
 * bytes 32..20 abaixo do ponteiro de pilha de quem chamou a funcao (area extra), que por sua vez esta
 * na area base dela (sp - 12). So a0..a7 sobrevivem a chamada do gancho; a8..a15 a chamada usa.
 * RISC-V: o gancho em assembly ja guardou s0..s11 (os que sobrevivem a chamadas). */
NOINSTR static void capture_regs(webdbg_stop_t *st, uint32_t sp, const uint32_t *sregs)
{
    st->nregs = 0;
    st->fsp = 0;
#if __XTENSA__
    (void)sregs;
    xthal_window_spill();
    const uint32_t *base = (const uint32_t *)(sp - 16);
    if (!esp_ptr_in_dram(base) || !esp_ptr_in_dram(base + 3)) {
        return;
    }
    uint32_t fsp = base[1];
    if (!esp_ptr_in_dram((void *)(fsp - 12))) {
        return;
    }
    uint32_t csp = *(const uint32_t *)(fsp - 12);
    const uint32_t *extra = (const uint32_t *)(csp - 32);
    if (!esp_ptr_in_dram(extra) || !esp_ptr_in_dram(extra + 3)) {
        return;
    }
    for (int i = 0; i < 4; i++) {
        st->regs[i] = base[i];
        st->regs[4 + i] = extra[i];
    }
    st->fsp = fsp;
    st->nregs = 8;
#else
    if (sregs) {
        memcpy(st->regs, sregs, 12 * sizeof(uint32_t));
        st->fsp = sp;
        st->nregs = 12;
    }
#endif
}

/* sp: ponteiro de pilha no gancho (0 = esta parada nao aceita passo); step: parou por um passo;
 * sregs: registradores salvos pelo gancho (RISC-V) */
NOINSTR static void pause_here(uint32_t fn, uint32_t caller, uint32_t sp, int step, const uint32_t *sregs)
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
    st->nto = 0;
    st->release = false;
    st->since = xTaskGetTickCount();
    capture_backtrace(st);
    if (sp) {
        capture_regs(st, sp, sregs);
    } else {
        st->nregs = 0;
    }
    /* Espera dormindo: o resto do sistema (e o servidor da pagina) continua rodando. Parada de ponto
     * acaba tambem se o ponto for desligado; parada de passo so com o "Continuar". */
    while (!st->release && (step || fbp_enabled(fn))) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    int req = st->release ? st->step_req : 0;
    if (req && sp) {
        step_arm(me, sp, req, st->to, st->nto);   /* antes de soltar a posicao: a pagina ve "andando" */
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
        pause_here((uint32_t)this_fn, (uint32_t)call_site, 0, 0, NULL);
    }
}

IRAM_ATTR NOINSTR void __cyg_profile_func_exit(void *this_fn, void *call_site)
{
    (void)this_fn;
    (void)call_site;
}

#if __XTENSA__
/* -fsanitize-coverage=trace-pc: o compilador chama isto no inicio de cada bloco de codigo (cada if,
 * else, volta de laco, case, entrada de funcao...). O endereco de retorno identifica o bloco; a pagina
 * sabe a linha de cada um (tools/webdbg_symbols.py), e um ponto ligado numa linha poe na lista os
 * enderecos dos blocos que comecam nela. A tarefa para ANTES de executar a linha. */
IRAM_ATTR NOINSTR void __sanitizer_cov_trace_pc(void)
{
    if (!webdbg_hot) {
        return;   /* caminho comum: nada ligado */
    }
    webdbg_trace_pc_slow((uint32_t)__builtin_return_address(0), cur_sp(), NULL);
}
#endif

/* Ponto de log: grava um registro e segue (vale tambem dentro de interrupcao). As variaveis sao lidas
 * antes de tomar a trava; os enderecos foram conferidos (DRAM) quando a pagina ligou o ponto. */
IRAM_ATTR NOINSTR static void lp_hit(uint32_t site)
{
    int n = s_lp_count;
    for (int i = 0; i < n; i++) {
        const webdbg_lp_t *lp = &s_lp[i];
        if (lp->site != site) {
            continue;
        }
        uint8_t buf[WEBDBG_LP_BYTES];
        int len = 0;
        for (int v = 0; v < lp->nv; v++) {
            const volatile uint8_t *src = (const volatile uint8_t *)lp->addr[v];
            for (int k = 0; k < lp->size[v] && len < WEBDBG_LP_BYTES; k++) {
                buf[len++] = src[k];
            }
        }
        bool isr = xPortInIsrContext();
        uint32_t task = isr ? 0 : (uint32_t)xTaskGetCurrentTaskHandle();
        uint32_t tick = isr ? xTaskGetTickCountFromISR() : xTaskGetTickCount();
        portENTER_CRITICAL_SAFE(&s_logmux);
        uint32_t seq = s_log_seq++;
        webdbg_logrec_t *r = &s_log[seq % WEBDBG_LOG_N];
        r->seq = seq;
        r->site = site;
        r->task = task;
        r->tick = tick;
        r->len = (uint8_t)len;
        for (int k = 0; k < len; k++) {
            r->data[k] = buf[k];
        }
        portEXIT_CRITICAL_SAFE(&s_logmux);
        return;
    }
}

/* Cobertura: soma 1 na contagem do bloco (tabela de espalhamento com sondagem linear). A posicao e
 * tomada com trava so na primeira vez; a soma nao tem trava: dois nucleos ao mesmo tempo podem perder
 * uma contagem (a pagina diz que e aproximada). */
IRAM_ATTR NOINSTR static void cov_hit(uint32_t site)
{
    uint32_t *t = s_cov;
    uint32_t h = (site * 2654435761u) >> s_cov_shift;
    for (uint32_t i = 0; i <= s_cov_mask; i++) {
        uint32_t *e = &t[2 * ((h + i) & s_cov_mask)];
        uint32_t v = e[0];
        if (v == site) {
            e[1]++;
            return;
        }
        if (v == 0) {
            portENTER_CRITICAL_SAFE(&s_covmux);
            if (e[0] == 0) {
                e[0] = site;
            }
            bool mine = e[0] == site;
            portEXIT_CRITICAL_SAFE(&s_covmux);
            if (mine) {
                e[1]++;
                return;
            }
        }
    }
    s_cov_full = true;
}

/* Parte lenta do gancho (algo ligado). site: endereco do bloco; sp: ponteiro de pilha no gancho
 * (Xtensa) ou de quem chamou (RISC-V); sregs: s0..s11 de quem chamou (RISC-V) ou NULL. */
IRAM_ATTR NOINSTR void webdbg_trace_pc_slow(uint32_t site, uint32_t sp, const uint32_t *sregs)
{
    s_tpc_seen = true;
    if (s_lp_count) {
        lp_hit(site);
    }
    if (s_cov_on) {
        cov_hit(site);
    }
    int step = s_step_count ? step_hit(site, sp) : 0;
    if (step || (s_fbp_count && fbp_enabled(site))) {
        /* quem chamou a funcao do bloco nao e conhecido aqui: a pilha (Xtensa) mostra */
        pause_here(site, 0, sp, step, sregs);
    }
}

/* ---- usado pelo servidor ---------------------------------------------------------------------- */
bool webdbg_fbp_available(void)
{
    return s_fbp_seen || s_tpc_seen;
}

bool webdbg_step_available(void)
{
    return true;   /* o gancho de bloco existe; se o projeto nao foi instrumentado, nao ha onde parar */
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
    hot_update();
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

bool webdbg_stop_step(int idx, int mode, const uint32_t *to, int nto)
{
    if (idx < 0 || idx >= WEBDBG_MAX_STOPS || mode < WEBDBG_STEP_INTO || mode > WEBDBG_STEP_RUNTO ||
        mode == WEBDBG_STEP_PAUSE || (mode == WEBDBG_STEP_RUNTO && nto <= 0)) {
        return false;
    }
    webdbg_stop_t *st = &s_stops[idx];
    if (!st->task || !st->sp) {
        return false;   /* posicao livre, ou parada de -finstrument-functions (sem passo) */
    }
    st->nto = 0;
    for (int j = 0; j < nto && j < WEBDBG_RUNTO_MAX; j++) {
        st->to[st->nto++] = to[j];
    }
    st->step_req = (uint8_t)mode;   /* antes do release: a tarefa le os dois nessa ordem */
    st->release = true;
    return true;
}

bool webdbg_task_pause(void *task)
{
    for (int i = 0; i < WEBDBG_MAX_STOPS; i++) {
        if (s_stops[i].task == task) {
            return false;   /* ja esta parada */
        }
    }
    return task && step_arm(task, 0, WEBDBG_STEP_PAUSE, NULL, 0);
}

const webdbg_step_t *webdbg_steps(void)
{
    return s_steps;
}

void webdbg_step_cancel(void *task)
{
    step_drop(task);
}

int webdbg_lp_set(const webdbg_lp_t *lp, int n)
{
    if (n > WEBDBG_MAX_LP) {
        n = WEBDBG_MAX_LP;
    }
    taskENTER_CRITICAL(&s_mux);
    s_lp_count = 0;   /* primeiro zera: o gancho nunca le pontos pela metade */
    hot_update();
    taskEXIT_CRITICAL(&s_mux);
    vTaskDelay(1);    /* quem estava lendo o ponto antigo termina */
    taskENTER_CRITICAL(&s_mux);
    memcpy(s_lp, lp, n * sizeof(webdbg_lp_t));
    s_lp_count = n;
    hot_update();
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

int webdbg_cov_set(bool on, int hint, bool reset)
{
    static uint32_t size;
    if (on && !s_cov) {
        uint32_t n = 256;
        while (n < (uint32_t)hint * 2 && n < 8192) {
            n <<= 1;
        }
        uint32_t *t = NULL;
        for (; n >= 256 && !t; n >>= 1) {
            t = heap_caps_calloc(n * 2, sizeof(uint32_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (t) {
                size = n;
            }
        }
        if (!t) {
            return 0;
        }
        int bits = 0;
        while ((1u << bits) < size) {
            bits++;
        }
        s_cov_mask = size - 1;
        s_cov_shift = 32 - bits;
        s_cov = t;
    }
    if (reset && s_cov) {
        memset(s_cov, 0, size * 2 * sizeof(uint32_t));   /* corrida com o gancho so perde contagens */
        s_cov_full = false;
    }
    taskENTER_CRITICAL(&s_mux);
    s_cov_on = on && s_cov;
    hot_update();
    taskEXIT_CRITICAL(&s_mux);
    return s_cov ? (int)size : 0;
}

bool webdbg_cov_on(void)
{
    return s_cov_on;
}

bool webdbg_cov_full(void)
{
    return s_cov_full;
}

int webdbg_cov_get(int from, uint32_t *pairs, int max, int *next)
{
    int n = 0;
    uint32_t *t = s_cov;
    if (!t) {
        *next = -1;
        return 0;
    }
    uint32_t i = from < 0 ? 0 : (uint32_t)from;
    for (; i <= s_cov_mask && n < max; i++) {
        if (t[2 * i]) {
            pairs[2 * n] = t[2 * i];
            pairs[2 * n + 1] = t[2 * i + 1];
            n++;
        }
    }
    *next = i > s_cov_mask ? -1 : (int)i;
    return n;
}

int webdbg_lp_count(void)
{
    return s_lp_count;
}

int webdbg_log_copy(uint32_t since, webdbg_logrec_t *out, int max, uint32_t *next, uint32_t *lost)
{
    portENTER_CRITICAL_SAFE(&s_logmux);
    uint32_t seq = s_log_seq;
    portEXIT_CRITICAL_SAFE(&s_logmux);
    uint32_t first = seq > WEBDBG_LOG_N ? seq - WEBDBG_LOG_N : 0;
    if (since > seq) {
        since = first;   /* a pagina pediu um numero que ainda nao existe: o ESP reiniciou */
    }
    *lost = since < first ? first - since : 0;
    if (since < first) {
        since = first;
    }
    int n = 0;
    while (since < seq && n < max) {
        portENTER_CRITICAL_SAFE(&s_logmux);
        out[n] = s_log[since % WEBDBG_LOG_N];
        portEXIT_CRITICAL_SAFE(&s_logmux);
        if (out[n].seq == since) {
            n++;
        }
        since++;
    }
    *next = since;
    return n;
}
