/*
 * webdbg_sampler.c: amostragem de PC ("onde cada nucleo esta agora") e caixa-preta.
 *
 * Como funciona: a cada tick do FreeRTOS (1 ms com CONFIG_FREERTOS_HZ=1000) um gancho roda dentro
 * da interrupcao do tick, em cada nucleo. Ao entrar numa interrupcao o FreeRTOS grava o SP da
 * tarefa interrompida em pxCurrentTCB[nucleo]->pxTopOfStack (portasm.S: _frxt_int_enter no
 * Xtensa, rtos_int_enter no RISC-V). Esse SP aponta para o frame com os registradores salvos;
 * dali saem o PC interrompido e o endereco de retorno.
 *
 *   Xtensa  (XtExcFrame):  exit @0, pc @4, ps @8, a0 @12   (a0 = retorno, com bits de janela)
 *           (XtSolFrame):  exit @0 (= 0), pc @4            (pc = retorno de quem chamou vPortYield)
 *   RISC-V  (RvExcFrame):  mepc @0, ra @4
 *
 * Tudo aqui que roda no tick esta em IRAM e so toca em DRAM/RTC: o tick continua rodando com a
 * cache da flash desligada (durante gravacao da flash).
 */
#include <string.h>
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"   /* antes do esp_freertos_hooks.h: no S3 a ordem inversa da aviso */
#include "esp_freertos_hooks.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "soc/soc.h"
#include "webdbg_priv.h"

static const char *TAG = "webdbg";

#define RING_N   WEBDBG_SAMPLES
#define BB_N     WEBDBG_BLACKBOX_SAMPLES
#define BB_NAMES 24
#define BB_MAGIC 0x57444242u   /* "WDBB" */

/* Frame precisa estar inteiro na DRAM interna (pilhas em PSRAM sao ignoradas). */
#define FRAME_OK(p) ((uint32_t)(p) >= SOC_DRAM_LOW && (uint32_t)(p) + 16 <= SOC_DRAM_HIGH)

/* ---- buffer circular de amostras (RAM) ------------------------------------------------------- */
static webdbg_sample_t s_ring[WEBDBG_CORES][RING_N];
static volatile uint32_t s_seq[WEBDBG_CORES];

/* ---- caixa-preta (RTC, nao e zerada no reset) -------------------------------------------------
 * So acessos de 32 bits: a memoria RTC lenta do ESP32 nao gosta de acesso por byte. */
typedef struct {
    uint32_t magic;
    uint32_t n;
    uint32_t cores;
    uint32_t uptime_ms;
    uint32_t seq[WEBDBG_CORES];
    uint32_t s[WEBDBG_CORES][BB_N][3];
    uint32_t names_count;
    uint32_t name_tcb[BB_NAMES];
    uint32_t names[BB_NAMES][4];
} bb_rtc_t;

static RTC_NOINIT_ATTR bb_rtc_t s_bb;

/* copia da caixa-preta do boot anterior, em RAM */
static webdbg_blackbox_t s_prev;
static webdbg_sample_t s_prev_samples[WEBDBG_CORES][BB_N];
static uint32_t s_prev_tcb[BB_NAMES];
static char s_prev_names[BB_NAMES][16];

/* ---------------------------------------------------------------------------------------------- */

/* Endereco de retorno -> endereco da instrucao de chamada. No Xtensa os 2 bits de cima guardam o
 * incremento da janela; o resto e o endereco. O -3 aponta para a instrucao CALL (como o
 * esp_cpu_process_stack_pc do IDF), que fica na linha certa do codigo. */
static inline __attribute__((always_inline)) uint32_t ret_addr(uint32_t a)
{
#if __XTENSA__
    if (a & 0x80000000u) {
        a = (a & 0x3fffffffu) | 0x40000000u;
    }
    return a ? a - 3 : 0;
#else
    return a;
#endif
}

static inline __attribute__((always_inline)) void decode_frame(const uint32_t *f, bool from_isr,
                                                               uint32_t *pc, uint32_t *ra)
{
#if __XTENSA__
    if (!from_isr && f[0] == 0) {   /* frame "solicitado": a tarefa chamou vPortYield */
        *pc = ret_addr(f[1]);
        *ra = 0;
    } else {                        /* frame de interrupcao */
        *pc = f[1];
        *ra = ret_addr(f[3]);
    }
#else
    (void)from_isr;
    *pc = f[0];
    *ra = f[1];
#endif
}

static void IRAM_ATTR tick_hook(void)
{
    int core = xPortGetCoreID();
    void *tcb = WEBDBG_CURRENT_TCB[core];
    if (tcb == NULL) {
        return;
    }
    const uint32_t *f = *(const uint32_t *const *)tcb;   /* pxTopOfStack: 1o campo do TCB */
    if (!FRAME_OK(f)) {
        return;
    }
    uint32_t pc, ra;
    decode_frame(f, true, &pc, &ra);

    uint32_t q = s_seq[core];
    webdbg_sample_t *s = &s_ring[core][q % RING_N];
    s->pc = pc;
    s->ra = ra;
    s->task = (uint32_t)tcb;
    s_seq[core] = q + 1;

    uint32_t b = s_bb.seq[core];
    uint32_t *r = s_bb.s[core][b % BB_N];
    r[0] = pc;
    r[1] = ra;
    r[2] = (uint32_t)tcb;
    s_bb.seq[core] = b + 1;
}

