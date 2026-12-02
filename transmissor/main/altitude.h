#pragma once

// ALTURA SOBRE O SOLO: fusao do barometro (BMP280) com a altitude do GPS.
//
// O solo (altura 0) e o lugar onde o transmissor foi LIGADO: ligue a placa no
// chao, no ponto de decolagem.
//
// Cada sensor cobre o defeito do outro:
//   - barometro: preciso e rapido (decimetros), mas DERIVA com temperatura e
//     clima (metros em alguns minutos);
//   - GPS: nao deriva, mas a altitude e ruidosa (varios metros).
//
// O calculo:
//   1. altura_baro = altitude barometrica relativa ao boot (ja e 0 no solo),
//      com uma suavizacao leve para tirar o ruido.
//   2. Nas primeiras leituras boas do GPS, mede a altitude do SOLO em relacao
//      ao nivel do mar: solo_gps = media(alt_gps - altura_baro).
//   3. Daí em diante, altura_gps = alt_gps - solo_gps. A diferenca
//      (altura_baro - altura_gps) passa por um filtro passa-baixa bem lento
//      (ALT_TAU_DERIVA_S): o ruido do GPS se cancela e sobra so a deriva do
//      barometro, que e descontada:
//          altura = altura_baro - deriva
//
// Sem barometro, usa so o GPS (altura_gps). Sem GPS, segue so com o
// barometro e a ultima deriva estimada.
//
// C puro, sem dependencia do ESP-IDF: pode ser compilado no PC para testar com logs.

#include <stdbool.h>

// Pontos de partida: ajustar com testes A CEU ABERTO (dentro de casa a altitude
// do GPS pode passear dezenas de metros).
#define ALT_TAU_BARO_S        0.5f    // suavizacao do barometro (s)
#define ALT_TAU_DERIVA_S      200.0f  // quao devagar o GPS corrige a deriva (s)
#define ALT_GPS_MIN_SATS      6       // leitura do GPS usada so com pelo menos isso de satelites
#define ALT_GPS_MAX_VDOP      3.0f    // e com VDOP ate isso (desconhecido = aceita)
#define ALT_GPS_MAX_ERRO_M    8.0f    // e com erro vertical (GST) ate isso (desconhecido = aceita)
#define ALT_REF_AMOSTRAS      150     // leituras boas do GPS para medir o solo (~30 s a 5 Hz).
                                      // Pode decolar antes: o barometro e descontado.
#define ALT_GPS_MAX_IDADE_S   2.0f    // sem barometro: altura do GPS vale por ate isso

typedef struct {
    // Barometro suavizado
    bool  baro_iniciado;
    float baro_f;          // m, relativo ao boot

    // Altitude do solo pelo GPS (nivel do mar)
    int   ref_n;
    double ref_soma;
    bool  ref_pronta;
    float solo_gps;        // m, nivel do mar

    // Deriva do barometro estimada pelo GPS
    float deriva;          // m

    float t_desde_gps;     // s desde a ultima leitura boa do GPS
    float altura_gps;      // m, ultima altura pelo GPS (so vale com ref_pronta)
} altitude_t;

void altitude_init(altitude_t *a);

// Chamar periodicamente (a cada envio LoRa).
//   dt        : segundos desde a chamada anterior
//   baro_ok   : h_baro valido
//   h_baro    : altitude barometrica relativa ao boot (m)
//   gps_novo  : chegou uma leitura nova e aprovada do GPS desde a chamada anterior
//   gps_alt   : altitude do GPS (m, nivel do mar), com sats, vdop e erro_alt
//               (desvio-padrao do erro vertical pela GST, m) dessa leitura.
//               vdop ou erro_alt < 0 = desconhecido
// Devolve a altura sobre o solo (m) e escreve em *valida se ela pode ser usada.
float altitude_atualizar(altitude_t *a, float dt,
                         bool baro_ok, float h_baro,
                         bool gps_novo, float gps_alt, int sats, float vdop, float erro_alt,
                         bool *valida);
