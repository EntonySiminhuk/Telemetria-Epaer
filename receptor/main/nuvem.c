#include "nuvem.h"

#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "fila.h"
#include "pacote.h"
#include "rede.h"
#include "relogio.h"
#include "telemetria.h"
#include "voo.h"

#if NUVEM_COM_CERTIFICADO
#include "mqtt_client.h"
#endif

static const char *TAG = "NUVEM";

static int64_t ultimo_ts;   // so a tarefa de recepcao mexe

#if NUVEM_COM_CERTIFICADO

// Mensagens publicadas esperando o PUBACK ao mesmo tempo. Com ~200 ms de ida e volta
// ate us-east-2 isso da ~50 mensagens/s para esvaziar a fila (limite da AWS: 100/s).
#define JANELA          10
#define VAGAS           16      // > JANELA: o registro n usa a vaga n % VAGAS
// Conectado e sem nenhuma confirmacao por esse tempo: reenvia a partir do mais antigo
#define SEM_PUBACK_MS   45000
// Conectado e sem relogio (sem SNTP e sem GPS) por esse tempo: publica sem "ts"
// e a regra do IoT Core usa a hora do servidor
#define ESPERA_HORA_MS  60000
#define RESUMO_MS       30000
#define JSON_MAX        420

extern const char aws_ca_pem_start[] asm("_binary_aws_ca_pem_start");
extern const char aws_cert_pem_start[] asm("_binary_aws_cert_pem_start");
extern const char aws_chave_pem_start[] asm("_binary_aws_chave_pem_start");

static esp_mqtt_client_handle_t cliente;
static TaskHandle_t tarefa;
static QueueHandle_t acks;            // msg_id confirmados (PUBACK), vindos do evento do MQTT
static bool ativo;

static volatile bool conectado;
static volatile bool caiu;            // desconectou: reenviar o que nao foi confirmado
static volatile bool falhou;          // ultima tentativa de conexao falhou
static volatile int64_t conectado_desde_ms;
static int64_t ultimo_avanco_ms;

// Estado do envio (so a nuvem_task mexe). Numeros da fila (fila.h):
//   [cauda, envio)  publicados, esperando o PUBACK
//   [envio, cabeca da fila) ainda nao publicados
static uint32_t cauda, envio;
static int32_t msg_id_de[VAGAS];
static bool confirmado[VAGAS];
static unsigned publicados, corrompidos;

static void ao_evento(void *arg, esp_event_base_t base, int32_t id, void *dados)
{
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t ev = dados;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "Conectado ao AWS IoT Core (%s)", NUVEM_CLIENT_ID);
        conectado_desde_ms = relogio_uptime_ms();
        falhou = false;
        conectado = true;
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (conectado) {
            ESP_LOGW(TAG, "Desconectado do AWS IoT Core");
        }
        conectado = false;
        caiu = true;
        break;
    case MQTT_EVENT_PUBLISHED: {
        int msg_id = ev->msg_id;
        xQueueSend(acks, &msg_id, 0);   // fila cheia: o SEM_PUBACK_MS recupera
        break;
    }
    case MQTT_EVENT_ERROR:
        falhou = true;
        if (ev->error_handle == NULL) {
            break;
        }
        if (ev->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            ESP_LOGE(TAG, "AWS recusou a conexao (codigo %d)", ev->error_handle->connect_return_code);
        } else if (ev->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
            // A AWS fecha a conexao sem explicar quando a policy nao permite o client id
            // ou o certificado esta inativo
            ESP_LOGE(TAG, "Falha na conexao: esp-tls 0x%x, tls 0x%x, socket %d "
                          "(sem internet, certificado inativo ou client id fora da policy?)",
                     ev->error_handle->esp_tls_last_esp_err, ev->error_handle->esp_tls_stack_err,
                     ev->error_handle->esp_transport_sock_errno);
        }
        break;
    default:
        break;
    }
    if (tarefa) {
        xTaskNotifyGive(tarefa);
    }
}

// A fila pode ter andado sozinha (so RAM e cheia: descartou os mais antigos)
static void acompanhar_fila(void)
{
    uint32_t fc = fila_cauda();
    if ((int32_t)(fc - cauda) > 0) {
        cauda = fc;
        if ((int32_t)(envio - cauda) < 0) {
            envio = cauda;
        }
    }
}

// Volta o envio para o mais antigo nao confirmado (o que ja chegou e reenviado,
// sem problema: voo + ts e a chave no DynamoDB)
static void reenviar_desde_cauda(void)
{
    envio = cauda;
}

