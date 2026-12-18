/*
 * webdbg_server.c: servidor HTTP + websocket.
 *
 *   GET /              pagina do depurador (web/index.html, embutida no firmware)
 *   GET /coredump.bin  core dump gravado na flash (para analisar com esp-coredump no PC)
 *   WS  /ws            comandos em JSON: {"id":1,"cmd":"tasks", ...} -> {"id":1,"ok":true, ...}
 *
 * Protocolo completo em docs/protocolo.md.
 */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_chip_info.h"
#include "esp_core_dump.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "webdbg_priv.h"
#if __has_include("esp_arduino_version.h")
#include "esp_arduino_version.h"
#endif
#if WEBDBG_IDF5
#include "esp_app_desc.h"
#include "esp_memory_utils.h"
#define webdbg_app_desc() esp_app_get_description()
#define webdbg_app_sha(d, n) esp_app_get_elf_sha256(d, n)
#else
#include "soc/soc_memory_types.h"
#define webdbg_app_desc() esp_ota_get_app_description()
#define webdbg_app_sha(d, n) esp_ota_get_app_elf_sha256(d, n)
#endif

static const char *TAG = "webdbg";

/* pagina gerada por scripts/embed_web.py */
extern const char webdbg_index_html[];
extern const size_t webdbg_index_html_len;

#define MAX_READ      1024   /* bytes por leitura */
#define MAX_READ_SUM  4096   /* bytes somados num "readm" */
#define MAX_READ_ITEMS  64

static httpd_handle_t s_srv;

/* ================================================================================================
 * Construtor de texto (as respostas grandes sao montadas na mao, sem cJSON, para gastar menos RAM)
 * ================================================================================================ */
typedef struct {
    char *b;
    size_t n, cap;
    bool err;
} sb_t;

static void sb_init(sb_t *s, size_t cap)
{
    s->b = malloc(cap);
    s->cap = s->b ? cap : 0;
    s->n = 0;
    s->err = (s->b == NULL);
    if (s->b) {
        s->b[0] = 0;
    }
}

static bool sb_grow(sb_t *s, size_t need)
{
    if (s->err) {
        return false;
    }
    if (s->n + need + 1 <= s->cap) {
        return true;
    }
    size_t nc = s->cap * 2;
    while (nc < s->n + need + 1) {
        nc *= 2;
    }
    char *nb = realloc(s->b, nc);
    if (!nb) {
        s->err = true;
        return false;
    }
    s->b = nb;
    s->cap = nc;
    return true;
}

static void sb_printf(sb_t *s, const char *fmt, ...)
{
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int k = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (k > 0 && sb_grow(s, k)) {
        vsnprintf(s->b + s->n, s->cap - s->n, fmt, ap2);
        s->n += k;
    }
    va_end(ap2);
}

static void sb_putc(sb_t *s, char c)
{
    if (sb_grow(s, 1)) {
        s->b[s->n++] = c;
        s->b[s->n] = 0;
    }
}

/* string JSON, com aspas e escapes */
static void sb_str(sb_t *s, const char *str)
{
    sb_putc(s, '"');
    for (const char *p = str ? str : ""; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            sb_putc(s, '\\');
            sb_putc(s, c);
        } else if (c < 0x20) {
            sb_printf(s, "\\u%04x", c);
        } else {
            sb_putc(s, c);
        }
    }
    sb_putc(s, '"');
}

static void sb_hex(sb_t *s, const uint8_t *p, size_t len)
{
    static const char hx[] = "0123456789abcdef";
    if (!sb_grow(s, len * 2)) {
        return;
    }
    for (size_t i = 0; i < len; i++) {
        s->b[s->n++] = hx[p[i] >> 4];
        s->b[s->n++] = hx[p[i] & 15];
    }
    s->b[s->n] = 0;
}

static void sb_hex_u32(sb_t *s, uint32_t v)   /* little-endian, como na memoria */
{
    uint8_t b[4] = {v & 0xff, (v >> 8) & 0xff, (v >> 16) & 0xff, v >> 24};
    sb_hex(s, b, 4);
}

static const char *base_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; p && *p; p++) {
        if (*p == '/' || *p == '\\') {
            b = p + 1;
        }
    }
    return b;
}

/* ================================================================================================
 * Validacao de enderecos: so le RAM/flash de dados e so escreve em RAM.
 * Ler registrador de periferico pode ter efeito colateral; ler endereco invalido trava o chip.
 * ================================================================================================ */
static bool readable(const void *p)
{
    return esp_ptr_byte_accessible(p) || esp_ptr_in_drom(p);
}

static bool writable(const void *p)
{
    return esp_ptr_in_dram(p) || esp_ptr_external_ram(p);
}

static bool range_ok(uint32_t addr, uint32_t len, bool write)
{
    if (len == 0 || len > MAX_READ || addr + len < addr) {
        return false;
    }
    const void *a = (const void *)addr;
    const void *b = (const void *)(addr + len - 1);
    return write ? (writable(a) && writable(b)) : (readable(a) && readable(b));
}

/* ================================================================================================
 * Comandos
 * ================================================================================================ */
