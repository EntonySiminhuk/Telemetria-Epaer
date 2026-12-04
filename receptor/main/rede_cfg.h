#pragma once

// Redes Wi-Fi salvas na NVS (memoria interna, nao se perde ao desligar).
// Ate REDE_MAX redes: ao ligar, o receptor conecta na mais forte que estiver ao alcance.
//
// As senhas ficam em texto puro na NVS: quem tiver a placa na mao consegue le-las
// com o esptool. Para o projeto isso e aceitavel; com dados sensiveis, ative a
// criptografia de flash/NVS do ESP-IDF.

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define REDE_MAX  5

typedef enum {
    REDE_PESSOAL = 0,    // domestica: WPA/WPA2/WPA3 com senha (ou aberta, senha vazia)
    REDE_ENTERPRISE = 1, // WPA2-Enterprise (eduroam, rede de estudante): usuario + senha
} rede_tipo_t;

// Metodo da rede Enterprise. O metodo externo (PEAP ou TTLS) e combinado com o
// servidor sozinho; isto escolhe so a fase 2 do TTLS.
typedef enum {
    REDE_EAP_AUTO = 0,          // PEAP / MSCHAPv2 (o mais comum, inclusive no eduroam)
    REDE_EAP_TTLS_MSCHAPV2 = 1,
    REDE_EAP_TTLS_PAP = 2,
} rede_eap_t;

typedef struct {
    char    ssid[33];
    uint8_t tipo;           // rede_tipo_t
    uint8_t eap;            // rede_eap_t (so Enterprise)
    char    usuario[65];    // so Enterprise (ex.: RA@alunos.utfpr.edu.br)
    char    identidade[65]; // so Enterprise, opcional: identidade externa (anonima); vazio = usuario
    char    senha[65];
} rede_t;

// Inicia a NVS (apaga e recria se a particao estiver com formato antigo)
esp_err_t rede_cfg_iniciar(void);

// Copia as redes salvas para `redes` (REDE_MAX posicoes). Devolve quantas ha.
int rede_cfg_listar(rede_t *redes);

// Adiciona a rede, ou substitui a de mesmo SSID. Senha vazia numa rede que ja
// existe mantem a senha antiga (editar sem redigitar). Erro se ja houver REDE_MAX.
esp_err_t rede_cfg_salvar(const rede_t *rede);

esp_err_t rede_cfg_remover(const char *ssid);
