#pragma once

// LED de rede (LED branco da propria Heltec V3, GPIO 35):
//   aceso fixo      -> com rede: Wi-Fi conectado e AWS conectada (os pacotes estao indo)
//   piscando (1 Hz) -> sem rede: os pacotes ficam guardados no cartao / RAM
//   pisca rapido    -> pagina de configuracao do Wi-Fi aberta (PRG 3 s)

#include "esp_err.h"

#define LED_PINO  35   // LED branco da Heltec V3

esp_err_t led_iniciar(void);