static double jnum(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

static void reply_err(sb_t *o, int id, const char *msg)
{
    o->n = 0;
    sb_printf(o, "{\"id\":%d,\"ok\":false,\"err\":", id);
    sb_str(o, msg);
    sb_putc(o, '}');
}

static const char *reset_reason_str(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "energia ligada";
    case ESP_RST_EXT:       return "pino de reset";
    case ESP_RST_SW:        return "reset por software";
    case ESP_RST_PANIC:     return "panic (excecao ou abort)";
    case ESP_RST_INT_WDT:   return "watchdog de interrupcao";
    case ESP_RST_TASK_WDT:  return "watchdog de tarefa";
    case ESP_RST_WDT:       return "outro watchdog";
    case ESP_RST_DEEPSLEEP: return "saida do deep sleep";
    case ESP_RST_BROWNOUT:  return "queda de tensao (brownout)";
    case ESP_RST_SDIO:      return "SDIO";
    default:                return "desconhecido";
    }
}

static void cmd_info(int id, sb_t *o)
{
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    const esp_app_desc_t *d = webdbg_app_desc();
    char sha[65] = {0};
    webdbg_app_sha(sha, sizeof(sha));
    esp_reset_reason_t rr = esp_reset_reason();

    sb_printf(o, "{\"id\":%d,\"ok\":true,\"chip\":\"%s\",\"cores\":%d,\"rev\":%d,", id, CONFIG_IDF_TARGET,
              ci.cores, ci.revision);
#if __XTENSA__
    sb_printf(o, "\"arch\":\"xtensa\",");
#else
    sb_printf(o, "\"arch\":\"riscv\",");
#endif
    sb_printf(o, "\"idf\":");
    sb_str(o, esp_get_idf_version());
    if (strcmp(d->project_name, "arduino-lib-builder") == 0) {
        /* No Arduino a descricao vem pre-compilada e e igual em todo projeto; mostra a versao do core.
         * A identidade do build fica no elf_sha256, que e unico. */
#ifdef ESP_ARDUINO_VERSION_MAJOR
        sb_printf(o, ",\"app\":\"Arduino-ESP32 %d.%d.%d\",\"ver\":\"\"", ESP_ARDUINO_VERSION_MAJOR,
                  ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);
#else
        sb_printf(o, ",\"app\":\"Arduino-ESP32\",\"ver\":\"\"");
#endif
        sb_printf(o, ",\"built\":\"%s %s\",\"elf_sha256\":\"%s\",", __DATE__, __TIME__, sha);
    } else {
        sb_printf(o, ",\"app\":");
        sb_str(o, d->project_name);
        sb_printf(o, ",\"ver\":");
        sb_str(o, d->version);
        sb_printf(o, ",\"built\":\"%s %s\",\"elf_sha256\":\"%s\",", d->date, d->time, sha);
    }
    sb_printf(o, "\"reset\":%d,\"reset_str\":\"%s\",\"uptime_ms\":%" PRIu64 ",\"tick_hz\":%d,", (int)rr,
              reset_reason_str(rr), (uint64_t)(esp_timer_get_time() / 1000), configTICK_RATE_HZ);
    sb_printf(o, "\"heap_free\":%u,\"heap_min\":%u,\"heap_largest\":%u,",
              (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
              (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
              (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    sb_printf(o, "\"net\":");
    sb_str(o, webdbg_wifi_desc());
    sb_printf(o, ",\"write\":%s,\"samples_cap\":%u,\"bb\":%s,\"fbp\":%s,\"step\":%s,\"bootstop\":%d}",
              WEBDBG_ALLOW_WRITE ? "true" : "false", (unsigned)webdbg_sampler_capacity(),
              webdbg_blackbox()->valid ? "true" : "false", webdbg_fbp_available() ? "true" : "false",
              webdbg_step_available() ? "true" : "false", webdbg_bootstop_get());
}

static void cmd_tasks(int id, sb_t *o)
{
    TaskHandle_t *tasks = malloc(WEBDBG_MAX_TASKS * sizeof(TaskHandle_t));
    if (!tasks) {
        reply_err(o, id, "sem memoria");
        return;
    }
    int n = webdbg_task_list(tasks, WEBDBG_MAX_TASKS);
    uint32_t now = xTaskGetTickCount();

    /* CPU % por tarefa a pagina calcula pela amostragem (nao depende de configGENERATE_RUN_TIME_STATS) */
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"tick\":%" PRIu32 ",\"tasks\":[", id, now);
    for (int i = 0; i < n; i++) {
        TaskHandle_t h = tasks[i];
        int on = -1;
        for (int c = 0; c < WEBDBG_CORES; c++) {
            if (webdbg_running_task(c) == (void *)h) {
                on = c;
            }
        }
        uint32_t pc = 0, ra = 0;
        if (on >= 0) {
            webdbg_sample_t s;
            if (webdbg_sampler_last(on, &s) && s.task == (uint32_t)h) {
                pc = s.pc;
                ra = s.ra;
            }
        } else {
            webdbg_task_saved_pc(h, &pc, &ra);
        }
#if WEBDBG_CORES > 1
#if WEBDBG_IDF5
        BaseType_t core_id = xTaskGetCoreID(h);
#else
        BaseType_t core_id = xTaskGetAffinity(h);
#endif
        int aff = (core_id == tskNO_AFFINITY) ? -1 : (int)core_id;
#else
        int aff = 0;
#endif
        sb_printf(o, "%s{\"h\":%" PRIu32 ",\"name\":", i ? "," : "", (uint32_t)h);
        sb_str(o, pcTaskGetName(h));
        sb_printf(o, ",\"state\":%d,\"prio\":%u,\"aff\":%d,\"on\":%d,\"stack\":%u,\"pc\":%" PRIu32
                     ",\"ra\":%" PRIu32,
                  (int)eTaskGetState(h), (unsigned)uxTaskPriorityGet(h), aff, on,
                  (unsigned)uxTaskGetStackHighWaterMark(h), pc, ra);
        const char *file;
        int line;
        uint32_t tick;
        if (webdbg_trace_get(h, &file, &line, &tick)) {
            sb_printf(o, ",\"tf\":");
            sb_str(o, base_name(file));
            sb_printf(o, ",\"tl\":%d,\"ta\":%" PRIu32, line, (uint32_t)((now - tick) * portTICK_PERIOD_MS));
        }
        sb_putc(o, '}');
    }
    sb_printf(o, "]}");
    free(tasks);
}

/* {"cmd":"samples","since":[s0,s1]} -> por nucleo: seq atual, numero da 1a amostra e as amostras
 * em hex (pc, ra, tarefa: 3 x u32 little-endian = 24 digitos cada). */
static void cmd_samples(int id, const cJSON *rq, sb_t *o)
{
    int cap = (int)webdbg_sampler_capacity();
    webdbg_sample_t *buf = malloc(cap * sizeof(webdbg_sample_t));
    if (!buf) {
        reply_err(o, id, "sem memoria");
        return;
    }
    const cJSON *since = cJSON_GetObjectItemCaseSensitive(rq, "since");
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"cores\":[", id);
    for (int c = 0; c < WEBDBG_CORES; c++) {
        const cJSON *sv = cJSON_IsArray(since) ? cJSON_GetArrayItem(since, c) : NULL;
        uint32_t from = cJSON_IsNumber(sv) ? (uint32_t)sv->valuedouble : 0;
        uint32_t first = 0;
        int cnt = webdbg_sampler_copy(c, from, buf, cap, &first);
        sb_printf(o, "%s{\"first\":%" PRIu32 ",\"n\":%d,\"hex\":\"", c ? "," : "", first, cnt);
        for (int k = 0; k < cnt; k++) {
            sb_hex_u32(o, buf[k].pc);
            sb_hex_u32(o, buf[k].ra);
            sb_hex_u32(o, buf[k].task);
        }
        sb_printf(o, "\"}");
    }
    sb_printf(o, "]}");
    free(buf);
}

static void cmd_read(int id, const cJSON *rq, sb_t *o)
{
    uint32_t addr = (uint32_t)jnum(rq, "addr", 0);
    uint32_t len = (uint32_t)jnum(rq, "len", 0);
    if (!range_ok(addr, len, false)) {
        reply_err(o, id, "endereco fora da RAM/flash de dados (ou tamanho > 1024)");
        return;
    }
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"addr\":%" PRIu32 ",\"hex\":\"", id, addr);
    sb_hex(o, (const uint8_t *)addr, len);
    sb_printf(o, "\"}");
}

/* {"cmd":"readm","items":[[addr,len],...]} -> {"vals":["hex"|null,...]} */
static void cmd_readm(int id, const cJSON *rq, sb_t *o)
{
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(rq, "items");
    if (!cJSON_IsArray(items) || cJSON_GetArraySize(items) > MAX_READ_ITEMS) {
        reply_err(o, id, "items invalido (maximo 64)");
        return;
    }
    uint32_t sum = 0;
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"vals\":[", id);
    int i = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, items) {
        const cJSON *a = cJSON_GetArrayItem(it, 0);
        const cJSON *l = cJSON_GetArrayItem(it, 1);
        uint32_t addr = cJSON_IsNumber(a) ? (uint32_t)a->valuedouble : 0;
        uint32_t len = cJSON_IsNumber(l) ? (uint32_t)l->valuedouble : 0;
        if (i++) {
            sb_putc(o, ',');
        }
        if (range_ok(addr, len, false) && sum + len <= MAX_READ_SUM) {
            sum += len;
            sb_putc(o, '"');
            sb_hex(o, (const uint8_t *)addr, len);
            sb_putc(o, '"');
        } else {
            sb_printf(o, "null");
        }
    }
    sb_printf(o, "]}");
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void cmd_write(int id, const cJSON *rq, sb_t *o)
{
#if !WEBDBG_ALLOW_WRITE
    reply_err(o, id, "escrita desativada no firmware (WEBDBG_ALLOW_WRITE=0)");
#else
    uint32_t addr = (uint32_t)jnum(rq, "addr", 0);
    const cJSON *h = cJSON_GetObjectItemCaseSensitive(rq, "hex");
    if (!cJSON_IsString(h)) {
        reply_err(o, id, "falta hex");
        return;
    }
    size_t hl = strlen(h->valuestring);
    uint32_t len = hl / 2;
    if ((hl & 1) || !range_ok(addr, len, true)) {
        reply_err(o, id, "so e permitido escrever na RAM de dados");
        return;
    }
    uint8_t tmp[MAX_READ];
    for (uint32_t i = 0; i < len; i++) {
        int a = hexval(h->valuestring[2 * i]), b = hexval(h->valuestring[2 * i + 1]);
        if (a < 0 || b < 0) {
            reply_err(o, id, "hex invalido");
            return;
        }
        tmp[i] = (uint8_t)(a << 4 | b);
    }
    memcpy((void *)addr, tmp, len);
    ESP_LOGI(TAG, "pagina escreveu %" PRIu32 " byte(s) em 0x%08" PRIx32, len, addr);
    sb_printf(o, "{\"id\":%d,\"ok\":true}", id);
#endif
}

