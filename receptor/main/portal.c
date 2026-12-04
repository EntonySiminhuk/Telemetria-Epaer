#include "portal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "rede.h"
#include "rede_cfg.h"

static const char *TAG = "PORTAL";

#define IP_PORTAL      "192.168.4.1"
#define CORPO_MAX      768     // formulario: 6 campos de ate 64 caracteres, codificados
#define SCAN_MAX       20

extern const char portal_html_inicio[] asm("_binary_portal_html_start");

static httpd_handle_t servidor;

// ---------------------------------------------------------------------------
// DNS: responde 192.168.4.1 para qualquer pergunta do tipo A
// ---------------------------------------------------------------------------

static volatile bool dns_rodando;
static TaskHandle_t dns_task_handle;

static void dns_task(void *arg)
{
    (void)arg;
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in end = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (s < 0 || bind(s, (struct sockaddr *)&end, sizeof(end)) < 0) {
        ESP_LOGE(TAG, "DNS: nao abriu a porta 53");
        if (s >= 0) {
            close(s);
        }
        dns_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }
    struct timeval espera = {.tv_sec = 1};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &espera, sizeof(espera));

    static uint8_t buf[512];
    while (dns_rodando) {
        struct sockaddr_in de;
        socklen_t de_tam = sizeof(de);
        int n = recvfrom(s, buf, sizeof(buf) - 16, 0, (struct sockaddr *)&de, &de_tam);
        if (n < 12) {
            continue;  // timeout (confere dns_rodando) ou pacote curto
        }
        // So a primeira pergunta: pula o nome (rotulos) ate o zero final
        int p = 12;
        while (p < n && buf[p] != 0) {
            p += buf[p] + 1;
        }
        p += 5;  // zero final + tipo (2) + classe (2)
        if (p > n) {
            continue;
        }
        uint16_t tipo = (buf[p - 4] << 8) | buf[p - 3];
        buf[2] = 0x81;   // resposta, recursao desejada
        buf[3] = 0x80;   // recursao disponivel, sem erro
        buf[6] = 0;      // respostas
        buf[7] = (tipo == 1) ? 1 : 0;
        buf[8] = buf[9] = buf[10] = buf[11] = 0;  // sem autoridade nem adicionais
        int tam = p;
        if (tipo == 1) {
            const uint8_t resposta[] = {
                0xC0, 0x0C,              // nome: ponteiro para a pergunta
                0x00, 0x01, 0x00, 0x01,  // tipo A, classe IN
                0x00, 0x00, 0x00, 0x3C,  // TTL 60 s
                0x00, 0x04,              // 4 bytes
                192, 168, 4, 1,
            };
            memcpy(buf + p, resposta, sizeof(resposta));
            tam += sizeof(resposta);
        }
        sendto(s, buf, tam, 0, (struct sockaddr *)&de, de_tam);
    }
    close(s);
    dns_task_handle = NULL;
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Utilitarios: JSON e formulario
// ---------------------------------------------------------------------------

// Escreve `texto` como string JSON (com aspas) em `saida`
static void json_texto(char *saida, size_t tam, const char *texto)
{
    size_t j = 0;
    if (tam < 3) {
        return;
    }
    saida[j++] = '"';
    for (const unsigned char *c = (const unsigned char *)texto; *c && j + 7 < tam; c++) {
        if (*c == '"' || *c == '\\') {
            saida[j++] = '\\';
            saida[j++] = *c;
        } else if (*c < 0x20) {
            j += snprintf(saida + j, tam - j, "\\u%04x", *c);
        } else {
            saida[j++] = *c;
        }
    }
    saida[j++] = '"';
    saida[j] = '\0';
}

static int hex(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = (char)tolower((unsigned char)c);
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

// Le o campo `nome` de um corpo "a=1&b=2" (form-urlencoded) ja decodificado.
// Devolve false se o campo nao existe ou nao cabe.
static bool campo(const char *corpo, const char *nome, char *saida, size_t tam)
{
    size_t n = strlen(nome);
    const char *p = corpo;
    while (p && *p) {
        if (strncmp(p, nome, n) == 0 && p[n] == '=') {
            p += n + 1;
            size_t j = 0;
            while (*p && *p != '&') {
                char c = *p++;
                if (c == '+') {
                    c = ' ';
                } else if (c == '%' && hex(p[0]) >= 0 && hex(p[1]) >= 0) {
                    c = (char)(hex(p[0]) * 16 + hex(p[1]));
                    p += 2;
                }
                if (j + 1 >= tam) {
                    return false;
                }
                saida[j++] = c;
            }
            saida[j] = '\0';
            return true;
        }
        p = strchr(p, '&');
        if (p) {
            p++;
        }
    }
    return false;
}

static esp_err_t ler_corpo(httpd_req_t *req, char *corpo, size_t tam)
{
    if (req->content_len >= tam) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "formulario grande demais");
        return ESP_FAIL;
    }
    size_t lido = 0;
    while (lido < req->content_len) {
        int r = httpd_req_recv(req, corpo + lido, req->content_len - lido);
        if (r <= 0) {
            return ESP_FAIL;
        }
        lido += r;
    }
    corpo[lido] = '\0';
    return ESP_OK;
}

