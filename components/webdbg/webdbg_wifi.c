/*
 * webdbg_wifi.c: sobe o Wi-Fi conforme o menuconfig (AP proprio, STA ou nada).
 */
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "webdbg_priv.h"

static const char *TAG = "webdbg";
static char s_desc[96] = "Wi-Fi ainda nao iniciado";

const char *webdbg_wifi_desc(void)
{
    return s_desc;
}

#if CONFIG_WEBDBG_WIFI_NONE

esp_err_t webdbg_wifi_start(void)
{
    snprintf(s_desc, sizeof(s_desc), "Wi-Fi controlado pela aplicacao");
    return ESP_OK;
}

#else

static esp_err_t ignore_invalid_state(esp_err_t err)
{
    return err == ESP_ERR_INVALID_STATE ? ESP_OK : err;   /* ja iniciado pela aplicacao */
}

#if CONFIG_WEBDBG_WIFI_STA
static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        snprintf(s_desc, sizeof(s_desc), "STA %s: reconectando", CONFIG_WEBDBG_STA_SSID);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        snprintf(s_desc, sizeof(s_desc), "STA %s, http://" IPSTR, CONFIG_WEBDBG_STA_SSID, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "depurador em http://" IPSTR, IP2STR(&e->ip_info.ip));
    }
}
#endif

esp_err_t webdbg_wifi_start(void)
{
    esp_err_t err = ignore_invalid_state(esp_netif_init());
    if (err == ESP_OK) {
        err = ignore_invalid_state(esp_event_loop_create_default());
    }
    if (err != ESP_OK) {
        return err;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    wifi_config_t wc = {0};

#if CONFIG_WEBDBG_WIFI_AP
    esp_netif_create_default_wifi_ap();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    int n = snprintf((char *)wc.ap.ssid, sizeof(wc.ap.ssid), "%s-%02X%02X", CONFIG_WEBDBG_AP_SSID, mac[4], mac[5]);
    wc.ap.ssid_len = n < (int)sizeof(wc.ap.ssid) ? n : sizeof(wc.ap.ssid);
    strlcpy((char *)wc.ap.password, CONFIG_WEBDBG_AP_PASS, sizeof(wc.ap.password));
    wc.ap.channel = 1;
    wc.ap.max_connection = 4;
    if (strlen(CONFIG_WEBDBG_AP_PASS) >= 8) {
        wc.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        wc.ap.authmode = WIFI_AUTH_OPEN;
        ESP_LOGW(TAG, "senha do AP com menos de 8 caracteres: rede ABERTA");
    }
    err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_AP, &wc);
    }
    if (err == ESP_OK) {
        err = esp_wifi_start();
    }
    if (err == ESP_OK) {
        snprintf(s_desc, sizeof(s_desc), "AP %s, http://192.168.4.1", (const char *)wc.ap.ssid);
        ESP_LOGI(TAG, "rede \"%s\" (senha \"%s\"): abra http://192.168.4.1", (const char *)wc.ap.ssid,
                 CONFIG_WEBDBG_AP_PASS);
    }
#else /* STA */
    esp_netif_create_default_wifi_sta();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    strlcpy((char *)wc.sta.ssid, CONFIG_WEBDBG_STA_SSID, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, CONFIG_WEBDBG_STA_PASS, sizeof(wc.sta.password));
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    }
    if (err == ESP_OK) {
        err = esp_wifi_start();
    }
    snprintf(s_desc, sizeof(s_desc), "STA %s: conectando", CONFIG_WEBDBG_STA_SSID);
#endif
    return err;
}

#endif /* CONFIG_WEBDBG_WIFI_NONE */