static void cmd_points(int id, sb_t *o)
{
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"points\":[", id);
    int i = 0;
    for (webdbg_point_t *p = webdbg_points_first(); p; p = p->next) {
        void *pt = (void *)p->paused_task;
        sb_printf(o, "%s{\"p\":%" PRIu32 ",\"name\":", i++ ? "," : "", (uint32_t)p);
        sb_str(o, p->name);
        sb_printf(o, ",\"file\":");
        sb_str(o, base_name(p->file));
        sb_printf(o, ",\"path\":");
        sb_str(o, p->file);
        sb_printf(o, ",\"line\":%d,\"hits\":%" PRIu32 ",\"en\":%s,\"paused\":", p->line, (uint32_t)p->hits,
                  p->enabled ? "true" : "false");
        if (pt) {
            sb_str(o, pcTaskGetName((TaskHandle_t)pt));
        } else {
            sb_printf(o, "null");
        }
        sb_putc(o, '}');
    }
    /* enderecos de parada ativos, tarefas paradas e tarefas andando um passo */
    uint32_t fbp[WEBDBG_MAX_FBP];
    int nf = webdbg_fbp_get(fbp, WEBDBG_MAX_FBP);
    sb_printf(o, "],\"fbp\":[");
    for (int k = 0; k < nf; k++) {
        sb_printf(o, "%s%" PRIu32, k ? "," : "", fbp[k]);
    }
    sb_printf(o, "],\"stops\":[");
    const webdbg_stop_t *st = webdbg_stops();
    uint32_t now = xTaskGetTickCount();
    int ns = 0;
    for (int k = 0; k < WEBDBG_MAX_STOPS; k++) {
        void *t = st[k].task;
        if (!t) {
            continue;
        }
        sb_printf(o, "%s{\"i\":%d,\"h\":%" PRIu32 ",\"task\":", ns++ ? "," : "", k, (uint32_t)t);
        sb_str(o, pcTaskGetName((TaskHandle_t)t));
        sb_printf(o, ",\"fn\":%" PRIu32 ",\"caller\":%" PRIu32 ",\"ms\":%" PRIu32 ",\"step\":%d,\"canstep\":%s,\"n\":%" PRIu32 ",\"bt\":[",
                  st[k].fn, st[k].caller, (uint32_t)((now - st[k].since) * portTICK_PERIOD_MS), st[k].step,
                  st[k].sp ? "true" : "false", st[k].seq);
        for (int b = 0; b < st[k].depth; b++) {
            sb_printf(o, "%s%" PRIu32, b ? "," : "", st[k].bt[b]);
        }
        sb_printf(o, "],\"fsp\":%" PRIu32 ",\"regs\":[", st[k].fsp);
        for (int r = 0; r < st[k].nregs; r++) {
            sb_printf(o, "%s%" PRIu32, r ? "," : "", st[k].regs[r]);
        }
        sb_printf(o, "]}");
    }
    sb_printf(o, "],\"steps\":[");
    const webdbg_step_t *sp = webdbg_steps();
    ns = 0;
    for (int k = 0; k < WEBDBG_MAX_STOPS; k++) {
        void *t = sp[k].task;
        if (!t) {
            continue;
        }
        sb_printf(o, "%s{\"h\":%" PRIu32 ",\"task\":", ns++ ? "," : "", (uint32_t)t);
        sb_str(o, pcTaskGetName((TaskHandle_t)t));
        sb_printf(o, ",\"mode\":%d,\"ms\":%" PRIu32 "}", sp[k].mode, (uint32_t)((now - sp[k].since) * portTICK_PERIOD_MS));
    }
    sb_printf(o, "]}");
}

