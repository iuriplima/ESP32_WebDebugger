/*
 * webdbg_wifi.cpp: sobe o Wi-Fi pela biblioteca WiFi do Arduino (AP proprio, STA ou nada) e o portal
 * cativo (DNS que responde tudo com o IP do ESP32, para o celular/PC abrir a pagina sozinho).
 */
#include <DNSServer.h>
#include <WebServer.h>
#include <WiFi.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "webdbg_priv.h"

#if WEBDBG_WIFI_MODE == 0
static const char *TAG = "webdbg";   /* so o modo AP usa */
#endif
static char s_desc[96] = "Wi-Fi ainda nao iniciado";

/* ":8080" quando a porta nao e a 80 */
static const char *port_sfx(void)
{
    static char sfx[8];
    if (WEBDBG_PORT == 80) {
        return "";
    }
    snprintf(sfx, sizeof(sfx), ":%d", WEBDBG_PORT);
    return sfx;
}

extern "C" const char *webdbg_wifi_ip(void)
{
    static char ip[16];
    IPAddress a = (WiFi.getMode() & WIFI_AP) ? WiFi.softAPIP() : WiFi.localIP();
    snprintf(ip, sizeof(ip), "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
    return ip;
}

/* ---- portal cativo ------------------------------------------------------------------------------ */
static DNSServer s_dns;
static bool s_dns_on;

static void dns_task(void *arg)
{
    for (;;) {
        s_dns.processNextRequest();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* DNS na porta 53 respondendo qualquer nome com o IP do AP: o teste de conexao do sistema cai no ESP32 */
static void captive_dns_start(void)
{
    if (s_dns_on || !(WiFi.getMode() & WIFI_AP)) {
        return;
    }
    s_dns.setErrorReplyCode(DNSReplyCode::NoError);
    if (s_dns.start(53, "*", WiFi.softAPIP())) {
        s_dns_on = true;
        xTaskCreatePinnedToCore(dns_task, "webdbg_dns", 3072, NULL, 1, NULL,
                                WEBDBG_CORES > 1 ? WEBDBG_SERVER_CORE : 0);
    }
}

/* Rotas que Android, iOS/macOS, Windows, Firefox e Kindle consultam para saber se ha internet. */
static const char *const CAPTIVE_PATHS[] = {
    "/generate_204", "/gen_204", "/hotspot-detect.html", "/library/test/success.html", "/connecttest.txt",
    "/ncsi.txt", "/redirect", "/success.txt", "/canonical.html", "/kindle-wifi/wifistub.html", "/fwlink",
};
static WebServer *s_app_srv;

void webdbg_captive_attach(WebServer &srv)
{
#if WEBDBG_CAPTIVE
    s_app_srv = &srv;
    for (const char *path : CAPTIVE_PATHS) {
        srv.on(path, HTTP_ANY, []() {
            char url[48];
            snprintf(url, sizeof(url), "http://%s%s/", webdbg_wifi_ip(), port_sfx());
            s_app_srv->sendHeader("Location", url, true);
            s_app_srv->send(302, "text/plain", "");
        });
    }
    captive_dns_start();
#else
    (void)srv;
#endif
}

/* ---- Wi-Fi ---------------------------------------------------------------------------------------- */
extern "C" const char *webdbg_wifi_desc(void)
{
#if WEBDBG_WIFI_MODE == 1
    if (WiFi.status() == WL_CONNECTED) {
        snprintf(s_desc, sizeof(s_desc), "STA %s, http://%s%s", WEBDBG_STA_SSID, WiFi.localIP().toString().c_str(),
                 port_sfx());
    } else {
        snprintf(s_desc, sizeof(s_desc), "STA %s: conectando", WEBDBG_STA_SSID);
    }
#endif
    return s_desc;
}

extern "C" esp_err_t webdbg_wifi_start(void)
{
#if WEBDBG_WIFI_MODE == 0
    uint8_t mac[6] = {0};
    WiFi.mode(WIFI_AP);
    WiFi.softAPmacAddress(mac);
    char ssid[33];
    snprintf(ssid, sizeof(ssid), "%s-%02X%02X", WEBDBG_AP_SSID, mac[4], mac[5]);
    const char *pass = WEBDBG_AP_PASS;
    if (strlen(pass) < 8) {
        ESP_LOGW(TAG, "senha do AP com menos de 8 caracteres: rede ABERTA");
        pass = NULL;
    }
    if (!WiFi.softAP(ssid, pass, 1, 0, 4)) {
        return ESP_FAIL;
    }
#if WEBDBG_CAPTIVE
    captive_dns_start();   /* a parte HTTP do portal fica no webdbg_server.c (redireciona o que nao existe) */
#endif
    snprintf(s_desc, sizeof(s_desc), "AP %s, http://%s%s", ssid, WiFi.softAPIP().toString().c_str(), port_sfx());
    /* printf e nao ESP_LOGI: o Arduino esconde os logs de nivel info */
    printf("[webdbg] rede \"%s\" (senha \"%s\"): abra http://%s%s\n", ssid, pass ? pass : "",
           WiFi.softAPIP().toString().c_str(), port_sfx());
#elif WEBDBG_WIFI_MODE == 1
    WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t) {
        printf("[webdbg] conectado: abra http://%s%s\n", WiFi.localIP().toString().c_str(), port_sfx());
    }, ARDUINO_EVENT_WIFI_STA_GOT_IP);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WEBDBG_STA_SSID, WEBDBG_STA_PASS);
    printf("[webdbg] conectando em \"%s\"; o endereco aparece no monitor serial quando conectar\n", WEBDBG_STA_SSID);
#else
    /* o Wi-Fi e da aplicacao: o depurador so precisa da pilha de rede ja iniciada */
    snprintf(s_desc, sizeof(s_desc), "Wi-Fi da aplicacao, porta %d", WEBDBG_PORT);
    printf("[webdbg] usando o Wi-Fi da aplicacao: abra http://%s%s\n", webdbg_wifi_ip(), port_sfx());
#endif
    return ESP_OK;
}
