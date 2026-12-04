#pragma once

// Id do voo de cada pacote (campo "voo" no JSON; junto com "ts" e a chave no DynamoDB).
// Mesmas regras da ponte da serial (nuvem/ponte_serial.py):
//
//   - O nome e a data e hora (Brasilia) do primeiro pacote: "2026-12-02_16h01".
//     Usa a hora do GPS do pacote; sem ela, o relogio do receptor (SNTP). Sem nenhum
//     dos dois (logo depois de ligar, com o GPS sem satelites e o Wi-Fi ainda
//     conectando), o nome e provisorio, "sem-hora_N", e vira o da hora do primeiro
//     pacote assim que o relogio acertar. voo_resolver corrige os pacotes da fila.
//   - Transmissor reiniciado (contador volta para tras) comeca um voo novo, porque
//     o zero da altura mudou. Mesmo nome do anterior (reinicio no mesmo minuto): "_r1", "_r2"...
//   - Receptor reiniciado no meio do voo (queda de energia, cabo USB): continua o
//     mesmo voo se o contador seguiu em frente e faz menos de 15 min. O estado fica
//     salvo na NVS a cada 10 s.

#include <stddef.h>
#include "telemetria.h"

#define VOO_MAX 32

// Carrega o voo salvo na NVS (chamar depois do nvs_flash_init, feito em rede_iniciar)
void voo_iniciar(void);

// Id do voo deste pacote (copiado em dst). Chamado pela tarefa de recepcao.
void voo_para(const telemetria_t *t, char *dst, size_t tam);

// Troca, em voo, um nome provisorio deste boot ("sem-hora_N") pelo definitivo, se o
// relogio ja acertou. Chamado pelo envio antes de publicar cada pacote da fila.
void voo_resolver(char *voo, size_t tam);
