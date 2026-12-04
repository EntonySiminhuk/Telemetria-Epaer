#pragma once

// Wi-Fi do receptor: conecta sozinho numa das redes salvas (domestica ou
// Enterprise) e reconecta quando cai. Segurar o botao PRG por 3 s abre o modo de
// configuracao: o receptor cria a rede "Epaer-Receptor-XXXX" e a pagina em
// http://192.168.4.1 (portal.c) para cadastrar as redes pelo celular.
//
// Nada aqui bloqueia a recepcao LoRa: tudo roda em tasks proprias.

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

typedef enum {
    REDE_INICIANDO,
    REDE_SEM_CONFIG,     // nenhuma rede salva
    REDE_PROCURANDO,     // procurando as redes salvas
    REDE_CONECTANDO,
    REDE_CONECTADA,      // com IP
    REDE_CONFIG,         // modo de configuracao (pagina aberta)
} rede_estado_t;

// Inicia NVS, Wi-Fi, a task de conexao e a do botao PRG
esp_err_t rede_iniciar(void);

rede_estado_t rede_estado(void);
bool rede_conectada(void);
bool rede_em_config(void);

// Texto curto do estado para o display (cabe em 21 colunas), ex.: "WiFi: eduroam"
void rede_linha_status(char *buf, size_t tam);

// Nome e senha da rede criada no modo de configuracao (para o display e a pagina)
const char *rede_ap_ssid(void);
const char *rede_ap_senha(void);

// SSID conectado agora ("" se nenhum) e o resultado da ultima tentativa
void rede_ssid_atual(char *buf, size_t tam);
void rede_ultimo_erro(char *buf, size_t tam);

// Pedidos (podem ser chamados de qualquer task)
void rede_entrar_config(void);
void rede_sair_config(void);