/* {"cmd":"fbp","set":[end,...]}: troca a lista de funcoes com ponto de parada na entrada */
static void cmd_fbp(int id, const cJSON *rq, sb_t *o)
{
    const cJSON *set = cJSON_GetObjectItemCaseSensitive(rq, "set");
    if (!cJSON_IsArray(set)) {
        reply_err(o, id, "falta set");
        return;
    }
    uint32_t a[WEBDBG_MAX_FBP];
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, set) {
        if (cJSON_IsNumber(it) && n < WEBDBG_MAX_FBP) {
            a[n++] = (uint32_t)it->valuedouble;
        }
    }
    n = webdbg_fbp_set(a, n);
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"n\":%d,\"max\":%d}", id, n, WEBDBG_MAX_FBP);
}

/* {"cmd":"lp","set":[{"a":end,"v":[[end,bytes],...]},...]}: troca os pontos de log. So variaveis na
 * DRAM (o gancho le dentro de interrupcao e com a flash desligada). */
static void cmd_lp(int id, const cJSON *rq, sb_t *o)
{
    const cJSON *set = cJSON_GetObjectItemCaseSensitive(rq, "set"), *it;
    static webdbg_lp_t lp[WEBDBG_MAX_LP];
    int n = 0;
    cJSON_ArrayForEach(it, set) {
        if (n >= WEBDBG_MAX_LP) {
            break;
        }
        webdbg_lp_t *p = &lp[n];
        memset(p, 0, sizeof(*p));
        p->site = (uint32_t)jnum(it, "a", 0);
        int bytes = 0;
        const cJSON *v, *vs = cJSON_GetObjectItemCaseSensitive(it, "v");
        cJSON_ArrayForEach(v, vs) {
            const cJSON *a = cJSON_GetArrayItem(v, 0), *z = cJSON_GetArrayItem(v, 1);
            if (!cJSON_IsNumber(a) || !cJSON_IsNumber(z) || p->nv >= WEBDBG_LP_VARS) {
                continue;
            }
            uint32_t addr = (uint32_t)a->valuedouble, size = (uint32_t)z->valuedouble;
            if (!size || size > 8 || bytes + size > WEBDBG_LP_BYTES || !esp_ptr_in_dram((void *)addr) ||
                !esp_ptr_in_dram((void *)(addr + size - 1))) {
                reply_err(o, id, "variavel fora da RAM interna ou grande demais (ate 8 bytes, 32 no total)");
                return;
            }
            p->addr[p->nv] = addr;
            p->size[p->nv++] = (uint8_t)size;
            bytes += size;
        }
        if (p->site) {
            n++;
        }
    }
    n = webdbg_lp_set(lp, n);
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"n\":%d,\"max\":%d}", id, n, WEBDBG_MAX_LP);
}

