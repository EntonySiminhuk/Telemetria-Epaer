#pragma once

// Fila de envio para a AWS: todo pacote recebido entra aqui e so sai quando a AWS
// confirma (nuvem.c chama fila_confirmar).
//
// Cada pacote recebe um numero n (0, 1, 2, ...) que nunca se repete.
//   [cauda, cabeca)  pacotes ainda nao confirmados pela AWS
//
// Com o cartao microSD (modulo SPI azul de 6 pinos):
//   - todo pacote e gravado no cartao em /sd/fila/NNNNNNNN.BIN, 2000 pacotes por
//     arquivo (~7 min), registros de 96 bytes com CRC. Gravacao a cada pacote e
//     fsync a cada 1 s: uma queda de energia perde no maximo ~1 s.
//   - a posicao da cauda fica em /sd/fila/CURSOR.BIN (salva a cada 5 s). Depois de
//     reiniciar, o envio continua dali (no maximo ~5 s reenviados: a chave voo + ts
//     no DynamoDB evita duplicar).
//   - um arquivo e apagado quando todos os pacotes dele foram confirmados.
//   - os ultimos 256 pacotes tambem ficam na RAM: ao vivo, o envio nao le o cartao.
//
// Sem cartao (ou se ele falhar), a fila fica so na RAM: 256 pacotes (~56 s); se
// encher, os mais antigos sao descartados.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "pacote.h"

#define FILA_VOO_MAX 32

// Registro gravado no cartao (96 bytes, little-endian)
typedef struct __attribute__((packed)) {
    uint16_t marca;            // FILA_MARCA
    uint8_t  formato;          // FILA_FORMATO
    uint8_t  pacote[sizeof(pacote_t)];
    int16_t  rssi;             // dBm
    float    snr;              // dB
    int64_t  ts_ms;            // hora (Unix, ms) em que chegou; 0 = relogio sem hora
    uint32_t uptime_ms;        // ms desde o boot em que chegou (para calcular o ts depois)
    uint16_t boot;             // id aleatorio do boot: uptime de outro boot nao serve
    char     voo[FILA_VOO_MAX];
    uint8_t  reservado[4];
    uint32_t crc;              // CRC32 de todos os bytes anteriores
} registro_t;

_Static_assert(sizeof(registro_t) == 96, "registro_t deve ter 96 bytes");

typedef enum {
    FILA_OK,
    FILA_CORROMPIDO,     // registro ilegivel (CRC errado, arquivo faltando): pular
    FILA_INDISPONIVEL,   // fora da fila ou cartao ocupado: tentar depois
} fila_leitura_t;

// Monta o cartao e recupera a fila gravada (ou fica so na RAM se nao houver cartao)
esp_err_t fila_iniciar(void);

// Id aleatorio deste boot (vai em registro_t.boot)
uint16_t fila_boot(void);

// Coloca um registro no fim da fila (preenche marca, formato e crc). Chamado pela
// tarefa de recepcao: nunca espera o cartao.
void fila_acrescentar(registro_t *r);

uint32_t fila_cauda(void);
uint32_t fila_cabeca(void);

// Le o registro n (cauda <= n < cabeca): da RAM se ainda estiver la, senao do cartao
fila_leitura_t fila_ler(uint32_t n, registro_t *r);

// Todos os registros antes de nova_cauda foram confirmados pela AWS
void fila_confirmar(uint32_t nova_cauda);

// Pacotes descartados (fila cheia) desde o boot
unsigned fila_descartados(void);

// true: fila no cartao; false: so na RAM
bool fila_no_sd(void);

// Texto curto para o display, ate 21 colunas: "SD: 123 na fila", "SD: sem cartao"...
void fila_texto(char *buf, size_t tam);
