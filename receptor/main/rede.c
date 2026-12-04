#include "rede.h"

#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_eap_client.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "portal.h"
#include "rede_cfg.h"

static const char *TAG = "WIFI";

#define BOTAO_PRG          GPIO_NUM_0   // botao PRG da Heltec (LOW = apertado)
#define BOTAO_SEGURAR_MS   3000         // segurar 3 s: entra/sai do modo de configuracao
#define CONECTAR_ESPERA_MS 25000        // Enterprise pode levar uns 10 s para autenticar
#define PROCURAR_DE_NOVO_MS 10000       // nenhuma rede salva ao alcance: procura de novo
#define CONFIG_AUTO_MAX_MS (10 * 60 * 1000)  // sem rede salva: pagina aberta sozinha por 10 min
#define SCAN_MAX           20

// Bits do grupo de eventos
#define EV_IP          BIT0   // conectado e com IP
#define EV_DESCONECTOU BIT1
#define EV_ENTRAR_CFG  BIT2
#define EV_SAIR_CFG    BIT3

static EventGroupHandle_t eventos;
static SemaphoreHandle_t trava;          // protege os textos abaixo
static volatile rede_estado_t estado = REDE_INICIANDO;
static char ssid_atual[33];
static char ultimo_erro[64];
static char ap_ssid[33];
static char ap_senha[16];
static volatile int motivo_desconexao;

// ---------------------------------------------------------------------------

static void definir_texto(char *destino, size_t tam, const char *texto)
{
    xSemaphoreTake(trava, portMAX_DELAY);
    snprintf(destino, tam, "%s", texto);
    xSemaphoreGive(trava);
}

static void copiar_texto(char *buf, size_t tam, const char *origem)
{
    xSemaphoreTake(trava, portMAX_DELAY);
    snprintf(buf, tam, "%s", origem);
    xSemaphoreGive(trava);
}

static const char *motivo_texto(int motivo)
{
    switch (motivo) {
    case WIFI_REASON_NO_AP_FOUND:
        return "rede fora de alcance";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return "senha recusada";
    case WIFI_REASON_802_1X_AUTH_FAILED:
        return "usuario/senha recusados";
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_CONNECTION_FAIL:
        return "falha ao associar";
    case WIFI_REASON_BEACON_TIMEOUT:
        return "sinal perdido";
    default:
        return NULL;
    }
}

static void ao_evento(void *arg, esp_event_base_t base, int32_t id, void *dados)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = dados;
        motivo_desconexao = d->reason;
        xEventGroupClearBits(eventos, EV_IP);
        xEventGroupSetBits(eventos, EV_DESCONECTOU);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ip = dados;
        ESP_LOGI(TAG, "IP " IPSTR, IP2STR(&ip->ip_info.ip));
        xEventGroupSetBits(eventos, EV_IP);
    }
}

// ---------------------------------------------------------------------------
// Conexao em modo estacao
// ---------------------------------------------------------------------------

static void configurar(const rede_t *r)
{
    wifi_config_t wc = {0};
    memcpy(wc.sta.ssid, r->ssid, strnlen(r->ssid, sizeof(wc.sta.ssid)));
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;  // varios roteadores com o mesmo nome: o mais forte

    if (r->tipo == REDE_ENTERPRISE) {
        const char *identidade = r->identidade[0] ? r->identidade : r->usuario;
        esp_eap_client_set_identity((const unsigned char *)identidade, strlen(identidade));
        esp_eap_client_set_username((const unsigned char *)r->usuario, strlen(r->usuario));
        esp_eap_client_set_password((const unsigned char *)r->senha, strlen(r->senha));
        esp_eap_client_set_ttls_phase2_method(r->eap == REDE_EAP_TTLS_PAP ? ESP_EAP_TTLS_PHASE2_PAP
                                                                          : ESP_EAP_TTLS_PHASE2_MSCHAPV2);
        // Sem o certificado da rede, o servidor de autenticacao nao e verificado (como
        // "Nao validar" no celular). Funciona no eduroam; e o mesmo risco do celular.
        esp_wifi_sta_enterprise_enable();
    } else {
        esp_wifi_sta_enterprise_disable();
        memcpy(wc.sta.password, r->senha, strnlen(r->senha, sizeof(wc.sta.password)));
    }
    esp_wifi_set_config(WIFI_IF_STA, &wc);
}

