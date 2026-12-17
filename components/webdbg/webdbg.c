/*
 * webdbg.c: inicializacao do depurador web.
 */
#include <stdlib.h>
#include "esp_log.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "webdbg_priv.h"

static const char *TAG = "webdbg";

/* A cada 500 ms grava na RTC o nome de cada tarefa e o tempo ligado, para a caixa-preta
 * conseguir dizer "qual tarefa" mesmo depois de um reset. */
static void blackbox_task(void *arg)
{
    TaskStatus_t *st = NULL;
    UBaseType_t cap = 0;
    for (;;) {
        UBaseType_t n = uxTaskGetNumberOfTasks() + 2;
        if (n > cap) {
            free(st);
            st = malloc(n * sizeof(TaskStatus_t));
            cap = st ? n : 0;
        }
        if (st) {
            UBaseType_t got = uxTaskGetSystemState(st, cap, NULL);
            webdbg_blackbox_update(st, got);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

static esp_err_t nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    return err;
}

esp_err_t webdbg_start(void)
{
    static bool started;
    if (started) {
        return ESP_OK;
    }
    started = true;

    webdbg_sampler_start();

    esp_err_t err = nvs_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS: %s", esp_err_to_name(err));
        return err;
    }
    err = webdbg_wifi_start();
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
                            WEBDBG_CORES > 1 ? CONFIG_WEBDBG_SERVER_CORE : 0);
    ESP_LOGI(TAG, "depurador web pronto: %s", webdbg_wifi_desc());
    return ESP_OK;
}
