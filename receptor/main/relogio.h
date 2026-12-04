#pragma once

// Relogio do receptor (hora UTC do ESP32), usado no "ts" de cada pacote e no nome do voo.
//
// Fontes, da melhor para a pior:
//   1. SNTP (internet), assim que o Wi-Fi conecta. Algumas redes bloqueiam o NTP.
//   2. Hora do GPS que vem dentro do pacote (precisao de ~1 s), enquanto o SNTP
//      nao sincronizou.
// Sem nenhuma das duas, relogio_valido() fica false.

#include <stdbool.h>
#include <stdint.h>

// Liga o SNTP. Pode chamar a qualquer momento (so tem efeito na primeira vez);
// o SNTP tenta sozinho sempre que houver rede.
void relogio_iniciar_sntp(void);

// Hora do GPS de um pacote recebido agora (segundos Unix, UTC). So acerta o
// relogio se o SNTP ainda nao sincronizou e a diferenca passar de 2 s.
void relogio_hora_gps(uint32_t unix_s);

bool relogio_valido(void);
bool relogio_sntp_ok(void);

// Hora atual em ms Unix (UTC). So faz sentido com relogio_valido().
int64_t relogio_agora_ms(void);

// Tempo desde o boot em ms (nao depende do relogio)
int64_t relogio_uptime_ms(void);
