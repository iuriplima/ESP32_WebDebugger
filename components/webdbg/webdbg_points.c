/*
 * webdbg_points.c: rastros (DBG_TRACE) e pontos de parada por software (DBG_POINT).
 */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "webdbg_priv.h"

/* ---- rastros: ultimo "arquivo:linha" de cada tarefa ------------------------------------------ */
typedef struct {
    void *task;
    const char *file;
    int line;
    uint32_t tick;
} trace_t;

static trace_t s_tr[CONFIG_WEBDBG_MAX_TASKS];
static portMUX_TYPE s_tr_mux = portMUX_INITIALIZER_UNLOCKED;

void webdbg_trace_here(const char *file, int line)
{
    void *t = xTaskGetCurrentTaskHandle();
    uint32_t now = xTaskGetTickCount();
    int slot = -1;
    int oldest = 0;

    taskENTER_CRITICAL(&s_tr_mux);
    for (int i = 0; i < CONFIG_WEBDBG_MAX_TASKS; i++) {
        if (s_tr[i].task == t) {
            slot = i;
            break;
        }
        if (slot < 0 && s_tr[i].task == NULL) {
            slot = i;   /* primeira posicao livre; continua procurando a da propria tarefa */
        }
        if ((int32_t)(s_tr[i].tick - s_tr[oldest].tick) < 0) {
            oldest = i;
        }
    }
    if (slot < 0) {
        slot = oldest;  /* tabela cheia: reaproveita a mais antiga (tarefas apagadas somem assim) */
    }
    s_tr[slot].task = t;
    s_tr[slot].file = file;
    s_tr[slot].line = line;
    s_tr[slot].tick = now;
    taskEXIT_CRITICAL(&s_tr_mux);
}

bool webdbg_trace_get(void *task, const char **file, int *line, uint32_t *tick)
{
    bool found = false;
    taskENTER_CRITICAL(&s_tr_mux);
    for (int i = 0; i < CONFIG_WEBDBG_MAX_TASKS; i++) {
        if (s_tr[i].task == task) {
            *file = s_tr[i].file;
            *line = s_tr[i].line;
            *tick = s_tr[i].tick;
            found = true;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_tr_mux);
    return found;
}

/* ---- pontos de parada ---------------------------------------------------------------------------
 * Cada DBG_POINT e uma struct estatica; na primeira passagem ela entra numa lista ligada. */
static webdbg_point_t *s_points;
static portMUX_TYPE s_pt_mux = portMUX_INITIALIZER_UNLOCKED;

void webdbg_point_hit(webdbg_point_t *pt)
{
    if (!pt->registered) {
        taskENTER_CRITICAL(&s_pt_mux);
        if (!pt->registered) {
            pt->next = s_points;
            s_points = pt;
            pt->registered = true;
        }
        taskEXIT_CRITICAL(&s_pt_mux);
    }
    pt->hits++;
    if (!pt->enabled || xPortInIsrContext()) {
        return;
    }
    webdbg_trace_here(pt->file, pt->line);
    pt->release = false;
    pt->paused_task = xTaskGetCurrentTaskHandle();
    /* Espera dormindo: as outras tarefas (e o servidor) continuam rodando. */
    while (pt->enabled && !pt->release) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    pt->paused_task = NULL;
    pt->release = false;
}

webdbg_point_t *webdbg_points_first(void)
{
    return s_points;
}

webdbg_point_t *webdbg_point_find(uint32_t id)
{
    for (webdbg_point_t *p = s_points; p; p = p->next) {
        if ((uint32_t)p == id) {
            return p;
        }
    }
    return NULL;
}
