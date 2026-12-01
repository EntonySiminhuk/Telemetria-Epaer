#pragma once

// Formato do LOG EM FLASH (particao "flog"). Sem dependencia do ESP-IDF.
//
// O log guarda o que o LoRa NAO consegue levar (o LoRa manda 2 pacotes/s):
//   - IMU a 100 Hz (aceleracao, giroscopio, magnetometro e atitude)
//   - barometro a 25 Hz
//   - TODAS as epocas do GPS (5 Hz), inclusive as rejeitadas pelo filtro
//   - o numero de cada pacote LoRa enviado (para casar com o log do receptor)
//
// E um fluxo de registros, um apos o outro, sem cabecalho de arquivo. Cada
// registro comeca com 1 byte de TAG que define o tipo e o tamanho. A tag 0xFF
// nunca e usada: e o valor da flash apagada.
//
// Cada ligacao (sessao) comeca no inicio de um setor de 4 KB, com um registro
// FLOG_TAG_SESSAO. Entre uma sessao e a proxima sobra, no maximo, 1 setor
// de bytes 0xFF. Todos os numeros sao little-endian.
//
// ferramentas/decodifica_log.py le este formato: mantenha os dois iguais e
// suba FLOG_FORMATO_VERSAO se mudar qualquer campo.

#include <stdint.h>

#define FLOG_FORMATO_VERSAO  1

#define FLOG_TAG_IMU     0x01   // 100 Hz
#define FLOG_TAG_BARO    0x02   // 25 Hz
#define FLOG_TAG_GPS     0x03   // 5 Hz
#define FLOG_TAG_TX      0x04   // 2 Hz (1 por pacote LoRa enviado)
#define FLOG_TAG_SESSAO  0x10   // 1 por ligacao

// t_ms = milissegundos desde que a placa ligou (mesma base em todos os registros)

#define FLOG_IMU_F_MAG   (1 << 0)   // magnetometro valido (rumo e mx,my,mz)

typedef struct __attribute__((packed)) {
    uint8_t  tag;
    uint32_t t_ms;
    int16_t  ax_mg, ay_mg, az_mg;           // milesimos de g
    int16_t  gx_dps10, gy_dps10, gz_dps10;  // decimos de grau/s (ja sem o offset)
    int16_t  mx_ut10, my_ut10, mz_ut10;     // decimos de microtesla
    int16_t  roll_cd, pitch_cd;             // centesimos de grau (filtro complementar)
    uint16_t rumo_cd;                       // rumo magnetico, centesimos de grau
    uint8_t  flags;
} flog_imu_t;

#define FLOG_BARO_F_ALT_REL  (1 << 0)   // alt_rel_cm valida

typedef struct __attribute__((packed)) {
    uint8_t  tag;
    uint32_t t_ms;
    uint32_t pressao_pa;
    int16_t  temp_c100;      // centesimos de grau C
    int16_t  alt_rel_cm;     // altitude relativa ao ponto de partida
    uint8_t  flags;
} flog_baro_t;

#define FLOG_GPS_F_RMC_ATIVO  (1 << 0)   // o GPS diz que a posicao e valida (RMC 'A')
#define FLOG_DESCONHECIDO16   0xFFFF     // campo uint16 nao recebido
#define FLOG_DESCONHECIDO8    0xFF       // campo uint8 nao recebido

typedef struct __attribute__((packed)) {
    uint8_t  tag;
    uint32_t t_ms;           // instante em que a epoca foi publicada
    uint32_t unix_s;         // hora GPS (UTC), segundos; 0 = sem hora
    uint16_t ms_gps;         // fracao de segundo da hora GPS, em ms
    int32_t  lat_e7;         // graus x 1e7
    int32_t  lon_e7;
    int16_t  alt_dm;         // decimetros
    uint16_t vel_cms;        // cm/s, 0xFFFF = nao recebido
    uint16_t curso_cd;       // centesimos de grau, 0xFFFF = nao recebido
    uint8_t  hdop_dc;        // hdop x 10, 0xFF = nao recebido
    uint8_t  sats;
    uint8_t  fix;            // 1 = sem fix, 2 = 2D, 3 = 3D, 0 = nao recebido
    uint8_t  qualidade;      // GGA: 0 sem fix, 1 GPS, 2 DGPS
    uint8_t  motivo;         // gps_motivo_t: 0 = aprovada pelo filtro; outro = motivo da rejeicao
    uint16_t erro_h_dm;      // erro horizontal estimado (GST), decimetros, 0xFFFF = desconhecido
    uint8_t  flags;
} flog_gps_t;

typedef struct __attribute__((packed)) {
    uint8_t  tag;
    uint32_t t_ms;
    uint16_t seq;            // contador do pacote LoRa (o mesmo do receptor)
} flog_tx_t;

typedef struct __attribute__((packed)) {
    uint8_t  tag;
    uint32_t t_ms;           // instante em que o log comecou
    uint8_t  versao;         // FLOG_FORMATO_VERSAO
    uint8_t  motivo_reset;   // esp_reset_reason(): 1 ligou, 9 brownout (queda de tensao)...
    uint8_t  imu_hz;
} flog_sessao_t;

_Static_assert(sizeof(flog_imu_t) == 30, "flog_imu_t");
_Static_assert(sizeof(flog_baro_t) == 14, "flog_baro_t");
_Static_assert(sizeof(flog_gps_t) == 33, "flog_gps_t");
_Static_assert(sizeof(flog_tx_t) == 7, "flog_tx_t");
_Static_assert(sizeof(flog_sessao_t) == 8, "flog_sessao_t");

// Tamanho do registro com essa tag, ou 0 se a tag e desconhecida
static inline unsigned flog_tam(uint8_t tag)
{
    switch (tag) {
    case FLOG_TAG_IMU:    return sizeof(flog_imu_t);
    case FLOG_TAG_BARO:   return sizeof(flog_baro_t);
    case FLOG_TAG_GPS:    return sizeof(flog_gps_t);
    case FLOG_TAG_TX:     return sizeof(flog_tx_t);
    case FLOG_TAG_SESSAO: return sizeof(flog_sessao_t);
    default:              return 0;
    }
}