/* {"cmd":"cov","on":bool,"n":blocos do projeto,"reset":bool} e {"cmd":"covget","from":posicao} */
static void cmd_cov(int id, const cJSON *rq, sb_t *o)
{
    const cJSON *on = cJSON_GetObjectItemCaseSensitive(rq, "on"), *rs = cJSON_GetObjectItemCaseSensitive(rq, "reset");
    int size = webdbg_cov_set(cJSON_IsTrue(on), (int)jnum(rq, "n", 512), cJSON_IsTrue(rs));
    if (cJSON_IsTrue(on) && !size) {
        reply_err(o, id, "sem memoria para a tabela de cobertura");
        return;
    }
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"on\":%s,\"size\":%d,\"full\":%s}", id, webdbg_cov_on() ? "true" : "false",
              size, webdbg_cov_full() ? "true" : "false");
}

static void cmd_covget(int id, const cJSON *rq, sb_t *o)
{
    static uint32_t pairs[2 * 256];
    int next;
    int n = webdbg_cov_get((int)jnum(rq, "from", 0), pairs, 256, &next);
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"on\":%s,\"full\":%s,\"next\":%d,\"hex\":\"", id,
              webdbg_cov_on() ? "true" : "false", webdbg_cov_full() ? "true" : "false", next);
    for (int i = 0; i < 2 * n; i++) {
        uint32_t v = pairs[i];
        sb_printf(o, "%02x%02x%02x%02x", (unsigned)(v & 255), (unsigned)(v >> 8 & 255), (unsigned)(v >> 16 & 255),
                  (unsigned)(v >> 24));
    }
    sb_printf(o, "\"}");
}

/* {"cmd":"trail","last":bool,"on":bool?}: caminho (ultimos blocos de cada nucleo), o atual ou o de antes
 * do reset; "on" liga/desliga a gravacao */
static void cmd_trail(int id, const cJSON *rq, sb_t *o)
{
    static uint32_t e[3 * WEBDBG_TRAIL_N];
    const cJSON *on = cJSON_GetObjectItemCaseSensitive(rq, "on");
    if (cJSON_IsBool(on)) {
        webdbg_trail_enable(cJSON_IsTrue(on));
    }
    bool last = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(rq, "last"));
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"on\":%s,\"cores\":[", id, webdbg_trail_on() ? "true" : "false");
    for (int c = 0; c < WEBDBG_CORES; c++) {
        int n = webdbg_trail_get(last, c, e, WEBDBG_TRAIL_N);
        if (n < 0) {
            sb_printf(o, "%snull", c ? "," : "");
            continue;
        }
        sb_printf(o, "%s[", c ? "," : "");
        for (int i = 0; i < n; i++) {
            sb_printf(o, "%s%" PRIu32 ",%" PRIu32 ",%" PRIu32, i ? "," : "", e[3 * i], e[3 * i + 1], e[3 * i + 2]);
        }
        sb_printf(o, "]");
    }
    sb_printf(o, "]}");
}

/* {"cmd":"lplog","since":numero}: registros dos pontos de log desde esse numero */
static void cmd_lplog(int id, const cJSON *rq, sb_t *o)
{
    static webdbg_logrec_t recs[48];
    uint32_t next, lost;
    int n = webdbg_log_copy((uint32_t)jnum(rq, "since", 0), recs, 48, &next, &lost);
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"n\":%d,\"next\":%" PRIu32 ",\"lost\":%" PRIu32 ",\"now\":%" PRIu32
              ",\"recs\":[", id, webdbg_lp_count(), next, lost, (uint32_t)xTaskGetTickCount());
    for (int i = 0; i < n; i++) {
        sb_printf(o, "%s[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",\"", i ? "," : "", recs[i].seq, recs[i].site,
                  recs[i].task, recs[i].tick);
        for (int k = 0; k < recs[i].len; k++) {
            sb_printf(o, "%02x", recs[i].data[k]);
        }
        sb_printf(o, "\"]");
    }
    sb_printf(o, "]}");
}

