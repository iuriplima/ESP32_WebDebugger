/*
 * demo.c: aplicacao de demonstracao do depurador web (em C para os nomes aparecerem limpos).
 *
 * Tres tarefas mexem em variaveis globais para voce acompanhar na pagina. Para testar o
 * "onde esta travado", escreva pela pagina na variavel g_demo_modo:
 *   1 = a tarefa "trabalho" entra num laco infinito em funcao_que_trava()
 *       (a amostragem mostra o laco ao vivo; depois de ~5 s o watchdog reinicia o chip e a
 *        caixa-preta mostra onde estava)
 *   2 = a tarefa "trabalho" escreve num ponteiro nulo (gera core dump; veja a aba Core dump)
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "demo.h"
#include "webdbg.h"

static const char *TAG = "demo";

/* ---- variaveis para observar na aba "Variaveis" ---------------------------------------------- */
typedef struct {
    int16_t x, y, z;
} vetor_t;

volatile uint32_t g_contador;
volatile float g_temperatura = 25.0f;
volatile int32_t g_setpoint = 100;
volatile bool g_led;
volatile uint8_t g_demo_modo;   /* 0 normal, 1 trava, 2 crash */
volatile vetor_t g_acel;
volatile uint32_t g_historico[8];
volatile uint32_t g_giros;      /* voltas do laco travado */
volatile char g_mensagem[32] = "ola do ESP32";   /* tipo "str" na pagina; da para trocar o texto */

static volatile uint32_t s_ciclos_sensor;   /* "static" tambem aparece (simbolo local no .elf) */

/* ---- tarefas -------------------------------------------------------------------------------- */
static void tarefa_contador(void *arg)
{
    for (;;) {
        DBG_TRACE();
        g_contador++;
        g_historico[g_contador % 8] = g_contador;
        g_historico[1] = (uint32_t)g_mensagem[0];   /* usa a mensagem (senao o linker descarta) */
        g_led = !g_led;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

static void tarefa_sensor(void *arg)
{
    float t = 0;
    for (;;) {
        t += 0.05f;
        g_temperatura = 25.0f + 5.0f * sinf(t) + (float)(g_setpoint - 100) / 10.0f;
        g_acel.x = (int16_t)(1000 * sinf(t));
        g_acel.y = (int16_t)(1000 * cosf(t));
        g_acel.z = 980;
        s_ciclos_sensor++;
        DBG_POINT("sensor: depois da leitura");
        DBG_TRACE();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

/* noinline: para aparecer com o proprio nome na amostragem */
static __attribute__((noinline)) void funcao_que_trava(void)
{
    ESP_LOGW(TAG, "entrando no laco infinito (g_demo_modo=1)");
    DBG_TRACE();
    while (g_demo_modo == 1) {
        g_giros++;   /* sem vTaskDelay: o nucleo fica preso aqui */
    }
}

static __attribute__((noinline)) void funcao_que_quebra(void)
{
    ESP_LOGW(TAG, "escrevendo num ponteiro nulo (g_demo_modo=2)");
    DBG_TRACE();
    volatile uint32_t *p = NULL;
    *p = 0xDEAD;
}

static __attribute__((noinline)) uint32_t calcula_algo(uint32_t n)
{
    uint32_t acc = 0;
    for (uint32_t i = 0; i < n; i++) {
        acc += (i * 2654435761u) >> 7;
    }
    return acc;
}

static void tarefa_trabalho(void *arg)
{
    /* vigiada pelo watchdog: se ficar presa, o chip reinicia e a caixa-preta mostra onde */
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        DBG_TRACE();
        if (g_demo_modo == 1) {
            funcao_que_trava();
        } else if (g_demo_modo == 2) {
            funcao_que_quebra();
        }
        g_historico[0] = calcula_algo(20000);   /* um pouco de CPU para aparecer na amostragem */
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void demo_start(void)
{
    xTaskCreate(tarefa_contador, "contador", 3072, NULL, 3, NULL);
    xTaskCreate(tarefa_sensor, "sensor", 3072, NULL, 4, NULL);
    /* No ESP32 de dois nucleos o "trabalho" fica no nucleo 1, longe do servidor web (nucleo 0). */
    xTaskCreatePinnedToCore(tarefa_trabalho, "trabalho", 3072, NULL, 5, NULL, portNUM_PROCESSORS > 1 ? 1 : 0);
    ESP_LOGI(TAG, "demo rodando");
}
