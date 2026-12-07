#pragma once

// Envio da telemetria direto para o AWS IoT Core por MQTT (pelo Wi-Fi do rede.c).
//
// - Conexao TLS mutua na porta 443 com ALPN "x-amzn-mqtt-ca" (passa por redes que
//   bloqueiam a 8883, como as de universidade), com o certificado embutido no firmware
//   (main/CMakeLists.txt). Sem certificado na compilacao, o envio fica desligado.
// - Cada pacote vira uma mensagem JSON no topico epaer/telemetria, com os mesmos campos
//   da ponte da serial, publicada com QoS 1: so sai da fila quando a AWS confirma (PUBACK).
// - Os pacotes esperam na fila (fila.h): no cartao microSD, que guarda quedas longas e
//   sobrevive a desligar o receptor, ou so na RAM (~1 min) sem cartao.
// - Reenviar o mesmo pacote nao duplica nada: voo + ts e a chave no DynamoDB.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Endpoint, topico e client id. O client id precisa ser um dos que a policy do
// certificado permite (epaer-estacao-policy: client/epaer-estacao-solo). A ponte
// da serial usa o mesmo: NAO rode as duas ao mesmo tempo, senao a AWS derruba
// uma conexao a cada vez que a outra conecta.
#define NUVEM_HOST       "a3vobedqzw2mvb-ats.iot.us-east-2.amazonaws.com"
#define NUVEM_PORTA      443
#define NUVEM_TOPICO     "epaer/telemetria"
#define NUVEM_CLIENT_ID  "epaer-estacao-solo"

// Cria a tarefa de envio. Ela espera o Wi-Fi conectar, liga o SNTP e o MQTT.
// ESP_ERR_NOT_SUPPORTED: firmware compilado sem o certificado.
esp_err_t nuvem_iniciar(void);

// Coloca um pacote recebido (bytes do pacote_t, ja validado) na fila de envio.
// Chamado pela tarefa de recepcao; nao bloqueia.
void nuvem_publicar(const uint8_t *pacote, size_t n, int rssi, float snr, const char *voo);

// true quando os pacotes estao indo para a AWS: Wi-Fi conectado e MQTT conectado.
// Firmware sem certificado: basta o Wi-Fi conectado.
bool nuvem_conectada(void);

// Texto da linha de status do display (ate 21 colunas). Devolve false quando nao
// tem nada a dizer (sem certificado ou sem Wi-Fi): o display mostra o estado do Wi-Fi.
bool nuvem_linha_status(char *buf, size_t tam);
