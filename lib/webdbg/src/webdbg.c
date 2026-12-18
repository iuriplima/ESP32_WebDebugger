/*
 * webdbg.c: inicializacao do depurador web e lista de tarefas.
 */
#include <stdio.h>
#include <stdlib.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "webdbg_priv.h"
#if !configUSE_TRACE_FACILITY
#include "freertos/task_snapshot.h"
#endif

static const char *TAG = "webdbg";

int webdbg_task_list(TaskHandle_t *out, int max)
{
    int n = 0;
#if configUSE_TRACE_FACILITY
    /* Arduino 3.x / ESP-IDF 5: API oficial */
    UBaseType_t cap = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *st = malloc(cap * sizeof(TaskStatus_t));
    if (!st) {
        return 0;
    }
    UBaseType_t got = uxTaskGetSystemState(st, cap, NULL);
    for (UBaseType_t i = 0; i < got && n < max; i++) {
        out[n++] = st[i].xHandle;
    }
    free(st);
#else
    /* Arduino 2.x (ESP-IDF 4.4 sem configUSE_TRACE_FACILITY): o snapshot que o core dump usa.
     * Ele percorre as listas do kernel sem trava; tarefas criadas/apagadas no mesmo instante
     * podem faltar ou aparecer duplicadas numa leitura. */
    UBaseType_t cap = uxTaskGetNumberOfTasks() + 4;
    TaskSnapshot_t *snap = malloc(cap * sizeof(TaskSnapshot_t));
    if (!snap) {
        return 0;
    }
    UBaseType_t tcb_size = 0;
    UBaseType_t got = uxTaskGetSnapshotAll(snap, cap, &tcb_size);
    for (UBaseType_t i = 0; i < got && n < max; i++) {
        out[n++] = (TaskHandle_t)snap[i].pxTCB;
    }
    free(snap);
#endif
    return n;
}

/* A cada 500 ms grava na RTC o nome de cada tarefa e o tempo ligado, para a caixa-preta
 * conseguir dizer "qual tarefa" mesmo depois de um reset. */
static void blackbox_task(void *arg)
{
    TaskHandle_t tasks[WEBDBG_MAX_TASKS];
    for (;;) {
        int n = webdbg_task_list(tasks, WEBDBG_MAX_TASKS);
        webdbg_blackbox_update(tasks, n);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

static esp_err_t start_mode(int mode)
{
    static bool started;
    if (started) {
        return ESP_OK;
    }
    started = true;

    webdbg_sampler_start();

    esp_err_t err = webdbg_wifi_start(mode);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi: %s", esp_err_to_name(err));
        return err;
    }
    err = webdbg_server_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "servidor: %s", esp_err_to_name(err));
        return err;
    }
    xTaskCreatePinnedToCore(blackbox_task, "webdbg_bb", 3072, NULL, 1, NULL,
                            WEBDBG_CORES > 1 ? WEBDBG_SERVER_CORE : 0);
    printf("[webdbg] depurador web pronto: %s\n", webdbg_wifi_desc());
    return ESP_OK;
}

/* Chamada a mao (sem o lib_deps): no modo automatico decide na hora pelo estado do Wi-Fi. */
esp_err_t webdbg_start(void)
{
    webdbg_trail_boot();
#if WEBDBG_WIFI_MODE == 3
    return start_mode(webdbg_wifi_decide(0));
#else
    return start_mode(WEBDBG_WIFI_MODE);
#endif
}

#if WEBDBG_AUTO
/* Partida automatica: roda logo depois do initArduino(), em paralelo com o setup() do projeto. */
static void auto_task(void *arg)
{
    webdbg_sampler_start();   /* ja amostra (e alimenta a caixa-preta) enquanto espera o Wi-Fi */
#if WEBDBG_WIFI_MODE == 3
    int mode = webdbg_wifi_decide(WEBDBG_AUTO_WAIT_MS);
#else
    int mode = WEBDBG_WIFI_MODE;
    if (mode == 2) {
        webdbg_wifi_decide(WEBDBG_AUTO_WAIT_MS);   /* espera o projeto ligar o Wi-Fi */
    }
#endif
    start_mode(mode);
    vTaskDelete(NULL);
}

void webdbg_autostart(void)
{
    webdbg_trail_boot();   /* antes do setup(): o caminho de antes do reset ainda esta intacto */
    xTaskCreatePinnedToCore(auto_task, "webdbg_auto", 4096, NULL, 2, NULL,
                            WEBDBG_CORES > 1 ? WEBDBG_SERVER_CORE : 0);
}
#endif
