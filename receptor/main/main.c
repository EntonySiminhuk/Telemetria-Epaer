#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <math.h>
#include <time.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "oled.h"
#include "lora.h"
#include "pacote.h"

static const char *TAG = "RX";

// Imprime um resumo da recepcao a cada N pacotes validos (120 x 220 ms = ~26 s)
#define RESUMO_A_CADA  120

// Tempo maximo de cada espera do lora_receive (so define a frequencia do laco)
#define RX_TIMEOUT_MS  1000

// 1 = alem da linha TLM, imprime cada pacote em formato legivel (Lat: ... | Roll: ...)
#define LOG_LEGIVEL    0

// Heltec WiFi LoRa 32 V3: Vext (GPIO36) alimenta o pino 3V3 "Vext" e o OLED.
// Nivel LOW = ligado.
#define VEXT_PIN    GPIO_NUM_36

// Fuso horario usado para mostrar a hora do GPS (Brasilia = UTC-3)
#define FUSO_HORARIO   (-3)

// ---------------------------------------------------------------------------
// PACOTE RECEBIDO: struct binaria pacote_t de 33 bytes, versao 2 (pacote.h,
// identico ao do transmissor). Aqui ele e convertido de volta para unidades normais.
//
// SAIDA PARA O DASHBOARD (serial, 115200): as linhas TLM e EXT mantem o MESMO
// formato da versao 1, para o dashboard continuar funcionando sem alteracao:
//
//   TLM:CONTADOR,DATA,LAT,LON,ALT,SATS - ROLL,PITCH,RUMO,ALT_BAR - RSSI,SNR
//   TLM:42,12/11/2026 20:55:58,-26.229174,-52.672226,0.0,9 - 1.4,6.6,285.0,25.30 - -48,12.5
//
//   ALT     -> sempre 0.0: a altitude GPS (nivel do mar) nao e mais enviada
//   ALT_BAR -> ALTURA SOBRE O SOLO (fusao barometro + GPS feita no transmissor)
//
//   EXT:CONTADOR,VEL_MS,TENSAO_V,CORRENTE_A,FLAGS
//   EXT:42,12.35,0.00,0.00,191
//
//   TENSAO_V e CORRENTE_A -> sempre 0.00: nao sao mais enviados
//
// A aceleracao vai em uma linha nova, que parsers antigos ignoram:
//
//   ACC:CONTADOR,AX_G,AY_G,AZ_G
//   ACC:42,0.012,-0.034,1.002
// ---------------------------------------------------------------------------
#define PACOTE_SEP        " - "
#define PACOTE_DATA_ZERO  "00/00/0000 00:00:00"   // GPS ainda sem hora
#define PACOTE_MAX        64                      // buffer de recepcao (o pacote tem 33 bytes)
#define SAIDA_PREFIXO     "TLM:"
#define SAIDA_EXT         "EXT:"
#define SAIDA_ACC         "ACC:"

typedef struct {
    unsigned contador;
    char     data[20];  // "DD/MM/AAAA HH:MM:SS", horario de Brasilia (zerada: GPS sem hora)
    double   lat, lon;  // graus (0 = GPS sem posicao)
    int      sats;
    float    vel;       // m/s sobre o solo (GPS)
    float    roll;      // graus
    float    pitch;     // graus
    float    rumo;      // graus, magnetico (0 = sem magnetometro ou GY-91 sem dados)
    float    alt;       // m, altura sobre o solo (0 = onde o transmissor ligou)
    float    ax, ay, az; // g, aceleracao nos eixos do GY-91
    unsigned flags;     // PKT_F_*
    bool     com_posicao;
    bool     com_hora;
} telemetria_t;

// Estatisticas de recepcao
typedef struct {
    unsigned recebidos;     // pacotes validos
    unsigned perdidos;      // saltos no contador
    unsigned corrompidos;   // erro de CRC ou de cabecalho
    int      rssi_min;
    int      rssi_max;
    long     rssi_soma;
    float    snr_soma;
} estat_t;

static estat_t total;   // desde o boot (perdidos aparece no display e no log)
static estat_t bloco;   // desde o ultimo resumo

