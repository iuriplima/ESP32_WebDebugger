/* webdbg_priv.h: declaracoes compartilhadas entre os arquivos do depurador (nao e API publica). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_idf_version.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "webdbg.h"
#include "webdbg_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- compatibilidade: Arduino-ESP32 2.x (ESP-IDF 4.4) e 3.x (ESP-IDF 5.x) ---------------------- */
#define WEBDBG_IDF5 (ESP_IDF_VERSION_MAJOR >= 5)
#define WEBDBG_CORES portNUM_PROCESSORS

#if WEBDBG_IDF5
#define WEBDBG_CURRENT_TCB pxCurrentTCBs
#else
#define WEBDBG_CURRENT_TCB pxCurrentTCB
#endif
/* Definido em tasks.c (nao e exportado nos headers, mas e global: o port em assembly usa). */
extern void *volatile WEBDBG_CURRENT_TCB[];

/* Uma amostra: onde a tarefa estava quando o tick do FreeRTOS a interrompeu. */
typedef struct {
    uint32_t pc;    /* endereco da instrucao interrompida */
    uint32_t ra;    /* endereco de retorno (quem chamou a funcao); 0 se desconhecido */
    uint32_t task;  /* TCB (handle) da tarefa interrompida */
} webdbg_sample_t;

/* ---- webdbg.c ---------------------------------------------------------------------------------- */
/* Lista as tarefas existentes (handles). Devolve quantas escreveu em out. */
int webdbg_task_list(TaskHandle_t *out, int max);

/* ---- webdbg_sampler.c: amostragem de PC e caixa-preta ------------------------------------------ */
void webdbg_sampler_start(void);
uint32_t webdbg_sampler_capacity(void);
/* Copia as amostras de numero >= since (as mais antigas que ja sairam do buffer sao puladas).
 * Devolve quantas copiou; *first recebe o numero de sequencia da primeira copiada. */
int webdbg_sampler_copy(int core, uint32_t since, webdbg_sample_t *out, int max, uint32_t *first);
bool webdbg_sampler_last(int core, webdbg_sample_t *out);
/* PC salvo de uma tarefa que NAO esta rodando (frame gravado na ultima troca de contexto). */
bool webdbg_task_saved_pc(void *task, uint32_t *pc, uint32_t *ra);
/* Tarefa rodando agora em cada nucleo. */
void *webdbg_running_task(int core);

/* Caixa-preta: amostras de antes do ultimo reset, guardadas na memoria RTC. */
typedef struct {
    bool valid;
    int reason;                   /* esp_reset_reason_t do boot atual */
    uint32_t uptime_ms;           /* tempo ligado antes do reset (aprox., atualizado a cada 500 ms) */
    uint32_t seq[WEBDBG_CORES];   /* amostras totais em cada nucleo antes do reset */
    uint32_t count[WEBDBG_CORES]; /* amostras guardadas em cada nucleo */
    const webdbg_sample_t *samples[WEBDBG_CORES]; /* em ordem cronologica */
    uint32_t names_count;
    const uint32_t *name_tcb;     /* names_count TCBs */
    const char (*names)[16];      /* nomes correspondentes */
} webdbg_blackbox_t;

const webdbg_blackbox_t *webdbg_blackbox(void);
/* Atualiza na RTC a tabela TCB -> nome das tarefas e o tempo ligado (chamado periodicamente). */
void webdbg_blackbox_update(const TaskHandle_t *tasks, int n);

/* ---- webdbg_points.c: rastros (DBG_TRACE) e pontos de parada (DBG_POINT) ------------------------ */
bool webdbg_trace_get(void *task, const char **file, int *line, uint32_t *tick);
webdbg_point_t *webdbg_points_first(void);
webdbg_point_t *webdbg_point_find(uint32_t id);

/* ---- webdbg_breaks.c: pontos de parada e passo a passo ------------------------------------------ */
#define WEBDBG_MAX_FBP   32   /* enderecos com ponto ativo ao mesmo tempo (uma linha pode ter mais de um bloco) */
#define WEBDBG_MAX_STOPS 8    /* tarefas paradas ao mesmo tempo */
#define WEBDBG_STOP_BT   16   /* niveis da pilha de chamadas guardados (so Xtensa) */