static esp_err_t responder_json(httpd_req_t *req, const char *json)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t responder_resultado(httpd_req_t *req, bool ok, const char *mensagem)
{
    char msg[160];
    char json[200];
    json_texto(msg, sizeof(msg), mensagem);
    snprintf(json, sizeof(json), "{\"ok\":%s,\"mensagem\":%s}", ok ? "true" : "false", msg);
    return responder_json(req, json);
}

// ---------------------------------------------------------------------------
// Rotas
// ---------------------------------------------------------------------------

static esp_err_t rota_pagina(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, portal_html_inicio);
}

static esp_err_t rota_estado(httpd_req_t *req)
{
    static rede_t redes[REDE_MAX];
    static char json[1600];
    char a[160], b[160], c[160];
    int n = rede_cfg_listar(redes);

    char atual[33], erro[64];
    rede_ssid_atual(atual, sizeof(atual));
    rede_ultimo_erro(erro, sizeof(erro));
    json_texto(a, sizeof(a), rede_ap_ssid());
    json_texto(b, sizeof(b), erro);
    size_t j = snprintf(json, sizeof(json), "{\"ap\":%s,\"ultima\":%s,\"max\":%d,\"redes\":[", a, b, REDE_MAX);
    for (int i = 0; i < n && j < sizeof(json); i++) {
        json_texto(a, sizeof(a), redes[i].ssid);
        json_texto(b, sizeof(b), redes[i].usuario);
        json_texto(c, sizeof(c), redes[i].identidade);
        // a senha nunca sai daqui: so se ela existe
        j += snprintf(json + j, sizeof(json) - j,
                      "%s{\"ssid\":%s,\"tipo\":%d,\"eap\":%d,\"usuario\":%s,\"identidade\":%s,\"tem_senha\":%s}",
                      i ? "," : "", a, redes[i].tipo, redes[i].eap, b, c, redes[i].senha[0] ? "true" : "false");
    }
    if (j < sizeof(json)) {
        snprintf(json + j, sizeof(json) - j, "]}");
    }
    return responder_json(req, json);
}

static esp_err_t rota_scan(httpd_req_t *req)
{
    static wifi_ap_record_t vistas[SCAN_MAX];
    static char json[2048];
    char nome[80];
    wifi_scan_config_t sc = {0};
    uint16_t qt = SCAN_MAX;
    if (esp_wifi_scan_start(&sc, true) != ESP_OK || esp_wifi_scan_get_ap_records(&qt, vistas) != ESP_OK) {
        qt = 0;
    }
    size_t j = snprintf(json, sizeof(json), "[");
    for (int i = 0; i < qt && j < sizeof(json); i++) {
        if (vistas[i].ssid[0] == '\0') {
            continue;  // rede oculta
        }
        bool repetida = false;  // mesmo nome em varios roteadores: mostra uma vez (a mais forte)
        for (int k = 0; k < i; k++) {
            repetida |= strcmp((const char *)vistas[k].ssid, (const char *)vistas[i].ssid) == 0;
        }
        if (repetida) {
            continue;
        }
        bool enterprise = vistas[i].authmode == WIFI_AUTH_WPA2_ENTERPRISE ||
                          vistas[i].authmode == WIFI_AUTH_WPA3_ENTERPRISE ||
                          vistas[i].authmode == WIFI_AUTH_WPA2_WPA3_ENTERPRISE;
        json_texto(nome, sizeof(nome), (const char *)vistas[i].ssid);
        j += snprintf(json + j, sizeof(json) - j, "%s{\"ssid\":%s,\"rssi\":%d,\"enterprise\":%s,\"aberta\":%s}",
                      j > 1 ? "," : "", nome, vistas[i].rssi, enterprise ? "true" : "false",
                      vistas[i].authmode == WIFI_AUTH_OPEN ? "true" : "false");
    }
    if (j < sizeof(json)) {
        snprintf(json + j, sizeof(json) - j, "]");
    }
    return responder_json(req, json);
}