static bool oled_ok;

// ---------------------------------------------------------------------------
// Interpretacao do pacote recebido
// ---------------------------------------------------------------------------

// Evita imprimir "-0.0" quando o valor arredonda para zero
static float sem_menos_zero(float v, float escala)
{
    return (roundf(v * escala) == 0.0f) ? 0.0f : v;
}

typedef enum {
    DEC_OK,
    DEC_TAMANHO,   // nao tem 33 bytes: nao e um pacote deste projeto
    DEC_VERSAO,    // versao diferente: transmissor e receptor com firmwares diferentes
} decodifica_t;

// Converte o pacote binario nas unidades normais
static decodifica_t telemetria_decodifica(const uint8_t *buf, int n, telemetria_t *t)
{
    if (n != (int)sizeof(pacote_t)) {
        return DEC_TAMANHO;
    }
    pacote_t p;
    memcpy(&p, buf, sizeof(p));   // memcpy: o buffer nao esta alinhado
    if (p.versao != PACOTE_VERSAO) {
        return DEC_VERSAO;
    }

    memset(t, 0, sizeof(*t));
    t->contador = p.seq;
    t->flags = p.flags;
    t->com_posicao = (p.flags & PKT_F_POSICAO) != 0;
    t->com_hora = (p.flags & PKT_F_GPS_VIVO) && p.unix_s != 0;

    if (t->com_hora) {
        time_t local = (time_t)p.unix_s + FUSO_HORARIO * 3600;
        struct tm tm;
        gmtime_r(&local, &tm);
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%02d/%02d/%04d %02d:%02d:%02d", tm.tm_mday, tm.tm_mon + 1,
                 tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec);
        memcpy(t->data, tmp, sizeof(t->data) - 1);
        t->data[sizeof(t->data) - 1] = '\0';
    } else {
        memcpy(t->data, PACOTE_DATA_ZERO, sizeof(t->data));
    }

    if (t->com_posicao) {
        t->lat = p.lat_e7 / 1e7;
        t->lon = p.lon_e7 / 1e7;
    }
    t->sats = (p.flags & PKT_F_GPS_VIVO) ? p.sats : 0;
    if (p.flags & PKT_F_VEL) {
        t->vel = p.vel_cms / 100.0f;
    }
    if (p.flags & PKT_F_IMU) {
        t->roll = p.roll_cd / 100.0f;
        t->pitch = p.pitch_cd / 100.0f;
    }
    if (p.flags & PKT_F_RUMO) {
        t->rumo = p.rumo_cd / 100.0f;
    }
    if (p.flags & PKT_F_ALT) {
        t->alt = p.alt_dm / 10.0f;
    }
    if (p.flags & PKT_F_ACEL) {
        t->ax = p.acel_x_mg / 1000.0f;
        t->ay = p.acel_y_mg / 1000.0f;
        t->az = p.acel_z_mg / 1000.0f;
    }
    return DEC_OK;
}

// ---------------------------------------------------------------------------
// Estatisticas
// ---------------------------------------------------------------------------

static void estat_add_pacote(estat_t *e, int rssi, float snr)
{
    if (e->recebidos == 0 || rssi < e->rssi_min) {
        e->rssi_min = rssi;
    }
    if (e->recebidos == 0 || rssi > e->rssi_max) {
        e->rssi_max = rssi;
    }
    e->rssi_soma += rssi;
    e->snr_soma += snr;
    e->recebidos++;
}

static void resumo_print(const estat_t *e)
{
    unsigned esperados = e->recebidos + e->perdidos;
    float perda = esperados ? 100.0f * e->perdidos / esperados : 0.0f;

    ESP_LOGI(TAG, "===== RESUMO: recebidos %u | perdidos %u (%.1f%%) | corrompidos %u | "
                  "RSSI min %d / med %.0f / max %d dBm | SNR med %.1f dB =====",
             e->recebidos, e->perdidos, perda, e->corrompidos,
             e->rssi_min, (float)e->rssi_soma / e->recebidos, e->rssi_max,
             e->snr_soma / e->recebidos);
}

