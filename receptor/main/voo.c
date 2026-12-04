#include "voo.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "relogio.h"

static const char *TAG = "VOO";

#define NVS_NAMESPACE   "voo"
#define NVS_CHAVE       "estado"
#define ESTADO_FORMATO  1
#define SALVAR_A_CADA_MS 10000
#define RETOMAR_S       (15 * 60)
// 15 min de pacotes a cada 220 ms: salto maior que isso no contador nao e o mesmo voo
#define RETOMAR_MAX_PACOTES 4096
// Nomes provisorios ("sem-hora_N") ja trocados neste boot, para corrigir os pacotes na fila
#define APELIDOS_MAX    4

typedef struct {
    uint8_t  formato;
    char     voo[VOO_MAX];
    uint16_t seq;          // ultimo contador recebido
    int64_t  quando_s;     // hora (Unix) do ultimo salvamento, 0 = sem relogio
    uint32_t sem_hora_n;   // contador dos nomes "sem-hora_N"
} estado_t;

static estado_t salvo;          // o que estava na NVS no boot
static bool tem_salvo;
static uint32_t sem_hora_n;

static char atual[VOO_MAX];
static uint16_t ultimo_seq;
static bool tem_ultimo;
static unsigned reinicios;
static int64_t ultimo_salvamento_ms;

// Voo com nome provisorio ("sem-hora_N"): o primeiro pacote chegou antes de haver hora
// (GPS sem satelites e Wi-Fi ainda conectando). Quando o relogio acerta, o voo ganha o
// nome com a hora desse primeiro pacote.
static bool provisorio;
static int64_t inicio_uptime_ms;   // uptime do primeiro pacote do voo atual
static char anterior[VOO_MAX];     // voo antes do ultimo reinicio do transmissor

typedef struct {
    char provisorio[VOO_MAX];
    char definitivo[VOO_MAX];
} apelido_t;
static apelido_t apelidos[APELIDOS_MAX];
static unsigned n_apelidos;

// voo_para (tarefa de recepcao) e voo_resolver (tarefa de envio) usam o mesmo estado
static SemaphoreHandle_t trava;
static StaticSemaphore_t trava_buf;

// Contador andou para tras (transmissor reiniciado). A volta 65535 -> 0 nao conta.
static bool reiniciou(uint16_t seq, uint16_t anterior)
{
    return (uint16_t)(seq - anterior) >= 0x8000;
}

static int64_t agora_s(const telemetria_t *t)
{
    if (relogio_valido()) {
        return time(NULL);
    }
    return t->com_hora ? (int64_t)t->unix_s : 0;
}

static void salvar(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    estado_t e = {.formato = ESTADO_FORMATO, .seq = ultimo_seq,
                  .quando_s = relogio_valido() ? time(NULL) : 0, .sem_hora_n = sem_hora_n};
    memcpy(e.voo, atual, sizeof(e.voo));
    if (nvs_set_blob(h, NVS_CHAVE, &e, sizeof(e)) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
    ultimo_salvamento_ms = relogio_uptime_ms();
}

void voo_iniciar(void)
{
    trava = xSemaphoreCreateMutexStatic(&trava_buf);
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;   // primeira vez: namespace ainda nao existe
    }
    size_t tam = sizeof(salvo);
    if (nvs_get_blob(h, NVS_CHAVE, &salvo, &tam) == ESP_OK && tam == sizeof(salvo) &&
        salvo.formato == ESTADO_FORMATO) {
        salvo.voo[VOO_MAX - 1] = '\0';
        // Um voo que ficou com nome provisorio nao e continuado: o voo novo ganha o nome
        // com a hora assim que o relogio acertar
        tem_salvo = salvo.voo[0] != '\0' && strncmp(salvo.voo, "sem-hora_", 9) != 0;
        sem_hora_n = salvo.sem_hora_n;
    }
    nvs_close(h);
}

// "2026-12-02_16h01" (horario de Brasilia)
static void nome_da_hora(char *dst, size_t tam, int64_t utc)
{
    time_t local = (time_t)(utc + FUSO_HORARIO * 3600);
    struct tm tm;
    gmtime_r(&local, &tm);
    strftime(dst, tam, "%Y-%m-%d_%Hh%M", &tm);
}

// Nome a partir da hora do GPS do pacote; sem ela, o relogio; sem relogio, "sem-hora_N"
// (provisorio). Devolve true se o nome e provisorio.
static bool novo_id(char *dst, size_t tam, const telemetria_t *t)
{
    int64_t utc = t->com_hora ? (int64_t)t->unix_s : (relogio_valido() ? time(NULL) : 0);
    if (utc == 0) {
        snprintf(dst, tam, "sem-hora_%lu", (unsigned long)++sem_hora_n);
        return true;
    }
    nome_da_hora(dst, tam, utc);
    return false;
}