/* {"cmd":"point","p":id,"en":true|false}  e  {"cmd":"go","p":id} */
static void cmd_point(int id, const cJSON *rq, sb_t *o, bool go)
{
    webdbg_point_t *p = webdbg_point_find((uint32_t)jnum(rq, "p", 0));
    if (!p) {
        reply_err(o, id, "ponto nao encontrado");
        return;
    }
    if (go) {
        p->release = true;
    } else {
        p->enabled = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(rq, "en"));
    }
    sb_printf(o, "{\"id\":%d,\"ok\":true}", id);
}

static void cmd_coredump(int id, sb_t *o)
{
    size_t addr = 0, size = 0;
    esp_err_t chk = esp_core_dump_image_check();
    esp_err_t get = esp_core_dump_image_get(&addr, &size);
    if (get != ESP_OK) {
        sb_printf(o, "{\"id\":%d,\"ok\":true,\"present\":false,\"why\":\"%s\"}", id, esp_err_to_name(get));
        return;
    }
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"present\":true,\"size\":%u,\"valid\":%s", id, (unsigned)size,
              chk == ESP_OK ? "true" : "false");
    esp_core_dump_summary_t *sm = malloc(sizeof(esp_core_dump_summary_t));
    if (sm && chk == ESP_OK && esp_core_dump_get_summary(sm) == ESP_OK) {
        sb_printf(o, ",\"task\":");
        sb_str(o, sm->exc_task);
        sb_printf(o, ",\"pc\":%" PRIu32 ",\"elf_sha256\":", sm->exc_pc);
        sb_str(o, (const char *)sm->app_elf_sha256);
#if __XTENSA__
        sb_printf(o, ",\"cause\":%" PRIu32 ",\"vaddr\":%" PRIu32 ",\"corrupted\":%s,\"bt\":[", sm->ex_info.exc_cause,
                  sm->ex_info.exc_vaddr, sm->exc_bt_info.corrupted ? "true" : "false");
        for (uint32_t i = 0; i < sm->exc_bt_info.depth && i < 16; i++) {
            sb_printf(o, "%s%" PRIu32, i ? "," : "", sm->exc_bt_info.bt[i]);
        }
        sb_putc(o, ']');
#else
        sb_printf(o, ",\"mcause\":%" PRIu32 ",\"mtval\":%" PRIu32 ",\"ra\":%" PRIu32 ",\"sp\":%" PRIu32
                     ",\"stack\":\"",
                  sm->ex_info.mcause, sm->ex_info.mtval, sm->ex_info.ra, sm->ex_info.sp);
        sb_hex(o, sm->exc_bt_info.stackdump, sm->exc_bt_info.dump_size);
        sb_putc(o, '"');
#endif
    }
    free(sm);
    sb_putc(o, '}');
}

static void cmd_blackbox(int id, sb_t *o)
{
    const webdbg_blackbox_t *bb = webdbg_blackbox();
    if (!bb->valid) {
        sb_printf(o, "{\"id\":%d,\"ok\":true,\"valid\":false}", id);
        return;
    }
    sb_printf(o, "{\"id\":%d,\"ok\":true,\"valid\":true,\"reason\":%d,\"reason_str\":\"%s\",\"uptime_ms\":%" PRIu32
                 ",\"cores\":[",
              id, bb->reason, reset_reason_str((esp_reset_reason_t)bb->reason), bb->uptime_ms);
    for (int c = 0; c < WEBDBG_CORES; c++) {
        sb_printf(o, "%s{\"seq\":%" PRIu32 ",\"n\":%" PRIu32 ",\"hex\":\"", c ? "," : "", bb->seq[c], bb->count[c]);
        for (uint32_t k = 0; k < bb->count[c]; k++) {
            sb_hex_u32(o, bb->samples[c][k].pc);
            sb_hex_u32(o, bb->samples[c][k].ra);
            sb_hex_u32(o, bb->samples[c][k].task);
        }
        sb_printf(o, "\"}");
    }
    sb_printf(o, "],\"names\":[");
    for (uint32_t i = 0; i < bb->names_count; i++) {
        sb_printf(o, "%s[%" PRIu32 ",", i ? "," : "", bb->name_tcb[i]);
        sb_str(o, bb->names[i]);
        sb_putc(o, ']');
    }
    sb_printf(o, "]}");
}

static void restart_cb(void *arg)
{
    esp_restart();
}

