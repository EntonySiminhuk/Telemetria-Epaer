#include <string.h>
#include <math.h>
#include "flog.h"
#include "flog_formato.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "FLOG";

#define SETOR  4096u

static const esp_partition_t *part;
static uint32_t wr_off;                 // proximo byte a gravar na particao
static volatile bool ativo;
static volatile bool cheio;
static volatile uint32_t descartados;   // registros que nao couberam no buffer

// Buffer circular na RAM. O lock e curto (copia de ate ~2 KB), entao pode ser
// usado por varias tasks sem atrasar a IMU.
static uint8_t ring[FLOG_RING_BYTES];
static size_t r_ini, r_cnt;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

static uint8_t stage[FLOG_STAGE_BYTES];   // so a flog_task usa
static uint8_t setor_buf[SETOR];          // so o flog_iniciar usa

// ---------------------------------------------------------------------------
// Conversoes para inteiro escalado (arredonda e satura)
// ---------------------------------------------------------------------------
static int16_t i16(float v)
{
    v = roundf(v);
    return (v > 32767.0f) ? 32767 : (v < -32768.0f) ? -32768 : (int16_t)v;
}

static uint16_t u16(float v)
{
    v = roundf(v);
    return (v < 0.0f) ? 0 : (v > 65534.0f) ? 65534 : (uint16_t)v;   // 65535 = "desconhecido"
}

static uint32_t agora_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

// ---------------------------------------------------------------------------
// Buffer: entrada (tasks dos sensores) e saida (flog_task)
// ---------------------------------------------------------------------------
static void push(const void *rec, size_t n)
{
    bool coube = false;
    taskENTER_CRITICAL(&lock);
    if (FLOG_RING_BYTES - r_cnt >= n) {
        const size_t fim = (r_ini + r_cnt) % FLOG_RING_BYTES;
        const size_t a = (n < FLOG_RING_BYTES - fim) ? n : FLOG_RING_BYTES - fim;
        memcpy(&ring[fim], rec, a);
        memcpy(&ring[0], (const uint8_t *)rec + a, n - a);
        r_cnt += n;
        coube = true;
    }
    taskEXIT_CRITICAL(&lock);
    if (!coube) {
        descartados++;
    }
}

// Tira do buffer ate FLOG_STAGE_BYTES, SO registros inteiros, e grava na flash.
// Retorna quantos bytes gravou.
static size_t drena(void)
{
    size_t n = 0;
    bool corrompido = false;

    taskENTER_CRITICAL(&lock);
    while (r_cnt > 0) {
        const size_t len = flog_tam(ring[r_ini]);
        if (len == 0) {            // nao deveria acontecer: descarta o buffer
            r_ini = 0;
            r_cnt = 0;
            corrompido = true;
            break;
        }
        if (r_cnt < len || n + len > sizeof(stage)) {
            break;
        }
        for (size_t i = 0; i < len; i++) {
            stage[n + i] = ring[(r_ini + i) % FLOG_RING_BYTES];
        }
        r_ini = (r_ini + len) % FLOG_RING_BYTES;
        r_cnt -= len;
        n += len;
    }
    taskEXIT_CRITICAL(&lock);

    if (corrompido) {
        ESP_LOGE(TAG, "Buffer com tag invalida: descartado");
    }
    if (n == 0) {
        return 0;
    }
    if (wr_off + n > part->size) {
        ativo = false;
        cheio = true;
        ESP_LOGW(TAG, "Particao do log CHEIA: parando de gravar");
        return 0;
    }
    esp_err_t err = esp_partition_write(part, wr_off, stage, n);
    if (err != ESP_OK) {
        ativo = false;
        ESP_LOGE(TAG, "Falha ao gravar na flash (%s): log desligado", esp_err_to_name(err));
        return 0;
    }
    wr_off += (uint32_t)n;
    return n;
}