static void avancar_cauda(void)
{
    uint32_t antes = cauda;
    while (cauda != envio && confirmado[cauda % VAGAS]) {
        confirmado[cauda % VAGAS] = false;
        msg_id_de[cauda % VAGAS] = -1;
        cauda++;
    }
    if (cauda != antes) {
        fila_confirmar(cauda);
        ultimo_avanco_ms = relogio_uptime_ms();
    }
}

static void processar_acks(void)
{
    int msg_id;
    while (xQueueReceive(acks, &msg_id, 0) == pdTRUE) {
        for (uint32_t n = cauda; n != envio; n++) {
            if (msg_id_de[n % VAGAS] == msg_id) {
                confirmado[n % VAGAS] = true;
                publicados++;
                break;
            }
        }
    }
    avancar_cauda();
}

static void publicar_pendentes(void)
{
    static registro_t r;
    static char json[JSON_MAX];

    while (conectado) {
        acompanhar_fila();
        if (envio - cauda >= JANELA || envio == fila_cabeca()) {
            break;
        }
        uint32_t n = envio;
        fila_leitura_t lido = fila_ler(n, &r);
        if (lido == FILA_INDISPONIVEL) {
            break;
        }
        telemetria_t t;
        if (lido == FILA_CORROMPIDO ||
            telemetria_decodifica(r.pacote, sizeof(r.pacote), &t) != DEC_OK) {
            // Registro ilegivel no cartao: pula
            corrompidos++;
            msg_id_de[n % VAGAS] = -1;
            confirmado[n % VAGAS] = true;
            envio++;
            avancar_cauda();
            continue;
        }

        int64_t ts = r.ts_ms;
        if (ts == 0 && r.boot == fila_boot()) {
            // Chegou antes do relogio acertar, neste mesmo boot
            if (relogio_valido()) {
                uint32_t idade = (uint32_t)relogio_uptime_ms() - r.uptime_ms;
                ts = relogio_agora_ms() - idade;
            } else if (relogio_uptime_ms() - conectado_desde_ms < ESPERA_HORA_MS) {
                break;   // espera a hora (SNTP ou GPS) um pouco
            }
        }
        // ts == 0 (outro boot sem relogio): vai sem "ts", a regra usa a hora do servidor

        r.voo[sizeof(r.voo) - 1] = '\0';
        voo_resolver(r.voo, sizeof(r.voo));   // "sem-hora_N" deste boot -> nome com a hora
        int len = telemetria_json(json, sizeof(json), r.voo, &t, r.rssi, r.snr, ts);
        if (len < 0) {
            ESP_LOGE(TAG, "JSON do pacote #%u nao coube no buffer", t.contador);
            corrompidos++;
            msg_id_de[n % VAGAS] = -1;
            confirmado[n % VAGAS] = true;
            envio++;
            avancar_cauda();
            continue;
        }
        int msg_id = esp_mqtt_client_publish(cliente, NUVEM_TOPICO, json, len, 1, 0);
        if (msg_id < 0) {
            // Conexao caindo ou outbox cheio: tenta de novo daqui a pouco
            reenviar_desde_cauda();
            break;
        }
        msg_id_de[n % VAGAS] = msg_id;
        confirmado[n % VAGAS] = false;
        envio++;
    }
}