static void dispatch(const cJSON *rq, sb_t *o)
{
    int id = (int)jnum(rq, "id", 0);
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(rq, "cmd");
    const char *cmd = cJSON_IsString(c) ? c->valuestring : "";

    if (!strcmp(cmd, "info")) {
        cmd_info(id, o);
    } else if (!strcmp(cmd, "tasks")) {
        cmd_tasks(id, o);
    } else if (!strcmp(cmd, "samples")) {
        cmd_samples(id, rq, o);
    } else if (!strcmp(cmd, "read")) {
        cmd_read(id, rq, o);
    } else if (!strcmp(cmd, "readm")) {
        cmd_readm(id, rq, o);
    } else if (!strcmp(cmd, "write")) {
        cmd_write(id, rq, o);
    } else if (!strcmp(cmd, "points")) {
        cmd_points(id, o);
    } else if (!strcmp(cmd, "point")) {
        cmd_point(id, rq, o, false);
    } else if (!strcmp(cmd, "go")) {
        cmd_point(id, rq, o, true);
    } else if (!strcmp(cmd, "fbp")) {
        cmd_fbp(id, rq, o);
    } else if (!strcmp(cmd, "lp")) {
        cmd_lp(id, rq, o);
    } else if (!strcmp(cmd, "lplog")) {
        cmd_lplog(id, rq, o);
    } else if (!strcmp(cmd, "bootstop")) {   /* {"mode":0 nao para|1 sempre|2 so no proximo boot} */
        esp_err_t e = webdbg_bootstop_set((int)jnum(rq, "mode", 0));
        if (e == ESP_OK) {
            sb_printf(o, "{\"id\":%d,\"ok\":true,\"bootstop\":%d}", id, webdbg_bootstop_get());
        } else {
            reply_err(o, id, esp_err_to_name(e));
        }
    } else if (!strcmp(cmd, "trail")) {
        cmd_trail(id, rq, o);
    } else if (!strcmp(cmd, "cov")) {
        cmd_cov(id, rq, o);
    } else if (!strcmp(cmd, "covget")) {
        cmd_covget(id, rq, o);
    } else if (!strcmp(cmd, "fgo")) {   /* {"i":posicao} ou {"i":-1} para soltar todas */
        webdbg_stop_release((int)jnum(rq, "i", -1));
        sb_printf(o, "{\"id\":%d,\"ok\":true}", id);
    } else if (!strcmp(cmd, "fstep")) {
        /* {"i":posicao,"mode":1 entrar|2 proxima linha|3 sair|5 executar ate aqui,"to":[end,...]} */
        uint32_t to[WEBDBG_RUNTO_MAX];
        int nto = 0;
        const cJSON *it, *ja = cJSON_GetObjectItemCaseSensitive(rq, "to");
        cJSON_ArrayForEach(it, ja) {
            if (cJSON_IsNumber(it) && nto < WEBDBG_RUNTO_MAX) {
                to[nto++] = (uint32_t)it->valuedouble;
            }
        }
        if (webdbg_stop_step((int)jnum(rq, "i", -1), (int)jnum(rq, "mode", 0), to, nto)) {
            sb_printf(o, "{\"id\":%d,\"ok\":true}", id);
        } else {
            reply_err(o, id, "essa parada nao aceita passo");
        }
    } else if (!strcmp(cmd, "fpause")) {  /* {"h":tarefa}: para no proximo bloco do projeto */
        TaskHandle_t all[WEBDBG_MAX_TASKS], h = (TaskHandle_t)(uintptr_t)jnum(rq, "h", 0);
        int n = webdbg_task_list(all, WEBDBG_MAX_TASKS);
        bool exists = false;
        for (int k = 0; k < n; k++) {
            exists |= all[k] == h;
        }
        if (exists && webdbg_task_pause(h)) {
            sb_printf(o, "{\"id\":%d,\"ok\":true}", id);
        } else {
            reply_err(o, id, "a tarefa ja esta parada ou andando");
        }
    } else if (!strcmp(cmd, "fstepx")) {  /* {"h":tarefa} desiste do passo e deixa seguir; h=0: todas */
        webdbg_step_cancel((void *)(uintptr_t)jnum(rq, "h", 0));
        sb_printf(o, "{\"id\":%d,\"ok\":true}", id);
    } else if (!strcmp(cmd, "coredump")) {
        cmd_coredump(id, o);
    } else if (!strcmp(cmd, "coredump_erase")) {
        esp_err_t e = esp_core_dump_image_erase();
        if (e == ESP_OK) {
            sb_printf(o, "{\"id\":%d,\"ok\":true}", id);
        } else {
            reply_err(o, id, esp_err_to_name(e));
        }
    } else if (!strcmp(cmd, "blackbox")) {
        cmd_blackbox(id, o);
    } else if (!strcmp(cmd, "restart")) {
        static esp_timer_handle_t t;
        const esp_timer_create_args_t a = {.callback = restart_cb, .name = "webdbg_rst"};
        if (!t) {
            esp_timer_create(&a, &t);
        }
        esp_timer_start_once(t, 300 * 1000);   /* da tempo da resposta sair */
        sb_printf(o, "{\"id\":%d,\"ok\":true}", id);
    } else {
        reply_err(o, id, "comando desconhecido");
    }
}

/* ================================================================================================
 * Handlers HTTP
 * ================================================================================================ */
static esp_err_t ws_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        ESP_LOGI(TAG, "pagina conectada");
        return ESP_OK;   /* handshake do websocket */
    }
    httpd_ws_frame_t f = {0};
    esp_err_t err = httpd_ws_recv_frame(req, &f, 0);
    if (err != ESP_OK) {
        return err;
    }
    if (f.len == 0 || f.len > 8192) {
        return f.len ? ESP_FAIL : ESP_OK;
    }
    uint8_t *in = malloc(f.len + 1);
    if (!in) {
        return ESP_ERR_NO_MEM;
    }
    f.payload = in;
    err = httpd_ws_recv_frame(req, &f, f.len);
    if (err != ESP_OK || f.type != HTTPD_WS_TYPE_TEXT) {
        free(in);
        return err;
    }
    in[f.len] = 0;
    cJSON *rq = cJSON_Parse((const char *)in);
    free(in);

    sb_t o;
    sb_init(&o, 1024);
    if (rq) {
        dispatch(rq, &o);
        cJSON_Delete(rq);
    } else {
        reply_err(&o, 0, "JSON invalido");
    }
    if (o.err) {
        free(o.b);
        sb_init(&o, 128);
        reply_err(&o, 0, "sem memoria para a resposta");
    }
    httpd_ws_frame_t r = {.type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)o.b, .len = o.n};
    err = httpd_ws_send_frame(req, &r);
    free(o.b);
    return err;
}