// Tenta conectar. Devolve true com IP; false com o motivo em ultimo_erro.
// Para cedo se pedirem o modo de configuracao.
static bool tentar(const rede_t *r)
{
    estado = REDE_CONECTANDO;
    definir_texto(ssid_atual, sizeof(ssid_atual), r->ssid);
    ESP_LOGI(TAG, "Conectando em %s (%s)...", r->ssid, r->tipo == REDE_ENTERPRISE ? "Enterprise" : "pessoal");

    xEventGroupClearBits(eventos, EV_IP | EV_DESCONECTOU);
    configurar(r);
    esp_wifi_connect();
    EventBits_t bits = xEventGroupWaitBits(eventos, EV_IP | EV_DESCONECTOU | EV_ENTRAR_CFG, pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(CONECTAR_ESPERA_MS));
    if (bits & EV_IP) {
        char texto[64];
        snprintf(texto, sizeof(texto), "conectado em %s", r->ssid);
        definir_texto(ultimo_erro, sizeof(ultimo_erro), texto);
        return true;
    }
    esp_wifi_disconnect();
    char texto[64];
    if (bits & EV_DESCONECTOU) {
        const char *m = motivo_texto(motivo_desconexao);
        if (m) {
            snprintf(texto, sizeof(texto), "%s: %s", r->ssid, m);
        } else {
            snprintf(texto, sizeof(texto), "%s: falhou (motivo %d)", r->ssid, motivo_desconexao);
        }
    } else {
        snprintf(texto, sizeof(texto), "%s: sem resposta", r->ssid);
    }
    ESP_LOGW(TAG, "%s", texto);
    definir_texto(ultimo_erro, sizeof(ultimo_erro), texto);
    definir_texto(ssid_atual, sizeof(ssid_atual), "");
    return false;
}

// Procura as redes salvas que estao ao alcance, da mais forte para a mais fraca,
// e conecta na primeira que aceitar. Devolve true se conectou.
static bool procurar_e_conectar(void)
{
    static rede_t salvas[REDE_MAX];
    static wifi_ap_record_t vistas[SCAN_MAX];

    int n = rede_cfg_listar(salvas);
    if (n == 0) {
        estado = REDE_SEM_CONFIG;
        return false;
    }
    estado = REDE_PROCURANDO;
    wifi_scan_config_t sc = {0};
    uint16_t qt = SCAN_MAX;
    if (esp_wifi_scan_start(&sc, true) != ESP_OK || esp_wifi_scan_get_ap_records(&qt, vistas) != ESP_OK) {
        qt = 0;
    }
    // Ordem de tentativa: as salvas que apareceram, pelo sinal (o scan ja vem do mais forte)
    bool tentada[REDE_MAX] = {0};
    for (int v = 0; v < qt; v++) {
        for (int s = 0; s < n; s++) {
            if (!tentada[s] && strcmp((const char *)vistas[v].ssid, salvas[s].ssid) == 0) {
                tentada[s] = true;
                if (tentar(&salvas[s])) {
                    return true;
                }
                if (xEventGroupGetBits(eventos) & EV_ENTRAR_CFG) {
                    return false;
                }
            }
        }
    }
    if (qt > 0 && !(xEventGroupGetBits(eventos) & EV_ENTRAR_CFG)) {
        bool alguma = false;
        for (int s = 0; s < n; s++) {
            alguma |= tentada[s];
        }
        if (!alguma) {
            definir_texto(ultimo_erro, sizeof(ultimo_erro), "nenhuma rede salva ao alcance");
        }
    }
    estado = REDE_PROCURANDO;
    return false;
}

// ---------------------------------------------------------------------------
// Modo de configuracao (rede propria + pagina)
// ---------------------------------------------------------------------------

static void modo_config(bool automatico)
{
    ESP_LOGI(TAG, "Modo de configuracao: rede %s, senha %s, http://192.168.4.1", ap_ssid, ap_senha);
    estado = REDE_CONFIG;
    definir_texto(ssid_atual, sizeof(ssid_atual), "");
    esp_wifi_disconnect();

    wifi_config_t ap = {0};
    memcpy(ap.ap.ssid, ap_ssid, strlen(ap_ssid));
    ap.ap.ssid_len = strlen(ap_ssid);
    memcpy(ap.ap.password, ap_senha, strlen(ap_senha));
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;  // com senha: as senhas digitadas nao passam abertas no ar
    ap.ap.channel = 1;
    ap.ap.max_connection = 2;
    esp_wifi_set_mode(WIFI_MODE_APSTA);  // APSTA: a pagina consegue listar as redes (scan)
    esp_wifi_set_config(WIFI_IF_AP, &ap);

    esp_err_t err = portal_iniciar();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Falha ao abrir a pagina: %s", esp_err_to_name(err));
    }

    xEventGroupClearBits(eventos, EV_ENTRAR_CFG);
    TickType_t espera = automatico ? pdMS_TO_TICKS(CONFIG_AUTO_MAX_MS) : portMAX_DELAY;
    EventBits_t bits = xEventGroupWaitBits(eventos, EV_SAIR_CFG, pdTRUE, pdFALSE, espera);
    if (!(bits & EV_SAIR_CFG)) {
        ESP_LOGI(TAG, "Modo de configuracao fechado sozinho (10 min sem uso)");
    }

    portal_parar();
    esp_wifi_set_mode(WIFI_MODE_STA);
    xEventGroupClearBits(eventos, EV_ENTRAR_CFG | EV_SAIR_CFG | EV_DESCONECTOU);
    estado = REDE_PROCURANDO;
    ESP_LOGI(TAG, "Modo de configuracao encerrado");
}

// ---------------------------------------------------------------------------

