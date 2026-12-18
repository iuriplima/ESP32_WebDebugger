/*
 * webdbg_wifi.cpp: Wi-Fi pela biblioteca WiFi do Arduino (AP proprio, STA ou o do projeto) e portal
 * cativo (DNS que responde tudo com o IP do ESP32, para o celular/PC abrir a pagina sozinho).
 */
#include <DNSServer.h>
#include <WebServer.h>
#include <WiFi.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "webdbg_priv.h"

static char s_desc[96] = "Wi-Fi ainda nao iniciado";
static int s_mode = -1;
static uint16_t s_port;

extern "C" int webdbg_wifi_mode(void)
{
    return s_mode;
}

/* Antes de decidir, supoe o Wi-Fi do projeto (8080): o portal pendurado no WebServer do projeto pode
 * redirecionar antes de o depurador terminar de subir. */
extern "C" uint16_t webdbg_port(void)
{
    return s_port ? s_port : (WEBDBG_PORT ? WEBDBG_PORT : 8080);
}

/* ":8080" quando a porta nao e a 80 */
static const char *port_sfx(void)
{
    static char sfx[8];
    if (webdbg_port() == 80) {
        return "";
    }
    snprintf(sfx, sizeof(sfx), ":%u", webdbg_port());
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
    if (s_app_srv == &srv) {
        return;
    }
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

/* ---- rede do projeto guardada na NVS (para subir antes do setup() no "parar no inicio") ---- */
typedef struct {
    uint8_t kind;   /* 1 AP, 2 STA */
    uint8_t chan;
    char ssid[33];
    char pass[65];
} net_t;

extern "C" void webdbg_wifi_save_net(void)
{
    net_t n;
    memset(&n, 0, sizeof(n));
    wifi_config_t c;
    if ((WiFi.getMode() & WIFI_AP) && esp_wifi_get_config(WIFI_IF_AP, &c) == ESP_OK) {
        n.kind = 1;
        n.chan = c.ap.channel;
        memcpy(n.ssid, c.ap.ssid, sizeof(c.ap.ssid) < 32 ? sizeof(c.ap.ssid) : 32);
        memcpy(n.pass, c.ap.password, 64);
    } else if ((WiFi.getMode() & WIFI_STA) && esp_wifi_get_config(WIFI_IF_STA, &c) == ESP_OK) {
        n.kind = 2;
        memcpy(n.ssid, c.sta.ssid, 32);
        memcpy(n.pass, c.sta.password, 64);
    } else {
        return;
    }
    nvs_handle_t h;
    if (nvs_open("webdbg", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    net_t old;
    size_t len = sizeof(old);
    if (nvs_get_blob(h, "net", &old, &len) != ESP_OK || len != sizeof(old) || memcmp(&old, &n, sizeof(n))) {
        nvs_set_blob(h, "net", &n, sizeof(n));   /* so grava se mudou (poupa a flash) */
        nvs_commit(h);
    }
    nvs_close(h);
}

extern "C" bool webdbg_wifi_early(void)
{
    net_t n;
    size_t len = sizeof(n);
    nvs_handle_t h;
    if (nvs_open("webdbg", NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_get_blob(h, "net", &n, &len) == ESP_OK && len == sizeof(n) && n.ssid[0];
    nvs_close(h);
    if (!ok) {
        return false;
    }
    n.ssid[32] = 0;
    n.pass[64] = 0;
    if (n.kind == 1) {
        WiFi.mode(WIFI_AP);
        if (!WiFi.softAP(n.ssid, n.pass[0] ? n.pass : NULL, n.chan ? n.chan : 1)) {
            return false;
        }
#if WEBDBG_CAPTIVE
        captive_dns_start();
#endif
        printf("[webdbg] parado no inicio: subi a rede do projeto \"%s\"\n", n.ssid);
    } else {
        WiFi.mode(WIFI_STA);
        WiFi.begin(n.ssid, n.pass);
        for (int i = 0; i < 100 && WiFi.status() != WL_CONNECTED; i++) {
            delay(100);
        }
        printf("[webdbg] parado no inicio: conectando em \"%s\"\n", n.ssid);
    }
    return true;
}

/* ---- Wi-Fi ---------------------------------------------------------------------------------------- */
extern "C" int webdbg_wifi_decide(uint32_t wait_ms)
{
    uint32_t t0 = millis();
    do {
        if (WiFi.getMode() != WIFI_OFF) {
            /* o projeto ligou o Wi-Fi: espera o AP ou a conexao subirem (ate 10 s) */
            uint32_t t1 = millis();
            while (millis() - t1 < 10000) {
                if (((WiFi.getMode() & WIFI_AP) && WiFi.softAPIP()[0]) || WiFi.status() == WL_CONNECTED) {
                    break;
                }
                delay(100);
            }
            return 2;
        }
        if (wait_ms) {
            delay(100);
        }
    } while (millis() - t0 < wait_ms);
    return 0;
}

extern "C" const char *webdbg_wifi_desc(void)
{
    if (s_mode == 1) {
        if (WiFi.status() == WL_CONNECTED) {
            snprintf(s_desc, sizeof(s_desc), "STA %s, http://%s%s", WEBDBG_STA_SSID, WiFi.localIP().toString().c_str(),
                     port_sfx());
        } else {
            snprintf(s_desc, sizeof(s_desc), "STA %s: conectando", WEBDBG_STA_SSID);
        }
    }
    return s_desc;
}

extern "C" esp_err_t webdbg_wifi_start(int mode)
{
    s_mode = mode;
    s_port = WEBDBG_PORT ? WEBDBG_PORT : (mode == 2 ? 8080 : 80);

    if (mode == 0) {
        uint8_t mac[6] = {0};
        WiFi.mode(WIFI_AP);
        WiFi.softAPmacAddress(mac);
        char ssid[33];
        snprintf(ssid, sizeof(ssid), "%s-%02X%02X", WEBDBG_AP_SSID, mac[4], mac[5]);
        const char *pass = WEBDBG_AP_PASS;
        if (strlen(pass) < 8) {
            printf("[webdbg] senha do AP com menos de 8 caracteres: rede ABERTA\n");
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
    } else if (mode == 1) {
        WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t) {
            printf("[webdbg] conectado: abra http://%s%s\n", WiFi.localIP().toString().c_str(), port_sfx());
        }, ARDUINO_EVENT_WIFI_STA_GOT_IP);
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        WiFi.begin(WEBDBG_STA_SSID, WEBDBG_STA_PASS);
        snprintf(s_desc, sizeof(s_desc), "STA %s: conectando", WEBDBG_STA_SSID);
        printf("[webdbg] conectando em \"%s\"; o endereco aparece aqui quando conectar\n", WEBDBG_STA_SSID);
    } else {
        /* o Wi-Fi e do projeto: o depurador so precisa da pilha de rede ja iniciada */
        snprintf(s_desc, sizeof(s_desc), "Wi-Fi do projeto, http://%s%s", webdbg_wifi_ip(), port_sfx());
        printf("[webdbg] usando o Wi-Fi do projeto: abra http://%s%s\n", webdbg_wifi_ip(), port_sfx());
    }
    return ESP_OK;
}