/* passo a passo: ate onde a tarefa anda antes de parar de novo */
#define WEBDBG_STEP_INTO 1    /* proximo bloco, mesmo dentro de uma funcao chamada ("Entrar") */
#define WEBDBG_STEP_OVER 2    /* proximo bloco desta funcao, ou de quem chamou ("Proxima linha") */
#define WEBDBG_STEP_OUT  3    /* proximo bloco de quem chamou ("Sair da funcao") */
#define WEBDBG_STEP_PAUSE 4   /* tarefa rodando: para no proximo bloco do projeto ("Pausar") */
#define WEBDBG_STEP_RUNTO 5   /* para quando chegar num dos enderecos dados ("Executar ate aqui") */
#define WEBDBG_RUNTO_MAX  8   /* enderecos de uma linha para o "Executar ate aqui" */
#define WEBDBG_STEP_BOOT  6   /* parada no inicio (primeiro bloco do projeto que a loopTask executa) */

typedef struct {
    void *volatile task;      /* tarefa parada (NULL = posicao livre) */
    uint32_t fn;              /* endereco em que parou (bloco, ou funcao com -finstrument-functions) */
    uint32_t caller;          /* endereco de onde ela foi chamada (0 = desconhecido) */
    uint32_t since;           /* tick em que parou */
    uint32_t seq;             /* numero da parada (a pagina ve que e outra, mesmo no mesmo endereco) */
    uint32_t sp;             /* ponteiro de pilha no gancho (0 = sem passo a passo) */
    uint32_t bt[WEBDBG_STOP_BT];
    int depth;
    uint8_t step;             /* parou por causa de um passo (WEBDBG_STEP_*) ou 0 = ponto de parada */
    volatile uint8_t step_req; /* pedido junto com o "Continuar": anda um passo */
    uint8_t nto;              /* "Executar ate aqui": enderecos onde parar */
    uint32_t to[WEBDBG_RUNTO_MAX];
    /* registradores da funcao parada (para as variaveis locais): Xtensa a0..a7 (nregs 8),
     * RISC-V s0..s11 (nregs 12); fsp = ponteiro de pilha dela. nregs 0 = nao capturados. */
    uint8_t nregs;
    uint32_t fsp;
    uint32_t regs[12];
    volatile bool release;    /* "Continuar" */
} webdbg_stop_t;

/* tarefa andando um passo (ainda nao chegou no bloco onde vai parar) */
typedef struct {
    void *volatile task;      /* NULL = posicao livre */
    uint32_t sp;              /* ponteiro de pilha de onde ela saiu */
    uint32_t since;           /* tick em que saiu */
    uint8_t mode;             /* WEBDBG_STEP_* */
    uint8_t nto;              /* WEBDBG_STEP_RUNTO: quantos enderecos em to[] */
    uint32_t to[WEBDBG_RUNTO_MAX];
} webdbg_step_t;

bool webdbg_fbp_available(void);
bool webdbg_step_available(void);   /* firmware com -fsanitize-coverage=trace-pc */
int webdbg_fbp_set(const uint32_t *addrs, int n);
int webdbg_fbp_get(uint32_t *out, int max);
const webdbg_stop_t *webdbg_stops(void);
void webdbg_stop_release(int idx);   /* -1 = todas */
/* solta a tarefa para andar um passo; no WEBDBG_STEP_RUNTO, to[] sao os enderecos onde parar */
bool webdbg_stop_step(int idx, int mode, const uint32_t *to, int nto);
bool webdbg_task_pause(void *task);         /* tarefa rodando para no proximo bloco do projeto */
const webdbg_step_t *webdbg_steps(void);    /* WEBDBG_MAX_STOPS posicoes */
void webdbg_step_cancel(void *task);        /* desiste do passo e deixa a tarefa seguir; NULL = todas */

