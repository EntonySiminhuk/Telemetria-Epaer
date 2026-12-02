#include "altitude.h"

#include <string.h>

void altitude_init(altitude_t *a)
{
    memset(a, 0, sizeof(*a));
    a->t_desde_gps = 1e9f;   // ainda nenhuma leitura do GPS
}

// Peso de um filtro passa-baixa de primeira ordem para um passo dt
static float peso(float dt, float tau)
{
    return dt / (dt + tau);
}

float altitude_atualizar(altitude_t *a, float dt,
                         bool baro_ok, float h_baro,
                         bool gps_novo, float gps_alt, int sats, float vdop, float erro_alt,
                         bool *valida)
{
    if (dt < 0) {
        dt = 0;
    }

    // 1. Barometro suavizado
    if (baro_ok) {
        if (!a->baro_iniciado) {
            a->baro_f = h_baro;
            a->baro_iniciado = true;
        } else {
            a->baro_f += peso(dt, ALT_TAU_BARO_S) * (h_baro - a->baro_f);
        }
    }
    const bool tem_baro = baro_ok && a->baro_iniciado;

    // 2 e 3. GPS: mede o solo e depois corrige a deriva do barometro
    a->t_desde_gps += dt;
    const bool gps_bom = gps_novo && sats >= ALT_GPS_MIN_SATS &&
                         (vdop < 0 || vdop <= ALT_GPS_MAX_VDOP) &&
                         (erro_alt < 0 || erro_alt <= ALT_GPS_MAX_ERRO_M);
    if (gps_bom) {
        float dt_gps = a->t_desde_gps;
        if (dt_gps > 1.0f) {
            dt_gps = 1.0f;   // depois de um tempo sem GPS, nao da um salto grande
        }
        a->t_desde_gps = 0;

        // Altura barometrica ja corrigida, no instante desta leitura
        const float h_baro_corr = tem_baro ? a->baro_f - a->deriva : 0.0f;

        if (!a->ref_pronta) {
            // Altitude do solo = altitude GPS menos o quanto o barometro diz
            // que a placa esta acima do solo agora
            a->ref_soma += gps_alt - h_baro_corr;
            a->ref_n++;
            if (a->ref_n >= ALT_REF_AMOSTRAS) {
                a->solo_gps = (float)(a->ref_soma / a->ref_n);
                a->ref_pronta = true;
            }
        } else {
            a->altura_gps = gps_alt - a->solo_gps;
            if (tem_baro) {
                const float diferenca = a->baro_f - a->altura_gps;
                a->deriva += peso(dt_gps, ALT_TAU_DERIVA_S) * (diferenca - a->deriva);
            }
        }
    }

    // Resultado
    if (tem_baro) {
        *valida = true;
        return a->baro_f - a->deriva;
    }
    if (a->ref_pronta && a->t_desde_gps <= ALT_GPS_MAX_IDADE_S) {
        *valida = true;   // sem barometro: so o GPS
        return a->altura_gps;
    }
    *valida = false;
    return 0.0f;
}
