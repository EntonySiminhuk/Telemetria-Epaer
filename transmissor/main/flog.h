#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "imu.h"
#include "gps_filtro.h"

// Log em flash: grava na particao "flog" (partitions.csv) o que o LoRa nao
// consegue levar por causa da taxa. Formato em flog_formato.h; para ler no PC
// veja ferramentas/decodifica_log.py e o README.
//
// As tasks dos sensores so COPIAM o registro para um buffer na RAM (rapido,
// sem tocar na flash). Uma task de baixa prioridade (flog_task) grava o buffer
// na flash a cada FLOG_FLUSH_MS, entao no maximo ~0,2 s de dados se perdem se a
// placa for desligada de repente.
//
// A flash NAO e apagada pelo firmware (apagar para um setor leva dezenas de ms
// e travaria a leitura do GPS durante o voo). Apague no solo, depois de baixar
// os dados:  esptool --chip esp32s3 erase_region <offset> <tamanho>  (veja o README).
// Cada ligacao grava uma NOVA sessao depois das anteriores.

#define FLOG_ATIVO            1        // 0 desliga o log
#define FLOG_LABEL            "flog"   // nome da particao em partitions.csv
#define FLOG_RING_BYTES       8192     // buffer na RAM (~2,3 s de dados)
#define FLOG_STAGE_BYTES      2048     // maximo gravado de uma vez na flash
#define FLOG_FLUSH_MS         200      // intervalo entre gravacoes
#define FLOG_APAGAR_SE_CHEIO  0        // 1 = se a particao estiver cheia no boot, APAGA TUDO
                                       //     (~1 min de espera, perde os dados antigos)

// Acha o fim dos dados ja gravados, comeca uma sessao nova e cria a flog_task.
// Leva ~1 a 3 s (le a particao inteira). Chame no inicio do app_main.
// Retorna erro se nao ha particao ou se ela esta cheia: o resto do firmware
// continua funcionando, so sem log.
esp_err_t flog_iniciar(void);

// Estas funcoes nao bloqueiam e podem ser chamadas de qualquer task.
void flog_imu(const imu_estado_t *e);                 // 100 Hz
void flog_baro(const imu_estado_t *e);                // quando o BMP280 e lido
void flog_gps(const gps_leitura_t *l, int motivo);    // cada epoca (motivo = gps_motivo_t)
void flog_tx(uint16_t seq);                           // cada pacote LoRa enviado

// Porcentagem da particao usada (0..100), ou -1 se o log nao esta disponivel
int flog_percentual(void);
bool flog_cheio(void);