static esp_err_t index_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, webdbg_index_html, webdbg_index_html_len);
}

static esp_err_t coredump_handler(httpd_req_t *req)
{
    size_t addr = 0, size = 0;
    if (esp_core_dump_image_get(&addr, &size) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "nenhum core dump gravado");
        return ESP_OK;
    }
    uint8_t *buf = malloc(2048);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"coredump.bin\"");
    esp_err_t err = ESP_OK;
    for (size_t off = 0; off < size && err == ESP_OK; off += 2048) {
        size_t n = size - off < 2048 ? size - off : 2048;
        err = esp_flash_read(NULL, buf, addr + off, n);
        if (err == ESP_OK) {
            err = httpd_resp_send_chunk(req, (const char *)buf, n);
        }
    }
    free(buf);
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }
    return err;
}

/* Simbolos acrescentados ao firmware.bin pelo scripts/webdbg_symbols.py, logo depois do fim da imagem.
 * O fim da imagem sai do cabecalho: segmentos, checksum (alinhado a 16) e o SHA opcional. */
static bool symbols_find(const esp_partition_t **part, uint32_t *off, uint32_t *len)
{
    const esp_partition_t *p = esp_ota_get_running_partition();
    uint8_t h[24];
    if (!p || esp_partition_read(p, 0, h, sizeof(h)) != ESP_OK || h[0] != 0xE9) {
        return false;
    }
    uint32_t pos = sizeof(h);
    for (int i = 0; i < h[1]; i++) {
        uint32_t seg[2];   /* endereco de carga, tamanho */
        if (esp_partition_read(p, pos, seg, sizeof(seg)) != ESP_OK) {
            return false;
        }
        pos += sizeof(seg) + seg[1];
        if (pos > p->size) {
            return false;
        }
    }
    pos = (pos + 1 + 15) & ~15u;
    if (h[23]) {
        pos += 32;
    }
    uint8_t m[16];
    if (pos + sizeof(m) > p->size || esp_partition_read(p, pos, m, sizeof(m)) != ESP_OK ||
        memcmp(m, "WDBGSYM1", 8) != 0) {
        return false;
    }
    uint32_t n;
    memcpy(&n, m + 8, 4);
    if (n == 0 || pos + sizeof(m) + n > p->size) {
        return false;
    }
    *part = p;
    *off = pos + sizeof(m);
    *len = n;
    return true;
}

static esp_err_t symbols_handler(httpd_req_t *req)
{
    const esp_partition_t *p;
    uint32_t off, len;
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    if (!symbols_find(&p, &off, &len)) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "firmware sem simbolos (scripts/webdbg_symbols.py)");
        return ESP_OK;
    }
    uint8_t *buf = malloc(2048);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");   /* o navegador descompacta sozinho */
    esp_err_t err = ESP_OK;
    for (uint32_t i = 0; i < len && err == ESP_OK; i += 2048) {
        uint32_t n = len - i < 2048 ? len - i : 2048;
        err = esp_partition_read(p, off + i, buf, n);
        if (err == ESP_OK) {
            err = httpd_resp_send_chunk(req, (const char *)buf, n);
        }
    }
    free(buf);
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }
    return err;
}

#if WEBDBG_CAPTIVE
/* Portal cativo: qualquer endereco que nao existe (os testes de conexao do celular/PC) vai para a pagina */
static esp_err_t captive_404(httpd_req_t *req, httpd_err_code_t code)
{
    char url[32];
    snprintf(url, sizeof(url), "http://%s/", webdbg_wifi_ip());
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", url);
    return httpd_resp_send(req, NULL, 0);
}
#endif

esp_err_t webdbg_server_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = webdbg_port();
    cfg.ctrl_port = 32768 + (webdbg_port() % 1000);   /* porta interna; nao pode repetir entre servidores */
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;
    cfg.max_open_sockets = 4;
#if WEBDBG_CORES > 1
    cfg.core_id = WEBDBG_SERVER_CORE;
#endif
    esp_err_t err = httpd_start(&s_srv, &cfg);
    if (err != ESP_OK) {
        return err;
    }
    static const httpd_uri_t u_index = {.uri = "/", .method = HTTP_GET, .handler = index_handler};
    static const httpd_uri_t u_ws = {.uri = "/ws", .method = HTTP_GET, .handler = ws_handler, .is_websocket = true};
    static const httpd_uri_t u_cd = {.uri = "/coredump.bin", .method = HTTP_GET, .handler = coredump_handler};
    httpd_register_uri_handler(s_srv, &u_index);
    httpd_register_uri_handler(s_srv, &u_ws);
    httpd_register_uri_handler(s_srv, &u_cd);
    static const httpd_uri_t u_sym = {.uri = "/symbols.json", .method = HTTP_GET, .handler = symbols_handler};
    httpd_register_uri_handler(s_srv, &u_sym);
#if WEBDBG_CAPTIVE
    /* com o AP proprio na porta 80, o teste de conexao do celular/PC chega aqui: redireciona */
    if (webdbg_wifi_mode() == 0 && webdbg_port() == 80) {
        httpd_register_err_handler(s_srv, HTTPD_404_NOT_FOUND, captive_404);
    }
#endif
    return ESP_OK;
}