static void rede_task(void *arg)
{
    (void)arg;
    rede_t uma[REDE_MAX];
    // Sem nenhuma rede salva no boot: abre a pagina sozinha (por 10 min)
    if (rede_cfg_listar(uma) == 0) {
        modo_config(true);
    }

    while (1) {
        if (xEventGroupGetBits(eventos) & EV_ENTRAR_CFG) {
            modo_config(false);
            continue;
        }
        if (procurar_e_conectar()) {
            estado = REDE_CONECTADA;
            // Conectado: espera cair ou pedirem o modo de configuracao
            EventBits_t bits = xEventGroupWaitBits(eventos, EV_DESCONECTOU | EV_ENTRAR_CFG, pdFALSE, pdFALSE,
                                                   portMAX_DELAY);
            if (bits & EV_DESCONECTOU) {
                char texto[64];
                const char *m = motivo_texto(motivo_desconexao);
                xSemaphoreTake(trava, portMAX_DELAY);
                snprintf(texto, sizeof(texto), "%s caiu: %s", ssid_atual, m ? m : "sem sinal");
                xSemaphoreGive(trava);
                ESP_LOGW(TAG, "%s", texto);
                definir_texto(ultimo_erro, sizeof(ultimo_erro), texto);
                definir_texto(ssid_atual, sizeof(ssid_atual), "");
                xEventGroupClearBits(eventos, EV_DESCONECTOU);
            }
            continue;
        }
        // Nada conectou: espera um pouco (ou um pedido de configuracao) e procura de novo
        xEventGroupWaitBits(eventos, EV_ENTRAR_CFG, pdFALSE, pdFALSE, pdMS_TO_TICKS(PROCURAR_DE_NOVO_MS));
    }
}

// Botao PRG: segurar 3 s alterna o modo de configuracao
static void botao_task(void *arg)
{
    (void)arg;
    int segurado_ms = 0;
    bool disparou = false;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (gpio_get_level(BOTAO_PRG) == 0) {
            segurado_ms += 50;
            if (segurado_ms >= BOTAO_SEGURAR_MS && !disparou) {
                disparou = true;
                if (rede_em_config()) {
                    rede_sair_config();
                } else {
                    rede_entrar_config();
                }
            }
        } else {
            segurado_ms = 0;
            disparou = false;
        }
    }
}

// ---------------------------------------------------------------------------

esp_err_t rede_iniciar(void)
{
    trava = xSemaphoreCreateMutex();
    eventos = xEventGroupCreate();

    esp_err_t err = rede_cfg_iniciar();
    if (err != ESP_OK) {
        return err;
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);  // as redes ficam na nossa NVS (rede_cfg), nao na do Wi-Fi
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, ao_evento, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, ao_evento, NULL);
    esp_wifi_set_mode(WIFI_MODE_STA);
    err = esp_wifi_start();
    if (err != ESP_OK) {
        return err;
    }

    // Nome e senha da rede de configuracao: fixos por placa (ultimos bytes do MAC)
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(ap_ssid, sizeof(ap_ssid), "Epaer-Receptor-%02X%02X", mac[4], mac[5]);
    snprintf(ap_senha, sizeof(ap_senha), "epaer%02x%02x", mac[4], mac[5]);

    gpio_config_t botao = {
        .pin_bit_mask = 1ULL << BOTAO_PRG,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&botao);

    xTaskCreate(rede_task, "rede_task", 6144, NULL, 4, NULL);
    xTaskCreate(botao_task, "botao_task", 2048, NULL, 3, NULL);
    return ESP_OK;
}

rede_estado_t rede_estado(void)
{
    return estado;
}

bool rede_conectada(void)
{
    return estado == REDE_CONECTADA && (xEventGroupGetBits(eventos) & EV_IP);
}

bool rede_em_config(void)
{
    return estado == REDE_CONFIG;
}

const char *rede_ap_ssid(void)
{
    return ap_ssid;
}

const char *rede_ap_senha(void)
{
    return ap_senha;
}

void rede_ssid_atual(char *buf, size_t tam)
{
    copiar_texto(buf, tam, ssid_atual);
}

void rede_ultimo_erro(char *buf, size_t tam)
{
    copiar_texto(buf, tam, ultimo_erro);
}

void rede_linha_status(char *buf, size_t tam)
{
    char ssid[33];
    rede_ssid_atual(ssid, sizeof(ssid));
    switch (estado) {
    case REDE_CONECTADA:
        snprintf(buf, tam, "WiFi: %.15s", ssid);
        break;
    case REDE_CONECTANDO:
        snprintf(buf, tam, "WiFi> %.15s", ssid);
        break;
    case REDE_PROCURANDO:
        snprintf(buf, tam, "WiFi: sem rede");
        break;
    case REDE_SEM_CONFIG:
        snprintf(buf, tam, "WiFi: PRG 3s config");
        break;
    case REDE_CONFIG:
        snprintf(buf, tam, "WiFi: configurando");
        break;
    default:
        snprintf(buf, tam, "WiFi: iniciando");
        break;
    }
}

void rede_entrar_config(void)
{
    if (eventos) {
        xEventGroupSetBits(eventos, EV_ENTRAR_CFG);
    }
}

void rede_sair_config(void)
{
    if (eventos) {
        xEventGroupSetBits(eventos, EV_SAIR_CFG);
    }
}
