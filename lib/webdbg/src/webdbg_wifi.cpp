/*
 * webdbg_wifi.cpp: sobe o Wi-Fi pela biblioteca WiFi do Arduino (AP proprio, STA ou nada).
 */
#include <WiFi.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "webdbg_priv.h"

static const char *TAG = "webdbg";
static char s_desc[96] = "Wi-Fi ainda nao iniciado";

extern "C" const char *webdbg_wifi_desc(void)
{
#if WEBDBG_WIFI_MODE == 1
    if (WiFi.status() == WL_CONNECTED) {
        snprintf(s_desc, sizeof(s_desc), "STA %s, http://%s", WEBDBG_STA_SSID, WiFi.localIP().toString().c_str());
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
    snprintf(s_desc, sizeof(s_desc), "AP %s, http://%s", ssid, WiFi.softAPIP().toString().c_str());
    /* printf e nao ESP_LOGI: o Arduino esconde os logs de nivel info */
    printf("[webdbg] rede \"%s\" (senha \"%s\"): abra http://%s\n", ssid, pass ? pass : "",
           WiFi.softAPIP().toString().c_str());
#elif WEBDBG_WIFI_MODE == 1
    WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t) {
        printf("[webdbg] conectado: abra http://%s\n", WiFi.localIP().toString().c_str());
    }, ARDUINO_EVENT_WIFI_STA_GOT_IP);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WEBDBG_STA_SSID, WEBDBG_STA_PASS);
    printf("[webdbg] conectando em \"%s\"; o endereco aparece no monitor serial quando conectar\n", WEBDBG_STA_SSID);
#else
    snprintf(s_desc, sizeof(s_desc), "Wi-Fi controlado pela aplicacao");
#endif
    return ESP_OK;
}
