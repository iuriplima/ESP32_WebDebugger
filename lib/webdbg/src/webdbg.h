/*
 * webdbg.h: depurador web que roda no proprio ESP32.
 *
 * Uso minimo (Arduino):
 *     #include "webdbg.h"
 *     void setup() { webdbg_start(); ... }
 *
 * Depois abra a pagina (no modo AP: rede "ESP-DEBUG-xxxx", http://192.168.4.1).
 * Opcoes (rede, senha, escrita...) ficam em webdbg_config.h e se mudam por build_flags.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Inicia tudo: Wi-Fi (conforme o menuconfig), amostragem de PC, caixa-preta e servidor web.
 * Chamar uma vez, de preferencia no inicio do app_main. */
esp_err_t webdbg_start(void);

/* ---------------------------------------------------------------------------------------------
 * Rastro: DBG_TRACE() grava "arquivo:linha" como o ultimo ponto por onde a tarefa atual passou.
 * Custa poucos microssegundos; serve para saber onde uma tarefa bloqueada parou.
 * Nao usar dentro de interrupcao. */
#define DBG_TRACE() webdbg_trace_here(__FILE__, __LINE__)

/* ---------------------------------------------------------------------------------------------
 * Ponto de parada por software: DBG_POINT("nome") aparece na pagina. Se for ativado la, a tarefa
 * que passar por ele fica parada ate clicar "Continuar". As outras tarefas seguem rodando.
 * Nao usar dentro de interrupcao nem com interrupcoes desligadas. */
typedef struct webdbg_point {
    const char *name;
    const char *file;
    int line;
    volatile bool enabled;          /* ativado pela pagina */
    volatile bool release;          /* "Continuar" clicado */
    volatile uint32_t hits;         /* quantas vezes passou */
    volatile void *paused_task;     /* tarefa parada aqui (NULL = nenhuma) */
    struct webdbg_point *next;
    bool registered;
} webdbg_point_t;

#define DBG_POINT(nome)                                                                        \
    do {                                                                                       \
        static webdbg_point_t _webdbg_pt = {(nome), __FILE__, __LINE__};                       \
        webdbg_point_hit(&_webdbg_pt);                                                         \
    } while (0)

/* Implementacao das macros (nao chamar direto). */
void webdbg_trace_here(const char *file, int line);
void webdbg_point_hit(webdbg_point_t *pt);

#ifdef __cplusplus
}

/* Para projeto que ja tem WebServer do Arduino na porta 80 (com WEBDBG_WIFI_MODE=2): ao entrar na
 * rede, o celular/PC abre o depurador sozinho (portal cativo). Registra no servidor da aplicacao as
 * rotas que os sistemas usam para testar a conexao e liga o DNS do portal. Chamar depois de
 * webdbg_start(); a aplicacao precisa continuar chamando handleClient() desse servidor. */
class WebServer;
void webdbg_captive_attach(WebServer &srv);
#endif