// Mesmo nome do voo anterior (transmissor reiniciado no mesmo minuto): numera "_rN"
static void numerar_se_repetido(char *nome, size_t tam)
{
    const char *r = strstr(anterior, "_r");
    size_t base = r ? (size_t)(r - anterior) : strlen(anterior);
    if (base > 0 && strlen(nome) == base && strncmp(nome, anterior, base) == 0) {
        char tmp[VOO_MAX];
        snprintf(tmp, sizeof(tmp), "%.*s_r%u", (int)base, nome, reinicios);
        snprintf(nome, tam, "%s", tmp);
    }
}

// Relogio acertou: troca o nome provisorio pelo da hora do primeiro pacote do voo
static void resolver_provisorio(void)
{
    if (!provisorio || !relogio_valido()) {
        return;
    }
    int64_t idade_s = (relogio_uptime_ms() - inicio_uptime_ms) / 1000;
    char nome[VOO_MAX];
    nome_da_hora(nome, sizeof(nome), (int64_t)time(NULL) - idade_s);
    numerar_se_repetido(nome, sizeof(nome));

    apelido_t *a = &apelidos[n_apelidos % APELIDOS_MAX];
    memcpy(a->provisorio, atual, sizeof(a->provisorio));
    memcpy(a->definitivo, nome, sizeof(a->definitivo));
    n_apelidos++;

    ESP_LOGI(TAG, "Relogio acertou: voo %s renomeado para %s", atual, nome);
    memcpy(atual, nome, sizeof(atual));
    provisorio = false;
    salvar();
}

void voo_resolver(char *voo, size_t tam)
{
    if (trava == NULL) {
        return;
    }
    xSemaphoreTake(trava, portMAX_DELAY);
    resolver_provisorio();
    unsigned n = n_apelidos < APELIDOS_MAX ? n_apelidos : APELIDOS_MAX;
    for (unsigned i = 0; i < n; i++) {
        if (strcmp(voo, apelidos[i].provisorio) == 0) {
            snprintf(voo, tam, "%s", apelidos[i].definitivo);
            break;
        }
    }
    xSemaphoreGive(trava);
}

static void voo_para_travado(const telemetria_t *t)
{
    uint16_t seq = (uint16_t)t->contador;

    resolver_provisorio();

    // Receptor reiniciado no meio do voo: continua o voo salvo se o contador seguiu
    // em frente (e faz menos de 15 min, quando da para saber)
    if (atual[0] == '\0' && tem_salvo) {
        tem_salvo = false;
        uint16_t salto = (uint16_t)(seq - salvo.seq);
        bool seguiu = !reiniciou(seq, salvo.seq) && salto < RETOMAR_MAX_PACOTES;
        int64_t agora = agora_s(t);
        bool recente = (agora == 0 || salvo.quando_s == 0) ||
                       (agora - salvo.quando_s < RETOMAR_S && agora - salvo.quando_s > -60);
        if (seguiu && recente) {
            memcpy(atual, salvo.voo, sizeof(atual));
            ultimo_seq = salvo.seq;
            tem_ultimo = true;
            ESP_LOGI(TAG, "Continuando o voo %s (receptor reiniciado, contador seguiu em frente)", atual);
        }
    }

    bool voltou = tem_ultimo && reiniciou(seq, ultimo_seq);
    ultimo_seq = seq;
    tem_ultimo = true;

    if (atual[0] == '\0') {
        provisorio = novo_id(atual, sizeof(atual), t);
        inicio_uptime_ms = relogio_uptime_ms();
        ESP_LOGI(TAG, "Voo: %s%s", atual, provisorio ? " (provisorio: ainda sem hora)" : "");
        salvar();
    } else if (voltou) {
        reinicios++;
        memcpy(anterior, atual, sizeof(anterior));
        provisorio = novo_id(atual, sizeof(atual), t);
        inicio_uptime_ms = relogio_uptime_ms();
        if (!provisorio) {
            numerar_se_repetido(atual, sizeof(atual));
        }
        ESP_LOGW(TAG, "Contador voltou para #%u: transmissor reiniciado. Voo novo: %s", seq, atual);
        salvar();
    } else if (relogio_uptime_ms() - ultimo_salvamento_ms >= SALVAR_A_CADA_MS) {
        salvar();
    }
}

void voo_para(const telemetria_t *t, char *dst, size_t tam)
{
    if (trava) {
        xSemaphoreTake(trava, portMAX_DELAY);
    }
    voo_para_travado(t);
    snprintf(dst, tam, "%s", atual);
    if (trava) {
        xSemaphoreGive(trava);
    }
}
