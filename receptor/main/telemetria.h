#pragma once

// Conversao do pacote binario (pacote.h) para unidades normais e para o JSON
// publicado na AWS. Usado pela tarefa de recepcao (serial/display) e pelo envio
// para a nuvem (nuvem.c), para os dois mostrarem exatamente os mesmos valores.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pacote.h"

// Fuso horario usado para mostrar a hora do GPS (Brasilia = UTC-3)
#define FUSO_HORARIO      (-3)
#define PACOTE_DATA_ZERO  "00/00/0000 00:00:00"   // GPS ainda sem hora

typedef struct {
    unsigned contador;
    char     data[20];  // "DD/MM/AAAA HH:MM:SS", horario de Brasilia (zerada: GPS sem hora)
    uint32_t unix_s;    // hora do GPS em segundos Unix (UTC). 0 = sem hora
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

typedef enum {
    DEC_OK,
    DEC_TAMANHO,   // nao tem 33 bytes: nao e um pacote deste projeto
    DEC_VERSAO,    // versao diferente: transmissor e receptor com firmwares diferentes
} decodifica_t;

// Converte o pacote binario (n bytes em buf) nas unidades normais
decodifica_t telemetria_decodifica(const uint8_t *buf, int n, telemetria_t *t);

// Evita imprimir "-0.0" quando o valor arredonda para zero
float sem_menos_zero(float v, float escala);

// Monta o JSON publicado no topico epaer/telemetria, com os mesmos campos e a
// mesma precisao da ponte da serial (nuvem/ponte_serial.py):
//   {"voo":"...","seq":42,"data":"...","lat":...,"lon":...,"sats":9,"roll":1.4,
//    "pitch":6.6,"rumo":285.0,"alt_solo":25.30,"rssi":-48,"snr":12.5,"vel":12.35,
//    "flags":191,"ax":0.012,"ay":-0.034,"az":1.002,"ts":1764700000000}
// ts <= 0: o campo "ts" fica de fora (a regra do IoT Core usa a hora do servidor).
// Devolve o tamanho escrito, ou -1 se nao coube.
int telemetria_json(char *buf, size_t tam, const char *voo, const telemetria_t *t,
                    int rssi, float snr, int64_t ts_ms);