static void nuvem_task(void *arg)
{
    (void)arg;
    cauda = envio = fila_cauda();

    // Espera a primeira conexao do Wi-Fi para ligar o SNTP e o MQTT
    while (!rede_conectada()) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    relogio_iniciar_sntp();

    static const char *alpn[] = {"x-amzn-mqtt-ca", NULL};
    esp_mqtt_client_config_t cfg = {
        .broker.address.hostname = NUVEM_HOST,
        .broker.address.port = NUVEM_PORTA,
        .broker.address.transport = MQTT_TRANSPORT_OVER_SSL,
        .broker.verification.certificate = aws_ca_pem_start,
        .broker.verification.alpn_protos = alpn,
        .credentials.client_id = NUVEM_CLIENT_ID,
        .credentials.authentication.certificate = aws_cert_pem_start,
        .credentials.authentication.key = aws_chave_pem_start,
        .session.keepalive = 30,
        .network.reconnect_timeout_ms = 5000,
        .network.timeout_ms = 10000,
        .buffer.size = 1024,
        .outbox.limit = 32 * 1024,
        .task.stack_size = 6144,
    };
    cliente = esp_mqtt_client_init(&cfg);
    if (cliente == NULL) {
        ESP_LOGE(TAG, "Falha ao criar o cliente MQTT");
        vTaskDelete(NULL);
        return;
    }
    esp_mqtt_client_register_event(cliente, ESP_EVENT_ANY_ID, ao_evento, NULL);
    esp_err_t err = esp_mqtt_client_start(cliente);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Falha ao iniciar o MQTT: %s", esp_err_to_name(err));
    }

    int64_t ultimo_resumo = relogio_uptime_ms();
    unsigned resumo_publicados = 0;
    while (1) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));

        if (caiu) {
            caiu = false;
            reenviar_desde_cauda();
        }
        processar_acks();
        if (!conectado || envio == cauda) {
            ultimo_avanco_ms = relogio_uptime_ms();
        } else if (relogio_uptime_ms() - ultimo_avanco_ms > SEM_PUBACK_MS) {
            ESP_LOGW(TAG, "Sem confirmacao da AWS ha %d s: reenviando", SEM_PUBACK_MS / 1000);
            ultimo_avanco_ms = relogio_uptime_ms();
            reenviar_desde_cauda();
        }
        publicar_pendentes();

        int64_t agora = relogio_uptime_ms();
        if (agora - ultimo_resumo >= RESUMO_MS) {
            ultimo_resumo = agora;
            uint32_t pendentes = fila_cabeca() - fila_cauda();
            if (publicados != resumo_publicados || pendentes != 0) {
                char sd[24];
                fila_texto(sd, sizeof(sd));
                ESP_LOGI(TAG, "AWS: %s | publicados %u | na fila %lu | descartados %u | "
                              "corrompidos %u | %s | RAM livre %u (minima %u)",
                         conectado ? "conectado" : "desconectado", publicados,
                         (unsigned long)pendentes, fila_descartados(), corrompidos, sd,
                         (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size());
                resumo_publicados = publicados;
            }
        }
    }
}

esp_err_t nuvem_iniciar(void)
{
    acks = xQueueCreate(64, sizeof(int));
    if (acks == NULL) {
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < VAGAS; i++) {
        msg_id_de[i] = -1;
    }
    if (xTaskCreate(nuvem_task, "nuvem_task", 6144, NULL, 4, &tarefa) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ativo = true;
    return ESP_OK;
}

#else  // sem certificado

esp_err_t nuvem_iniciar(void)
{
    ESP_LOGW(TAG, "Firmware compilado sem o certificado do AWS IoT: envio para a nuvem desligado "
                  "(os pacotes continuam indo para o cartao, se houver)");
    return ESP_ERR_NOT_SUPPORTED;
}

#endif

void nuvem_publicar(const uint8_t *pacote, size_t n, int rssi, float snr, const char *voo)
{
    if (n != sizeof(pacote_t)) {
        return;
    }
    registro_t r;
    memset(&r, 0, sizeof(r));
    memcpy(r.pacote, pacote, sizeof(r.pacote));
    r.rssi = (int16_t)rssi;
    r.snr = snr;
    // ts: hora em que o pacote chegou, em ms, sempre crescente (como na ponte)
    if (relogio_valido()) {
        int64_t ts = relogio_agora_ms();
        if (ts <= ultimo_ts) {
            ts = ultimo_ts + 1;
        }
        ultimo_ts = ts;
        r.ts_ms = ts;
    }
    r.uptime_ms = (uint32_t)relogio_uptime_ms();
    r.boot = fila_boot();
    snprintf(r.voo, sizeof(r.voo), "%s", voo);
    fila_acrescentar(&r);

#if NUVEM_COM_CERTIFICADO
    if (tarefa) {
        xTaskNotifyGive(tarefa);
    }
#endif
}

bool nuvem_conectada(void)
{
    if (!rede_conectada()) {
        return false;
    }
#if NUVEM_COM_CERTIFICADO
    return !ativo || conectado;
#else
    return true;
#endif
}

bool nuvem_linha_status(char *buf, size_t tam)
{
    unsigned long pendentes = (unsigned long)(fila_cabeca() - fila_cauda());
    if (!rede_conectada()) {
        // Sem rede: mostra quanto esta guardado esperando envio
        if (rede_estado() == REDE_PROCURANDO && pendentes > 0) {
            snprintf(buf, tam, "Sem rede %s:%lu", fila_no_sd() ? "SD" : "RAM", pendentes);
            return true;
        }
        return false;
    }
#if NUVEM_COM_CERTIFICADO
    if (!ativo) {
        return false;
    }
    if (conectado) {
        if (pendentes > JANELA) {
            snprintf(buf, tam, "AWS: ok fila %lu", pendentes);
        } else {
            snprintf(buf, tam, "AWS: ok");
        }
    } else if (falhou) {
        snprintf(buf, tam, "AWS: falhou (log)");
    } else {
        snprintf(buf, tam, "AWS: conectando...");
    }
    return true;
#else
    (void)tam;
    return false;
#endif
}