/* pontos de log: passar pelo bloco grava um registro (hora, tarefa, ate 4 variaveis), sem parar */
#define WEBDBG_MAX_LP    16   /* enderecos com ponto de log */
#define WEBDBG_LP_VARS   4    /* variaveis por ponto */
#define WEBDBG_LP_BYTES  32   /* bytes de variaveis por registro */
#ifndef WEBDBG_LOG_N
#define WEBDBG_LOG_N     128  /* registros guardados (circular) */
#endif
typedef struct {
    uint32_t site;
    uint8_t nv;
    uint32_t addr[WEBDBG_LP_VARS];
    uint8_t size[WEBDBG_LP_VARS];
} webdbg_lp_t;
typedef struct {
    uint32_t seq, site, task, tick;   /* task 0 = numa interrupcao */
    uint8_t len;
    uint8_t data[WEBDBG_LP_BYTES];
} webdbg_logrec_t;
int webdbg_lp_set(const webdbg_lp_t *lp, int n);
int webdbg_lp_count(void);
/* copia os registros de numero >= since (no maximo max); *next = proximo numero, *lost = perdidos */
int webdbg_log_copy(uint32_t since, webdbg_logrec_t *out, int max, uint32_t *next, uint32_t *lost);

/* caminho ate a falha: ultimos blocos de cada nucleo (endereco, tarefa, repeticoes seguidas) */
void webdbg_trail_boot(void);   /* no inicio: separa o caminho de antes do reset e comeca outro */

/* parar no inicio: a loopTask para no primeiro bloco do projeto (o comeco do setup()) */
void webdbg_boot_stop_arm(void);
/* configuracao guardada na NVS: 0 nao para, 1 sempre para, 2 para so no proximo boot */
int webdbg_bootstop_get(void);
esp_err_t webdbg_bootstop_set(int mode);
bool webdbg_bootstop_take(void);   /* no boot: deve parar? (consome o "so no proximo") */
bool webdbg_trail_on(void);
void webdbg_trail_enable(bool on);
/* last: o de antes do reset. Copia ate max entradas do nucleo, da mais antiga para a mais nova, em
 * trios (endereco, tarefa, repeticoes). Devolve quantas (-1 = nao ha). */
int webdbg_trail_get(bool last, int core, uint32_t *out, int max);

/* cobertura: quantas vezes cada bloco rodou desde que ligou (tabela alocada na 1a vez, nunca liberada) */
int webdbg_cov_set(bool on, int hint, bool reset);   /* devolve o tamanho da tabela (0 = sem memoria) */
bool webdbg_cov_on(void);
bool webdbg_cov_full(void);
/* copia pares (endereco, contagem) a partir da posicao from; devolve quantos; *next = -1 no fim */
int webdbg_cov_get(int from, uint32_t *pairs, int max, int *next);

/* ---- webdbg_wifi.cpp ------------------------------------------------------------------------------ */
/* modo: 0 AP proprio, 1 STA, 2 Wi-Fi do projeto (ver WEBDBG_WIFI_MODE) */
esp_err_t webdbg_wifi_start(int mode);
/* Espera ate wait_ms o projeto ligar o Wi-Fi; se ligou, espera a rede subir e devolve 2, senao 0. */
int webdbg_wifi_decide(uint32_t wait_ms);
int webdbg_wifi_mode(void);          /* modo em uso (-1 = ainda nao iniciado) */
/* Rede do projeto: guarda na NVS a configuracao em uso (AP ou STA), e sobe essa mesma rede antes do
 * setup() quando o projeto fica parado no inicio (devolve false se nao ha nada guardado). */
void webdbg_wifi_save_net(void);
bool webdbg_wifi_early(void);
uint16_t webdbg_port(void);          /* porta do servidor do depurador */
const char *webdbg_wifi_desc(void);
/* IP do ESP32 na rede em que a pagina e acessada (AP se houver, senao o da estacao) */
const char *webdbg_wifi_ip(void);

/* ---- webdbg_server.c ------------------------------------------------------------------------------ */
esp_err_t webdbg_server_start(void);

/* ---- webdbg.c ------------------------------------------------------------------------------------- */
/* Partida automatica (WEBDBG_AUTO): cria a tarefa que espera o Wi-Fi e sobe o depurador. */
void webdbg_autostart(void);

#ifdef __cplusplus
}
#endif