/* ---------------------------------------------------------------------------------------------- */

static void blackbox_load_previous(void)
{
    s_prev.reason = esp_reset_reason();
    s_prev.valid = false;
    if (s_prev.reason == ESP_RST_POWERON || s_bb.magic != BB_MAGIC || s_bb.n != BB_N ||
        s_bb.cores != WEBDBG_CORES) {
        return;
    }
    for (int c = 0; c < WEBDBG_CORES; c++) {
        uint32_t total = s_bb.seq[c];
        uint32_t count = total < BB_N ? total : BB_N;
        uint32_t start = total - count;
        for (uint32_t k = 0; k < count; k++) {
            const uint32_t *r = s_bb.s[c][(start + k) % BB_N];
            s_prev_samples[c][k].pc = r[0];
            s_prev_samples[c][k].ra = r[1];
            s_prev_samples[c][k].task = r[2];
        }
        s_prev.seq[c] = total;
        s_prev.count[c] = count;
        s_prev.samples[c] = s_prev_samples[c];
    }
    uint32_t nn = s_bb.names_count < BB_NAMES ? s_bb.names_count : BB_NAMES;
    for (uint32_t i = 0; i < nn; i++) {
        uint32_t w[4];
        for (int j = 0; j < 4; j++) {
            w[j] = s_bb.names[i][j];
        }
        memcpy(s_prev_names[i], w, 16);
        s_prev_names[i][15] = 0;
        s_prev_tcb[i] = s_bb.name_tcb[i];
    }
    s_prev.names_count = nn;
    s_prev.name_tcb = s_prev_tcb;
    s_prev.names = (const char (*)[16])s_prev_names;
    s_prev.uptime_ms = s_bb.uptime_ms;
    s_prev.valid = true;
}

static void blackbox_reset(void)
{
    for (volatile uint32_t *p = (volatile uint32_t *)&s_bb; p < (volatile uint32_t *)(&s_bb + 1); p++) {
        *p = 0;
    }
    s_bb.n = BB_N;
    s_bb.cores = WEBDBG_CORES;
    s_bb.magic = BB_MAGIC;
}

void webdbg_sampler_start(void)
{
    static bool started;
    if (started) {
        return;
    }
    started = true;
    blackbox_load_previous();
    blackbox_reset();
    for (int c = 0; c < WEBDBG_CORES; c++) {
        esp_err_t err = esp_register_freertos_tick_hook_for_cpu(tick_hook, c);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "nao consegui registrar o gancho do tick no nucleo %d: %s", c, esp_err_to_name(err));
        }
    }
    if (s_prev.valid) {
        ESP_LOGW(TAG, "caixa-preta: ha amostras de antes do reset (motivo %d)", s_prev.reason);
    }
}

uint32_t webdbg_sampler_capacity(void)
{
    return RING_N;
}

uint32_t webdbg_sampler_seq(int core)
{
    return s_seq[core];
}

int webdbg_sampler_copy(int core, uint32_t since, webdbg_sample_t *out, int max, uint32_t *first)
{
    uint32_t end = s_seq[core];
    /* margem: o tick pode estar escrevendo nas posicoes mais antigas enquanto copiamos */
    uint32_t keep = RING_N > 16 ? RING_N - 16 : RING_N;
    uint32_t oldest = end > keep ? end - keep : 0;
    if (since < oldest || since > end) {
        since = oldest;
    }
    uint32_t cnt = end - since;
    if (cnt > (uint32_t)max) {
        since = end - max;
        cnt = max;
    }
    for (uint32_t k = 0; k < cnt; k++) {
        out[k] = s_ring[core][(since + k) % RING_N];
    }
    *first = since;
    return (int)cnt;
}

bool webdbg_sampler_last(int core, webdbg_sample_t *out)
{
    uint32_t q = s_seq[core];
    if (q == 0) {
        return false;
    }
    *out = s_ring[core][(q - 1) % RING_N];
    return true;
}

void *webdbg_running_task(int core)
{
    return WEBDBG_CURRENT_TCB[core];
}

bool webdbg_task_saved_pc(void *task, uint32_t *pc, uint32_t *ra)
{
    for (int c = 0; c < WEBDBG_CORES; c++) {
        if (WEBDBG_CURRENT_TCB[c] == task) {
            return false;   /* rodando: o frame salvo e velho; usar a amostra do nucleo */
        }
    }
    const uint32_t *f = *(const uint32_t *const *)task;
    if (!FRAME_OK(f)) {
        return false;
    }
    decode_frame(f, false, pc, ra);
    return true;
}

const webdbg_blackbox_t *webdbg_blackbox(void)
{
    return &s_prev;
}

void webdbg_blackbox_update(const TaskHandle_t *tasks, int n)
{
    uint32_t nn = n < BB_NAMES ? (uint32_t)n : BB_NAMES;
    for (uint32_t i = 0; i < nn; i++) {
        char tmp[16] = {0};
        strncpy(tmp, pcTaskGetName(tasks[i]), sizeof(tmp) - 1);
        uint32_t w[4];
        memcpy(w, tmp, sizeof(w));
        for (int j = 0; j < 4; j++) {
            s_bb.names[i][j] = w[j];
        }
        s_bb.name_tcb[i] = (uint32_t)tasks[i];
    }
    s_bb.names_count = nn;
    s_bb.uptime_ms = (uint32_t)(esp_timer_get_time() / 1000);
}
