/* webdbg_config.h: opcoes do depurador. Para mudar, use build_flags no platformio.ini
 * (ex.: -DWEBDBG_AP_PASS=\"outrasenha\") em vez de editar este arquivo. */
#pragma once

/* Wi-Fi: 0 = ponto de acesso proprio (AP), 1 = conectar numa rede (STA), 2 = usar o Wi-Fi do projeto,
 * 3 = automatico: espera WEBDBG_AUTO_WAIT_MS; se o projeto ligar o Wi-Fi nesse tempo, usa o dele (modo 2),
 *     senao cria o AP proprio (modo 0). */
#ifndef WEBDBG_WIFI_MODE
#define WEBDBG_WIFI_MODE 3
#endif

/* Quanto o modo automatico espera o projeto ligar o Wi-Fi (o setup() costuma fazer isso logo no inicio) */
#ifndef WEBDBG_AUTO_WAIT_MS
#define WEBDBG_AUTO_WAIT_MS 5000
#endif

/* Nome do AP (o fim do MAC e acrescentado) e senha (8+ caracteres; vazio = rede aberta) */
#ifndef WEBDBG_AP_SSID
#define WEBDBG_AP_SSID "ESP-DEBUG"
#endif
#ifndef WEBDBG_AP_PASS
#define WEBDBG_AP_PASS "debug1234"
#endif

/* Rede para o modo STA */
#ifndef WEBDBG_STA_SSID
#define WEBDBG_STA_SSID ""
#endif
#ifndef WEBDBG_STA_PASS
#define WEBDBG_STA_PASS ""
#endif

/* Porta do servidor do depurador. 0 = automatica: 80 com o AP proprio, 8080 com o Wi-Fi do projeto
 * (a 80 costuma ser do servidor web do proprio projeto). */
#ifndef WEBDBG_PORT
#define WEBDBG_PORT 0
#endif

/* 1 = portal cativo: ao entrar na rede, o celular/PC abre a pagina sozinho (DNS responde tudo com o
 * IP do ESP32). Com o AP proprio, o depurador cuida de tudo; com o Wi-Fi do projeto, ele se pendura no
 * WebServer do projeto (automatico quando ligado pelo lib_deps, ou webdbg_captive_attach()). */
#ifndef WEBDBG_CAPTIVE
#define WEBDBG_CAPTIVE 1
#endif

/* 1 = a pagina pode alterar variaveis; 0 = so leitura */
#ifndef WEBDBG_ALLOW_WRITE
#define WEBDBG_ALLOW_WRITE 1
#endif

/* Amostras de PC guardadas por nucleo (uma por tick de 1 ms; 12 bytes de RAM cada) */
#ifndef WEBDBG_SAMPLES
#define WEBDBG_SAMPLES 512
#endif

/* Amostras guardadas na caixa-preta (memoria RTC, sobrevive ao reset), por nucleo */
#ifndef WEBDBG_BLACKBOX_SAMPLES
#define WEBDBG_BLACKBOX_SAMPLES 64
#endif

/* Nucleo do servidor web (o Arduino roda o loop() no nucleo 1) */
#ifndef WEBDBG_SERVER_CORE
#define WEBDBG_SERVER_CORE 0
#endif

/* Tarefas acompanhadas (lista da pagina e tabela de rastros) */
/* Caminho ate a falha: guarda os ultimos blocos executados de cada nucleo numa RAM que sobrevive ao
 * reset (nao a falta de energia). 0 desliga (o gancho de bloco fica mais leve). */
#ifndef WEBDBG_TRAIL
#define WEBDBG_TRAIL 1
#endif
#ifndef WEBDBG_TRAIL_N
#define WEBDBG_TRAIL_N 128   /* blocos por nucleo (potencia de 2) */
#endif

#ifndef WEBDBG_MAX_TASKS
#define WEBDBG_MAX_TASKS 32
#endif
