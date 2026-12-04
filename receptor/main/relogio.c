#include "relogio.h"

#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"

static const char *TAG = "RELOGIO";

// Qualquer hora antes disso e o relogio ainda zerado (1970) depois do boot
#define HORA_MINIMA_S  1735689600LL   // 2025-01-01 00:00:00 UTC

static volatile bool sntp_iniciado;
static volatile bool sntp_ok;
static volatile bool gps_ajustou;

static void ao_sincronizar(struct timeval *tv)
{
    if (!sntp_ok) {
        ESP_LOGI(TAG, "Hora sincronizada pela internet (SNTP): %lld", (long long)tv->tv_sec);
    }
    sntp_ok = true;
}

void relogio_iniciar_sntp(void)
{
    if (sntp_iniciado) {
        return;
    }
    sntp_iniciado = true;
    // Servidor brasileiro (NTP.br) e o pool mundial como reserva
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        2, ESP_SNTP_SERVER_LIST("a.st1.ntp.br", "pool.ntp.org"));
    cfg.sync_cb = ao_sincronizar;
    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Falha ao iniciar o SNTP: %s", esp_err_to_name(err));
        sntp_iniciado = false;
    }
}

void relogio_hora_gps(uint32_t unix_s)
{
    if (sntp_ok || unix_s < HORA_MINIMA_S) {
        return;
    }
    struct timeval agora;
    gettimeofday(&agora, NULL);
    if (llabs((long long)agora.tv_sec - (long long)unix_s) <= 2) {
        return;
    }
    // O pacote leva ~0,1 s entre o GPS e aqui: meio segundo e um bom chute
    struct timeval tv = {.tv_sec = unix_s, .tv_usec = 500000};
    settimeofday(&tv, NULL);
    if (!gps_ajustou) {
        ESP_LOGI(TAG, "Hora acertada pelo GPS do transmissor (sem SNTP ainda): %lu",
                 (unsigned long)unix_s);
    }
    gps_ajustou = true;
}

bool relogio_valido(void)
{
    return time(NULL) >= HORA_MINIMA_S;
}

bool relogio_sntp_ok(void)
{
    return sntp_ok;
}

int64_t relogio_agora_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

int64_t relogio_uptime_ms(void)
{
    return esp_timer_get_time() / 1000;
}
