#include "telemetria.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

float sem_menos_zero(float v, float escala)
{
    return (roundf(v * escala) == 0.0f) ? 0.0f : v;
}

decodifica_t telemetria_decodifica(const uint8_t *buf, int n, telemetria_t *t)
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
        t->unix_s = p.unix_s;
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

int telemetria_json(char *buf, size_t tam, const char *voo, const telemetria_t *t,
                    int rssi, float snr, int64_t ts_ms)
{
    // O id do voo so tem letras, numeros, '-' e '_' (voo.c): nao precisa de escape
    int n = snprintf(buf, tam,
                     "{\"voo\":\"%s\",\"seq\":%u,\"data\":\"%s\",\"lat\":%.6f,\"lon\":%.6f,\"sats\":%d,"
                     "\"roll\":%.1f,\"pitch\":%.1f,\"rumo\":%.1f,\"alt_solo\":%.2f,"
                     "\"rssi\":%d,\"snr\":%.1f,\"vel\":%.2f,\"flags\":%u,"
                     "\"ax\":%.3f,\"ay\":%.3f,\"az\":%.3f",
                     voo, t->contador, t->data, t->lat, t->lon, t->sats,
                     sem_menos_zero(t->roll, 10.0f), sem_menos_zero(t->pitch, 10.0f), t->rumo,
                     sem_menos_zero(t->alt, 100.0f), rssi, snr, t->vel, t->flags,
                     sem_menos_zero(t->ax, 1000.0f), sem_menos_zero(t->ay, 1000.0f),
                     sem_menos_zero(t->az, 1000.0f));
    if (n < 0 || (size_t)n >= tam) {
        return -1;
    }
    int m = (ts_ms > 0) ? snprintf(buf + n, tam - n, ",\"ts\":%lld}", (long long)ts_ms)
                        : snprintf(buf + n, tam - n, "}");
    if (m < 0 || (size_t)(n + m) >= tam) {
        return -1;
    }
    return n + m;
}