static esp_err_t rota_salvar(httpd_req_t *req)
{
    static char corpo[CORPO_MAX];
    if (ler_corpo(req, corpo, sizeof(corpo)) != ESP_OK) {
        return ESP_OK;
    }
    static rede_t r;
    memset(&r, 0, sizeof(r));
    char tipo[4] = "0", eap[4] = "0";
    if (!campo(corpo, "ssid", r.ssid, sizeof(r.ssid)) || r.ssid[0] == '\0') {
        return responder_resultado(req, false, "Informe o nome da rede (ate 32 caracteres).");
    }
    campo(corpo, "tipo", tipo, sizeof(tipo));
    campo(corpo, "eap", eap, sizeof(eap));
    r.tipo = atoi(tipo) == REDE_ENTERPRISE ? REDE_ENTERPRISE : REDE_PESSOAL;
    r.eap = (uint8_t)atoi(eap);
    if (r.eap > REDE_EAP_TTLS_PAP) {
        r.eap = REDE_EAP_AUTO;
    }
    if (!campo(corpo, "senha", r.senha, sizeof(r.senha))) {
        r.senha[0] = '\0';
    }
    if (strlen(r.senha) >= 64) {
        return responder_resultado(req, false, "Senha muito longa (maximo 63 caracteres).");
    }
    if (r.tipo == REDE_ENTERPRISE) {
        if (!campo(corpo, "usuario", r.usuario, sizeof(r.usuario)) || r.usuario[0] == '\0') {
            return responder_resultado(req, false, "Rede Enterprise: informe o usuario.");
        }
        if (!campo(corpo, "identidade", r.identidade, sizeof(r.identidade))) {
            r.identidade[0] = '\0';
        }
    } else if (r.senha[0] && strlen(r.senha) < 8) {
        return responder_resultado(req, false, "Senha de rede domestica tem pelo menos 8 caracteres.");
    }
    esp_err_t err = rede_cfg_salvar(&r);
    if (err == ESP_ERR_NO_MEM) {
        return responder_resultado(req, false, "Ja ha 5 redes salvas: remova uma antes.");
    }
    if (err != ESP_OK) {
        return responder_resultado(req, false, "Nao foi possivel salvar na memoria.");
    }
    return responder_resultado(req, true, "Rede salva.");
}

static esp_err_t rota_remover(httpd_req_t *req)
{
    static char corpo[CORPO_MAX];
    char ssid[33];
    if (ler_corpo(req, corpo, sizeof(corpo)) != ESP_OK) {
        return ESP_OK;
    }
    if (!campo(corpo, "ssid", ssid, sizeof(ssid))) {
        return responder_resultado(req, false, "Rede nao informada.");
    }
    bool ok = rede_cfg_remover(ssid) == ESP_OK;
    return responder_resultado(req, ok, ok ? "Rede removida." : "Rede nao encontrada.");
}

static esp_err_t rota_sair(httpd_req_t *req)
{
    responder_resultado(req, true, "Conectando...");
    rede_sair_config();  // a task do Wi-Fi fecha esta pagina em seguida
    return ESP_OK;
}

// Qualquer outro endereco (testes de "internet" do Android, iPhone e Windows): manda para a pagina
static esp_err_t rota_redirecionar(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" IP_PORTAL "/");
    return httpd_resp_send(req, NULL, 0);
}

// ---------------------------------------------------------------------------

esp_err_t portal_iniciar(void)
{
    if (servidor) {
        return ESP_OK;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.max_uri_handlers = 8;
    cfg.lru_purge_enable = true;  // celulares abrem varias conexoes: libera as antigas
    cfg.stack_size = 6144;
    esp_err_t err = httpd_start(&servidor, &cfg);
    if (err != ESP_OK) {
        servidor = NULL;
        return err;
    }
    const httpd_uri_t rotas[] = {
        {.uri = "/", .method = HTTP_GET, .handler = rota_pagina},
        {.uri = "/api/estado", .method = HTTP_GET, .handler = rota_estado},
        {.uri = "/api/scan", .method = HTTP_GET, .handler = rota_scan},
        {.uri = "/api/salvar", .method = HTTP_POST, .handler = rota_salvar},
        {.uri = "/api/remover", .method = HTTP_POST, .handler = rota_remover},
        {.uri = "/api/sair", .method = HTTP_POST, .handler = rota_sair},
        {.uri = "/*", .method = HTTP_GET, .handler = rota_redirecionar},
    };
    for (size_t i = 0; i < sizeof(rotas) / sizeof(rotas[0]); i++) {
        httpd_register_uri_handler(servidor, &rotas[i]);
    }

    dns_rodando = true;
    xTaskCreate(dns_task, "dns_task", 3072, NULL, 3, &dns_task_handle);
    ESP_LOGI(TAG, "Pagina aberta em http://" IP_PORTAL);
    return ESP_OK;
}

void portal_parar(void)
{
    dns_rodando = false;  // a task do DNS fecha sozinha em ate 1 s
    if (servidor) {
        // O pedido "sair" ainda pode estar terminando de responder
        vTaskDelay(pdMS_TO_TICKS(300));
        httpd_stop(servidor);
        servidor = NULL;
    }
    for (int i = 0; i < 20 && dns_task_handle; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
