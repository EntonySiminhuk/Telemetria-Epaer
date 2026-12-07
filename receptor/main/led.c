#include "led.h"

#include <stdbool.h>
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nuvem.h"
#include "rede.h"

#define PASSO_MS 100   // resolucao do pisca

static void escrever(bool aceso)
{
    gpio_set_level(LED_PINO, aceso);
}

static void led_task(void *arg)
{
    (void)arg;
    unsigned passo = 0;
    while (1) {
        bool aceso;
        if (rede_em_config()) {
            aceso = (passo % 2) == 0;          // 5 Hz: configurando
        } else if (nuvem_conectada()) {
            aceso = true;                      // com rede
        } else {
            aceso = (passo % 10) < 5;          // 1 Hz: sem rede
        }
        escrever(aceso);
        passo++;
        vTaskDelay(pdMS_TO_TICKS(PASSO_MS));
    }
}

esp_err_t led_iniciar(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << LED_PINO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&cfg);
    if (err != ESP_OK) {
        return err;
    }
    escrever(false);
    if (xTaskCreate(led_task, "led_task", 2048, NULL, 2, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