// Compara o contador com o do pacote anterior e devolve quantos se perderam.
// O contador e uint16: a diferenca em aritmetica de 16 bits ja trata a volta
// de 65535 para 0. Um salto "para tras" (diferenca >= 32768) indica que o
// transmissor reiniciou: nao conta como perda.
static unsigned conta_perdidos(uint16_t contador)
{
    static bool primeiro = true;
    static uint16_t anterior;

    unsigned perdidos = 0;
    if (!primeiro) {
        uint16_t salto = (uint16_t)(contador - anterior - 1);
        if (salto < 0x8000) {
            perdidos = salto;
        } else {
            ESP_LOGW(TAG, "Contador voltou de #%u para #%u: transmissor reiniciado?",
                     anterior, contador);
        }
    }
    primeiro = false;
    anterior = contador;
    return perdidos;
}

// ---------------------------------------------------------------------------
// FORMATO DE SAIDA NO DISPLAY (21 colunas x 8 linhas) e log legivel
// ---------------------------------------------------------------------------
static void telemetria_print(const telemetria_t *t, int rssi, float snr)
{
    const bool com_posicao = t->com_posicao;
    const bool com_hora = t->com_hora;

    if (oled_ok) {
        oled_clear();
        oled_printf(0, 0, "RX #%u  Perd: %u", t->contador, total.perdidos);
        oled_hline(1);
        if (com_posicao) {
            oled_printf(0, 2, "Lat: %.6f", t->lat);
            oled_printf(0, 3, "Lon: %.6f", t->lon);
        } else {
            oled_text(0, 3, "TX sem posicao");
        }
        // 21 colunas no pior caso: "Alt:+1234.5 V:123.4"
        oled_printf(0, 4, "Alt:%+.1f V:%.1f", t->alt, t->vel);
        if (com_hora) {
            // "12/11/2026 20:55:58" -> "12/11 20:55:58"
            oled_printf(0, 5, "%.5s %.8s Sat:%d", t->data, t->data + 11, t->sats);
        } else {
            oled_printf(0, 5, "Sem hora       Sat:%d", t->sats);
        }
        // 21 colunas no pior caso: "R:-180 P:-90 Rumo:359"
        oled_printf(0, 6, "R:%+.0f P:%+.0f Rumo:%.0f", t->roll, t->pitch, t->rumo);
        oled_printf(0, 7, "RSSI:%d SNR:%.1f", rssi, snr);
        oled_update();
    }

#if LOG_LEGIVEL
    ESP_LOGI(TAG, "#%u | %s | %s | Sats: %d | Vel: %.2f m/s | Roll: %+.1f | Pitch: %+.1f | "
                  "Rumo: %.1f | Alt solo: %+.1f m | Acel: %.2f,%.2f,%.2f g | "
                  "RSSI: %d dBm | SNR: %.1f dB | Perdidos: %u",
             t->contador, com_hora ? t->data : "sem hora",
             com_posicao ? "com posicao" : "TX sem posicao", t->sats, t->vel,
             t->roll, t->pitch, t->rumo, t->alt, t->ax, t->ay, t->az,
             rssi, snr, total.perdidos);
#endif
}

// ---------------------------------------------------------------------------

