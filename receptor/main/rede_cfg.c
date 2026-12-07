#include "rede_cfg.h"

#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "REDE_CFG";

#define NVS_NAMESPACE  "wifi"
#define NVS_CHAVE      "redes"
#define FORMATO        1   // muda se rede_t mudar: o blob antigo e ignorado

typedef struct {
    uint8_t formato;
    uint8_t quantidade;
    rede_t  redes[REDE_MAX];
} blob_t;

static SemaphoreHandle_t trava;  // a pagina (httpd) grava e a task do Wi-Fi le

static void ler(blob_t *b)
{
    memset(b, 0, sizeof(*b));
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;  // nada salvo ainda
    }
    size_t tam = sizeof(*b);
    esp_err_t err = nvs_get_blob(h, NVS_CHAVE, b, &tam);
    nvs_close(h);
    if (err != ESP_OK || tam != sizeof(*b) || b->formato != FORMATO || b->quantidade > REDE_MAX) {
        memset(b, 0, sizeof(*b));
    }
}

static esp_err_t gravar(blob_t *b)
{
    b->formato = FORMATO;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(h, NVS_CHAVE, b, sizeof(*b));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t rede_cfg_iniciar(void)
{
    if (!trava) {
        trava = xSemaphoreCreateMutex();
    }
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS com formato antigo: apagando");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    return err;
}

int rede_cfg_listar(rede_t *redes)
{
    static blob_t b;  // static: ~1,2 KB fora da pilha (protegido pela trava)
    xSemaphoreTake(trava, portMAX_DELAY);
    ler(&b);
    memcpy(redes, b.redes, sizeof(rede_t) * REDE_MAX);
    int n = b.quantidade;
    xSemaphoreGive(trava);
    return n;
}

esp_err_t rede_cfg_salvar(const rede_t *rede)
{
    static blob_t b;
    if (rede->ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(trava, portMAX_DELAY);
    ler(&b);
    int i = 0;
    while (i < b.quantidade && strcmp(b.redes[i].ssid, rede->ssid) != 0) {
        i++;
    }
    esp_err_t err = ESP_OK;
    if (i == b.quantidade && b.quantidade >= REDE_MAX) {
        err = ESP_ERR_NO_MEM;
    } else {
        rede_t nova = *rede;
        if (i < b.quantidade && nova.senha[0] == '\0') {
            memcpy(nova.senha, b.redes[i].senha, sizeof(nova.senha));  // editar sem redigitar
        }
        b.redes[i] = nova;
        if (i == b.quantidade) {
            b.quantidade++;
        }
        err = gravar(&b);
    }
    xSemaphoreGive(trava);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Rede salva: %s (%s)", rede->ssid,
                 rede->tipo == REDE_ENTERPRISE ? "Enterprise" : "pessoal");
    }
    return err;
}

esp_err_t rede_cfg_remover(const char *ssid)
{
    static blob_t b;
    xSemaphoreTake(trava, portMAX_DELAY);
    ler(&b);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    for (int i = 0; i < b.quantidade; i++) {
        if (strcmp(b.redes[i].ssid, ssid) == 0) {
            memmove(&b.redes[i], &b.redes[i + 1], sizeof(rede_t) * (b.quantidade - i - 1));
            b.quantidade--;
            memset(&b.redes[b.quantidade], 0, sizeof(rede_t));
            err = gravar(&b);
            break;
        }
    }
    xSemaphoreGive(trava);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Rede removida: %s", ssid);
    }
    return err;
}