static void flog_task(void *arg)
{
    (void)arg;
    uint32_t ultimo_aviso = agora_ms();
    uint32_t desc_aviso = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(FLOG_FLUSH_MS));
        while (drena() == sizeof(stage)) {
            // ainda ha mais no buffer
        }

        const uint32_t t = agora_ms();
        if (t - ultimo_aviso >= 10000) {
            ultimo_aviso = t;
            ESP_LOGI(TAG, "%lu KB gravados (%d%% da particao)%s",
                     (unsigned long)(wr_off / 1024), flog_percentual(), cheio ? " CHEIA" : "");
            if (descartados != desc_aviso) {
                ESP_LOGW(TAG, "%lu registros descartados (buffer cheio)",
                         (unsigned long)descartados);
                desc_aviso = descartados;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Inicio
// ---------------------------------------------------------------------------
static bool setor_vazio(const uint8_t *b)
{
    for (size_t i = 0; i < SETOR; i++) {
        if (b[i] != 0xFF) {
            return false;
        }
    }
    return true;
}

// Apaga a particao inteira em blocos de 64 KB (cede a CPU entre eles)
static esp_err_t apagar_tudo(void)
{
    ESP_LOGW(TAG, "Apagando a particao do log (%lu KB)... aguarde",
             (unsigned long)(part->size / 1024));
    const uint32_t bloco = 64 * 1024;
    for (uint32_t off = 0; off < part->size; off += bloco) {
        const uint32_t n = (part->size - off < bloco) ? part->size - off : bloco;
        esp_err_t err = esp_partition_erase_range(part, off, n);
        if (err != ESP_OK) {
            return err;
        }
        vTaskDelay(1);
    }
    return ESP_OK;
}

esp_err_t flog_iniciar(void)
{
    ativo = false;
    cheio = false;
    descartados = 0;
    r_ini = r_cnt = 0;
    wr_off = 0;
    part = NULL;
    if (!FLOG_ATIVO) {
        return ESP_OK;
    }

    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, FLOG_LABEL);
    if (!part) {
        ESP_LOGE(TAG, "Particao \"%s\" nao encontrada (use o partitions.csv do projeto). Sem log.",
                 FLOG_LABEL);
        return ESP_ERR_NOT_FOUND;
    }

    // Acha o ultimo setor com dados. Le a particao inteira (nao confia que o que
    // vem depois do primeiro setor vazio esteja mesmo apagado: gravar em flash
    // nao apagada corromperia o log).
    const uint32_t setores = part->size / SETOR;
    uint32_t usados = 0;
    const uint32_t t0 = agora_ms();
    for (uint32_t s = 0; s < setores; s++) {
        esp_err_t err = esp_partition_read(part, s * SETOR, setor_buf, SETOR);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Falha ao ler a particao (%s). Sem log.", esp_err_to_name(err));
            return err;
        }
        if (!setor_vazio(setor_buf)) {
            usados = s + 1;
        }
    }

    if (usados >= setores) {
        if (FLOG_APAGAR_SE_CHEIO) {
            esp_err_t err = apagar_tudo();
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Falha ao apagar a particao (%s). Sem log.", esp_err_to_name(err));
                return err;
            }
            usados = 0;
        } else {
            cheio = true;
            ESP_LOGE(TAG, "Particao do log CHEIA. Baixe os dados e apague (README). Sem log.");
            return ESP_ERR_NO_MEM;
        }
    }

    // A sessao nova comeca no inicio do primeiro setor ainda vazio
    wr_off = usados * SETOR;
    ESP_LOGI(TAG, "Particao \"%s\": %lu KB, %lu KB ja usados por sessoes anteriores (leitura levou %lu ms)",
             FLOG_LABEL, (unsigned long)(part->size / 1024), (unsigned long)(wr_off / 1024),
             (unsigned long)(agora_ms() - t0));

    ativo = true;
    const flog_sessao_t s = {
        .tag = FLOG_TAG_SESSAO,
        .t_ms = agora_ms(),
        .versao = FLOG_FORMATO_VERSAO,
        .motivo_reset = (uint8_t)esp_reset_reason(),
        .imu_hz = (uint8_t)(1000 / IMU_PERIODO_MS),
    };
    push(&s, sizeof(s));

    if (xTaskCreate(flog_task, "flog_task", 4096, NULL, 2, NULL) != pdPASS) {
        ativo = false;
        ESP_LOGE(TAG, "Sem memoria para a flog_task. Sem log.");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Registros
// ---------------------------------------------------------------------------
void flog_imu(const imu_estado_t *e)
{
    if (!ativo) {
        return;
    }
    uint16_t rumo = e->tem_rumo ? u16(fmodf(e->rumo, 360.0f) * 100.0f) : 0;
    if (rumo >= 36000) {
        rumo = 0;   // 359.999 arredonda para 360.00
    }
    const flog_imu_t r = {
        .tag = FLOG_TAG_IMU,
        .t_ms = agora_ms(),
        .ax_mg = i16(e->ax * 1000.0f), .ay_mg = i16(e->ay * 1000.0f), .az_mg = i16(e->az * 1000.0f),
        .gx_dps10 = i16(e->gx * 10.0f), .gy_dps10 = i16(e->gy * 10.0f), .gz_dps10 = i16(e->gz * 10.0f),
        .mx_ut10 = i16(e->mx * 10.0f), .my_ut10 = i16(e->my * 10.0f), .mz_ut10 = i16(e->mz * 10.0f),
        .roll_cd = i16(e->roll * 100.0f),
        .pitch_cd = i16(e->pitch * 100.0f),
        .rumo_cd = rumo,
        .flags = e->tem_rumo ? FLOG_IMU_F_MAG : 0,
    };
    push(&r, sizeof(r));
}

void flog_baro(const imu_estado_t *e)
{
    if (!ativo || !e->tem_baro) {
        return;
    }
    const float p = roundf(e->pressao_pa);
    const flog_baro_t r = {
        .tag = FLOG_TAG_BARO,
        .t_ms = agora_ms(),
        .pressao_pa = (p > 0.0f) ? (uint32_t)p : 0,
        .temp_c100 = i16(e->temp_c * 100.0f),
        .alt_rel_cm = i16(e->alt_rel_m * 100.0f),
        .flags = e->tem_alt_rel ? FLOG_BARO_F_ALT_REL : 0,
    };
    push(&r, sizeof(r));
}

void flog_gps(const gps_leitura_t *l, int motivo)
{
    if (!ativo) {
        return;
    }
    const float erro_h = gps_erro_horizontal(l);
    const float hdop = l->hdop * 10.0f;
    const flog_gps_t r = {
        .tag = FLOG_TAG_GPS,
        .t_ms = agora_ms(),
        .unix_s = (l->timestamp > 0) ? (uint32_t)l->timestamp : 0,
        .ms_gps = (uint16_t)((l->ms < 0) ? 0 : (l->ms > 999 ? 999 : l->ms)),
        .lat_e7 = (int32_t)llround(l->lat * 1e7),
        .lon_e7 = (int32_t)llround(l->lon * 1e7),
        .alt_dm = i16(l->alt * 10.0f),
        .vel_cms = (l->vel_ms < 0) ? FLOG_DESCONHECIDO16 : u16(l->vel_ms * 100.0f),
        .curso_cd = (l->curso < 0) ? FLOG_DESCONHECIDO16 : u16(fmodf(l->curso, 360.0f) * 100.0f),
        .hdop_dc = (l->hdop < 0) ? FLOG_DESCONHECIDO8 : (uint8_t)((hdop > 254.0f) ? 254 : roundf(hdop)),
        .sats = (uint8_t)((l->sats < 0) ? 0 : (l->sats > 255 ? 255 : l->sats)),
        .fix = (uint8_t)((l->fix < 0) ? 0 : (l->fix > 255 ? 255 : l->fix)),
        .qualidade = (uint8_t)((l->qualidade < 0) ? 0 : (l->qualidade > 255 ? 255 : l->qualidade)),
        .motivo = (uint8_t)motivo,
        .erro_h_dm = (erro_h < 0) ? FLOG_DESCONHECIDO16 : u16(erro_h * 10.0f),
        .flags = l->rmc_ativo ? FLOG_GPS_F_RMC_ATIVO : 0,
    };
    push(&r, sizeof(r));
}

void flog_tx(uint16_t seq)
{
    if (!ativo) {
        return;
    }
    const flog_tx_t r = { .tag = FLOG_TAG_TX, .t_ms = agora_ms(), .seq = seq };
    push(&r, sizeof(r));
}

int flog_percentual(void)
{
    if (!part || part->size == 0) {
        return -1;
    }
    return (int)(((uint64_t)wr_off * 100) / part->size);
}

bool flog_cheio(void)
{
    return cheio;
}
