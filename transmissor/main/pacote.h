#pragma once

// Pacote BINARIO de telemetria enviado pelo LoRa (33 bytes, little-endian).
//
// ESTE ARQUIVO TEM QUE SER IDENTICO nos dois projetos (transmissor/main/pacote.h
// e receptor/main/pacote.h). Qualquer mudanca nos campos exige subir
// PACOTE_VERSAO e atualizar transmissor, receptor e READMEs juntos.
//
// Os valores sao inteiros escalados (ex.: roll em centesimos de grau) para o
// pacote ocupar pouco tempo no ar. O receptor converte de volta para as
// unidades normais e imprime a linha "TLM:..." no formato que o dashboard le.
//
// Versao 2: os 10 dados usados em voo mais a aceleracao nos 3 eixos. Sairam a
// altitude GPS (nivel do mar), a altitude barometrica pura, a tensao e a
// corrente. A altitude agora e a ALTURA SOBRE O SOLO, da fusao barometro + GPS
// (transmissor/main/altitude.h).

#include <stdint.h>

#define PACOTE_VERSAO  2

typedef struct __attribute__((packed)) {
    uint8_t  versao;     // PACOTE_VERSAO: o receptor descarta pacotes de outra versao
    uint16_t seq;        // contador, +1 por pacote (volta a 0 depois de 65535)
    uint32_t unix_s;     // data e hora do GPS em segundos Unix (UTC). 0 = GPS sem hora
    int32_t  lat_e7;     // graus x 1e7 (sul negativo). 0 = sem posicao
    int32_t  lon_e7;     // graus x 1e7 (oeste negativo). 0 = sem posicao
    uint8_t  sats;       // satelites usados pelo GPS
    uint16_t vel_cms;    // velocidade sobre o solo (GPS), cm/s
    int16_t  roll_cd;    // centesimos de grau
    int16_t  pitch_cd;   // centesimos de grau
    uint16_t rumo_cd;    // rumo magnetico, centesimos de grau, 0..35999
    int16_t  alt_dm;     // altura sobre o solo (0 = onde o transmissor ligou), decimetros
    int16_t  acel_x_mg;  // aceleracao no eixo X do GY-91, mili-g (1000 = 1 g)
    int16_t  acel_y_mg;  // eixo Y, mili-g
    int16_t  acel_z_mg;  // eixo Z, mili-g (parado e nivelado: ~1000)
    uint8_t  flags;      // PKT_F_*
} pacote_t;

_Static_assert(sizeof(pacote_t) == 33, "pacote_t deve ter 33 bytes");

// Bits de `flags`: dizem quais campos tem valor real (campo sem dado vai zerado).
// As posicoes sao as mesmas da versao 1, que o dashboard ja usa.
#define PKT_F_POSICAO   (1 << 0)   // lat e lon aprovados pelo filtro do GPS
#define PKT_F_GPS_VIVO  (1 << 1)   // GPS mandando dados (unix_s e sats validos)
#define PKT_F_IMU       (1 << 2)   // roll e pitch validos
#define PKT_F_RUMO      (1 << 3)   // rumo magnetico valido
#define PKT_F_ALT       (1 << 4)   // altura sobre o solo valida
#define PKT_F_VEL       (1 << 5)   // velocidade GPS valida
// bit 6 era tensao/corrente na versao 1: fica sem uso (o dashboard ainda o le assim)
#define PKT_F_ACEL      (1 << 7)   // aceleracao X, Y, Z valida
