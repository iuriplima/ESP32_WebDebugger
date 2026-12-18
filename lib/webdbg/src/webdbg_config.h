/* webdbg_config.h: opcoes do depurador. Para mudar, use build_flags no platformio.ini
 * (ex.: -DWEBDBG_AP_PASS=\"outrasenha\") em vez de editar este arquivo. */
#pragma once

/* Wi-Fi: 0 = ponto de acesso proprio (AP), 1 = conectar numa rede (STA), 2 = nao mexer no Wi-Fi */
#ifndef WEBDBG_WIFI_MODE
#define WEBDBG_WIFI_MODE 0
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

/* Porta do servidor do depurador (troque se o projeto ja tem servidor web na 80) */
#ifndef WEBDBG_PORT
#define WEBDBG_PORT 80
#endif

/* 1 = portal cativo: ao entrar na rede, o celular/PC abre a pagina sozinho (DNS responde tudo com o
 * IP do ESP32). Vale no modo AP; com WEBDBG_WIFI_MODE=2 use webdbg_captive_attach() no WebServer
 * da aplicacao. */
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
#ifndef WEBDBG_MAX_TASKS
#define WEBDBG_MAX_TASKS 32
#endif