static void vext_on(void)
{
    gpio_reset_pin(VEXT_PIN);
    gpio_set_direction(VEXT_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(VEXT_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
}

// RECEPTOR: fica em recepcao continua e processa cada pacote que chega
static void lora_rx_task(void *arg)
{
    // static: fora da pilha da task
    static uint8_t buf[PACOTE_MAX];

    esp_err_t err = lora_start_rx();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Falha ao iniciar a recepcao: %s", esp_err_to_name(err));
    }

    while (1) {
        int rssi;
        float snr;
        int n = lora_receive(buf, PACOTE_MAX, &rssi, &snr, RX_TIMEOUT_MS);

        if (n == 0) {
            continue;  // nada chegou ainda
        }
        if (n == -1) {
            total.corrompidos++;
            bloco.corrompidos++;
            ESP_LOGW(TAG, "Pacote corrompido (CRC/cabecalho) | total: %u", total.corrompidos);
            continue;
        }
        if (n < 0) {
            // Falha de SPI: espera e reconfigura a recepcao
            ESP_LOGE(TAG, "Falha de comunicacao com o radio, reiniciando a recepcao");
            vTaskDelay(pdMS_TO_TICKS(1000));
            lora_start_rx();
            continue;
        }
        telemetria_t t = {0};
        decodifica_t dec = (n > PACOTE_MAX) ? DEC_TAMANHO : telemetria_decodifica(buf, n, &t);
        if (dec == DEC_TAMANHO) {
            ESP_LOGW(TAG, "Pacote descartado: %d bytes (esperado %u) | RSSI: %d dBm",
                     n, (unsigned)sizeof(pacote_t), rssi);
            continue;
        }
        if (dec == DEC_VERSAO) {
            ESP_LOGW(TAG, "Pacote descartado: versao %u (esperada %u). Grave o mesmo firmware nas duas placas.",
                     buf[0], PACOTE_VERSAO);
            continue;
        }

        unsigned perdidos = conta_perdidos((uint16_t)t.contador);
        total.perdidos += perdidos;
        bloco.perdidos += perdidos;
        estat_add_pacote(&total, rssi, snr);
        estat_add_pacote(&bloco, rssi, snr);

        // Linhas para o dashboard: mesmo formato da versao 1.
        // ALT (GPS, nivel do mar) vai 0.0; ALT_BAR leva a altura sobre o solo.
        printf(SAIDA_PREFIXO "%u,%s,%.6f,%.6f,%.1f,%d" PACOTE_SEP "%.1f,%.1f,%.1f,%.2f" PACOTE_SEP "%d,%.1f\n",
               t.contador, t.data, t.lat, t.lon, 0.0, t.sats,
               sem_menos_zero(t.roll, 10.0f), sem_menos_zero(t.pitch, 10.0f), t.rumo,
               sem_menos_zero(t.alt, 100.0f), rssi, snr);
        // Tensao e corrente nao sao mais enviadas: 0.00 para manter o formato
        printf(SAIDA_EXT "%u,%.2f,%.2f,%.2f,%u\n", t.contador, t.vel, 0.0, 0.0, t.flags);
        // Aceleracao (linha nova)
        printf(SAIDA_ACC "%u,%.3f,%.3f,%.3f\n", t.contador,
               sem_menos_zero(t.ax, 1000.0f), sem_menos_zero(t.ay, 1000.0f), sem_menos_zero(t.az, 1000.0f));

        telemetria_print(&t, rssi, snr);

        if (bloco.recebidos >= RESUMO_A_CADA) {
            resumo_print(&bloco);
            memset(&bloco, 0, sizeof(bloco));
        }
    }
}

void app_main(void)
{
    vext_on();

    esp_err_t err = oled_init();
    oled_ok = (err == ESP_OK);
    if (oled_ok) {
        oled_text(0, 0, "Receptor LoRa");
        oled_text(0, 3, "Iniciando...");
        oled_update();
    } else {
        ESP_LOGE(TAG, "Falha ao iniciar o display: %s", esp_err_to_name(err));
    }

    err = lora_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Falha ao iniciar o radio: %s", esp_err_to_name(err));
        if (oled_ok) {
            oled_clear();
            oled_text(0, 0, "Receptor LoRa");
            oled_hline(1);
            oled_text(0, 3, "Falha no radio:");
            oled_text(0, 4, esp_err_to_name(err));
            oled_update();
        }
        return;
    }

    ESP_LOGI(TAG, "Receptor pronto: %.1f MHz, SF%d. Aguardando pacotes...",
             LORA_FREQ_HZ / 1e6, LORA_SF);
    if (oled_ok) {
        oled_clear();
        oled_text(0, 0, "Receptor LoRa");
        oled_hline(1);
        oled_printf(0, 3, "%.1f MHz  SF%d", LORA_FREQ_HZ / 1e6, LORA_SF);
        oled_text(0, 5, "Aguardando pacotes...");
        oled_update();
    }

    xTaskCreate(lora_rx_task, "lora_rx_task", 6144, NULL, 5, NULL);  // log com float
}
