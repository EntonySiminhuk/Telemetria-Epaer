#pragma once

// Pacote BINARIO de telemetria enviado pelo LoRa (33 bytes, little-endian).
//
// ESTE ARQUIVO TEM QUE SER IDENTICO nos dois projetos (transmissor/main/pacote.h
// e receptor/main/pacote.h). Qualquer mudanca nos campos exige subir
// PACOTE_VERSAO e atualizar transmissor, receptor, READMEs e dashboard juntos.
//
// Os valores sao inteiros escalados (ex.: roll em centesimos de grau) para o
// pacote ocupar pouco tempo no ar. O receptor converte de volta para as
// unidades normais e imprime a mesma linha "TLM:..." de antes.

#include <stdint.h>

#define PACOTE_VERSAO  1

typedef struct __attribute__((packed)) {
    uint8_t  versao;         // PACOTE_VERSAO: o receptor descarta pacotes de outra versao
    uint16_t seq;            // contador, +1 por pacote (volta a 0 depois de 65535)
    uint32_t unix_s;         // hora GPS em segundos Unix (UTC). 0 = GPS sem hora
    int32_t  lat_e7;         // graus x 1e7 (sul negativo). 0 = sem posicao
    int32_t  lon_e7;         // graus x 1e7 (oeste negativo). 0 = sem posicao
    int16_t  alt_gps_dm;     // altitude GPS em decimetros (0 = sem posicao)
    int16_t  alt_bar_cm;     // altitude barometrica relativa ao ponto de partida, em cm
    int16_t  roll_cd;        // centesimos de grau
    int16_t  pitch_cd;       // centesimos de grau
    uint16_t rumo_cd;        // rumo magnetico, centesimos de grau, 0..35999
    uint16_t vel_cms;        // velocidade sobre o solo (GPS), cm/s
    uint16_t tensao_mv;      // tensao da bateria, mV (reservado: 0 ate ligar o sensor)
    int16_t  corrente_10ma;  // corrente da bateria, unidades de 10 mA (reservado)
    uint8_t  sats;           // satelites usados pelo GPS
    uint8_t  flags;          // PKT_F_*
} pacote_t;

_Static_assert(sizeof(pacote_t) == 33, "pacote_t deve ter 33 bytes");

// Bits de `flags`: dizem quais campos tem valor real (campo sem dado vai zerado)
#define PKT_F_POSICAO   (1 << 0)   // lat, lon e alt_gps aprovados pelo filtro do GPS
#define PKT_F_GPS_VIVO  (1 << 1)   // GPS mandando dados (unix_s e sats validos)
#define PKT_F_IMU       (1 << 2)   // roll e pitch validos
#define PKT_F_RUMO      (1 << 3)   // rumo magnetico valido
#define PKT_F_ALT_BAR   (1 << 4)   // altitude barometrica valida
#define PKT_F_VEL       (1 << 5)   // velocidade GPS valida
#define PKT_F_POTENCIA  (1 << 6)   // tensao e corrente validas (sensor ainda nao ligado)
