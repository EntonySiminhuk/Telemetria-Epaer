#pragma once

// Pagina de configuracao do Wi-Fi (modo de configuracao do rede.c).
// Servidor web em http://192.168.4.1 + um DNS que responde 192.168.4.1 para
// qualquer nome: o celular detecta "rede com login" e abre a pagina sozinho.
//
// Rotas:
//   GET  /             pagina (portal.html)
//   GET  /api/estado   redes salvas (sem senhas), rede atual e ultima tentativa
//   GET  /api/scan     redes ao alcance
//   POST /api/salvar   ssid, tipo, eap, usuario, identidade, senha (form-urlencoded)
//   POST /api/remover  ssid
//   POST /api/sair     fecha a pagina e conecta
//   qualquer outra     redireciona para /

#include "esp_err.h"

esp_err_t portal_iniciar(void);
void portal_parar(void);
