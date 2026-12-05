#include "fila.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "relogio.h"
#include "sdmmc_cmd.h"

static const char *TAG = "FILA";

// Modulo microSD (SPI) ligado nos pinos livres do conector da Heltec V3.
// O SPI2 e do radio LoRa; o cartao usa o SPI3, sozinho.
#define SD_HOST       SPI3_HOST
#define SD_PINO_CS    4
#define SD_PINO_SCK   5
#define SD_PINO_MOSI  6
#define SD_PINO_MISO  7
#define SD_FREQ_KHZ   10000   // 10 MHz: folga para os fios do modulo

#define PONTO         "/sd"
#define PASTA         "/sd/fila"
#define ARQ_CURSOR    "/sd/fila/CURSOR.BIN"

#define RAM_MAX         384     // ultimos pacotes na RAM (~84 s, 36 kB)
#define SEG_MAX         2000    // pacotes por arquivo (~7 min, 192 kB)
#define GRAVAR_APOS_MS  60000   // pacote nao confirmado ha 1 min vai para o cartao
#define GRAVAR_CHEIA    (RAM_MAX * 3 / 4)   // ou antes, se a RAM estiver quase cheia
#define CURSOR_MS       10000   // salva a cauda a cada 10 s (so com pacotes guardados)
#define BUF_ESCRITA     4096    // buffer do arquivo: o bloco vai em pedacos de 4 kB

// Flash (particao "fila"): pacote nao confirmado ha 2 s e gravado na hora
#define FL_SUBTIPO      0x41
#define FL_NOME         "fila"
#define FL_SETOR        4096
#define FL_POR_SETOR    (FL_SETOR / TAM)                  // 42 pacotes por setor
#define FL_SETORES_CUR  2                                 // 2 ultimos setores: cursor
#define FL_CUR_POR_SETOR 336                              // cursores por setor (cabem em `lote`)
#define FLASH_APOS_MS   2000

#define FILA_MARCA    0xEA51
#define FILA_FORMATO  2         // 2: registro guarda o proprio n
#define CURSOR_MARCA  0x43555253u   // "CURS"
#define TAM           sizeof(registro_t)
#define TAM_SEM_CRC   offsetof(registro_t, crc)

typedef struct {
    uint32_t marca;
    uint32_t cauda;
    uint32_t crc;
} cursor_t;

typedef enum { SD_SEM_CARTAO, SD_OK, SD_FALHOU } estado_sd_t;

// Protegidos por `trava` (operacoes rapidas, sem cartao nem flash):
static registro_t ram[RAM_MAX];   // registro n em ram[n % RAM_MAX], para n >= cabeca - RAM_MAX
static uint32_t cauda, cabeca;
// Cartao: todo n < gravado esta no cartao, ou foi confirmado antes de precisar ir para
// la, ou se perdeu.
static uint32_t gravado;
// Flash: todo n < no_flash esta na flash, ou foi confirmado antes de precisar ir para
// la, ou se perdeu. O que nao esta na RAM e anterior a fronteira() (veja abaixo).
static uint32_t no_flash;
static uint32_t inicio_ram;       // primeiro n deste boot: os anteriores nao estao na RAM
static volatile estado_sd_t estado = SD_SEM_CARTAO;
static volatile bool flash_ok;
static unsigned descartados;
static SemaphoreHandle_t trava;

// Protegidos por `trava_sd` (arquivos no cartao). Ordem: trava_sd antes de trava.
static SemaphoreHandle_t trava_sd;
static sdmmc_card_t *cartao;
static FILE *f_escrita;
static uint32_t seg_escrita = UINT32_MAX;
static uint32_t proximo_escrita = UINT32_MAX;   // n na posicao atual de f_escrita
static FILE *f_leitura;
static uint32_t seg_leitura = UINT32_MAX;
static uint32_t seg_min;          // menor arquivo que pode existir
static bool arquivos_existem;     // ha pacotes da fila no cartao
static uint32_t cursor_salvo;

// Flash: so a fila_task grava (e fila_iniciar, antes dela existir). Leituras de
// qualquer tarefa: o registro tem o proprio n e CRC.
static const esp_partition_t *part;
static uint32_t fl_setores;           // setores de pacotes
static uint32_t fl_cap;               // pacotes que cabem: fl_setores * FL_POR_SETOR
static uint32_t fl_aberto = UINT32_MAX;   // setor (n / FL_POR_SETOR) ja apagado para gravar
static uint32_t fl_cursor_salvo;
static bool fl_tem_cursor;
static uint32_t fl_cur_pos;           // proxima posicao no log do cursor
// Um setor de pacotes (gravacao e leitura no boot). Alinhado: tambem e lido como cursor_t.
static registro_t lote[FL_POR_SETOR] __attribute__((aligned(4)));
_Static_assert(FL_CUR_POR_SETOR * sizeof(cursor_t) <= sizeof(lote), "cursores nao cabem em lote");

static uint16_t boot_id;

static uint32_t crc_de(const void *p, size_t n)
{
    return esp_rom_crc32_le(0, p, n);
}

static void caminho(uint32_t seg, char *buf, size_t tam)
{
    snprintf(buf, tam, PASTA "/%08lu.BIN", (unsigned long)seg);
}

// O n confere: um buraco no arquivo (pacote que nao foi gravado) pode conter lixo
// antigo do cartao, ate um registro inteiro de outro arquivo; na flash, o mesmo lugar
// guarda o pacote n, n - fl_cap, n - 2*fl_cap...
static bool registro_valido(const registro_t *r, uint32_t n)
{
    return r->marca == FILA_MARCA && r->formato == FILA_FORMATO && r->n == n &&
           r->crc == crc_de(r, TAM_SEM_CRC);
}

static uint32_t maior(uint32_t a, uint32_t b)
{
    return a > b ? a : b;
}

// (chamar com trava) n ainda esta na RAM?
static bool na_ram(uint32_t n)
{
    return cabeca - n <= RAM_MAX && n >= inicio_ram && n < cabeca;
}

// (chamar com trava) primeiro n deste boot que ainda esta na RAM
static uint32_t min_ram(void)
{
    return cabeca - inicio_ram > RAM_MAX ? cabeca - RAM_MAX : inicio_ram;
}

// (chamar com trava) todo n >= cauda que nao esta na RAM e menor que isto
static uint32_t fronteira(void)
{
    uint32_t f = cauda;
    if (estado == SD_OK) {
        f = maior(f, gravado);
    }
    if (flash_ok) {
        f = maior(f, no_flash);
    }
    return f;
}

// ---------------------------------------------------------------------------
// Flash
// ---------------------------------------------------------------------------

static size_t endereco(uint32_t n)
{
    uint32_t setor = (n / FL_POR_SETOR) % fl_setores;
    return (size_t)setor * FL_SETOR + (n % FL_POR_SETOR) * TAM;
}

static size_t endereco_cursor(uint32_t pos)
{
    return (size_t)(fl_setores + pos / FL_CUR_POR_SETOR) * FL_SETOR +
           (pos % FL_CUR_POR_SETOR) * sizeof(cursor_t);
}

// Erro na flash (nao deve acontecer): segue com o cartao e a RAM
static void falha_flash(const char *onde, esp_err_t err)
{
    if (!flash_ok) {
        return;
    }
    ESP_LOGE(TAG, "Erro na flash (%s: %s). Seguindo sem a flash ate reiniciar.",
             onde, esp_err_to_name(err));
    xSemaphoreTake(trava, portMAX_DELAY);
    flash_ok = false;
    // O que so estava na flash se perdeu; o que esta na RAM continua
    uint32_t m = min_ram();
    if (estado == SD_OK) {
        gravado = maior(gravado, m);
    } else if (cauda < m) {
        cauda = m;
    }
    xSemaphoreGive(trava);
}

static bool fl_ler(uint32_t n, registro_t *r)
{
    return esp_partition_read(part, endereco(n), r, TAM) == ESP_OK && registro_valido(r, n);
}

// Grava qtd registros a partir de n0, todos no mesmo setor. O primeiro pacote de um
// setor apaga o setor, que guardava os pacotes de uma volta atras (n - fl_cap).
static bool fl_gravar(uint32_t n0, const registro_t *regs, unsigned qtd)
{
    uint32_t setor = n0 / FL_POR_SETOR;
    if (setor != fl_aberto) {
        // Pacotes de uma volta atras que vao ser apagados (~40 min): se a AWS ainda
        // nao confirmou e eles nao estao no cartao, se perdem
        uint32_t fim_volta = setor * FL_POR_SETOR + FL_POR_SETOR;
        if (fim_volta > fl_cap) {
            uint32_t lim = fim_volta - fl_cap;
            xSemaphoreTake(trava, portMAX_DELAY);
            if (estado == SD_OK) {
                // gravar_bloco pula o que nao conseguir ler
            } else if (cauda < lim) {
                descartados += lim - cauda;
                cauda = lim;
            }
            xSemaphoreGive(trava);
        }
        esp_err_t err = esp_partition_erase_range(part, (size_t)(setor % fl_setores) * FL_SETOR,
                                                  FL_SETOR);
        if (err != ESP_OK) {
            falha_flash("apagar", err);
            return false;
        }
        fl_aberto = setor;
    }
    esp_err_t err = esp_partition_write(part, endereco(n0), regs, qtd * TAM);
    if (err != ESP_OK) {
        falha_flash("gravar", err);
        return false;
    }
    return true;
}

// Log do cursor nos 2 ultimos setores: so cresce, o maior valido e o atual
static void fl_salvar_cursor(uint32_t c)
{
    if (fl_cur_pos % FL_CUR_POR_SETOR == 0) {
        esp_err_t err = esp_partition_erase_range(part, endereco_cursor(fl_cur_pos), FL_SETOR);
        if (err != ESP_OK) {
            falha_flash("apagar cursor", err);
            return;
        }
    }
    cursor_t cur = {.marca = CURSOR_MARCA, .cauda = c};
    cur.crc = crc_de(&cur, offsetof(cursor_t, crc));
    esp_err_t err = esp_partition_write(part, endereco_cursor(fl_cur_pos), &cur, sizeof(cur));
    if (err != ESP_OK) {
        falha_flash("gravar cursor", err);
        return;
    }
    fl_cur_pos = (fl_cur_pos + 1) % (FL_SETORES_CUR * FL_CUR_POR_SETOR);
    fl_cursor_salvo = c;
    fl_tem_cursor = true;
}

static void fl_ler_cursor(void)
{
    int setor_max = -1;
    for (uint32_t s = 0; s < FL_SETORES_CUR; s++) {
        if (esp_partition_read(part, (size_t)(fl_setores + s) * FL_SETOR, lote,
                               FL_CUR_POR_SETOR * sizeof(cursor_t)) != ESP_OK) {
            continue;
        }
        const cursor_t *cur = (const cursor_t *)lote;
        for (uint32_t i = 0; i < FL_CUR_POR_SETOR; i++) {
            if (cur[i].marca == CURSOR_MARCA && cur[i].crc == crc_de(&cur[i], offsetof(cursor_t, crc)) &&
                (!fl_tem_cursor || cur[i].cauda > fl_cursor_salvo)) {
                fl_cursor_salvo = cur[i].cauda;
                fl_tem_cursor = true;
                setor_max = (int)s;
            }
        }
    }
    // Continua no outro setor (que sera apagado): o cursor atual fica onde esta
    fl_cur_pos = setor_max == 0 ? FL_CUR_POR_SETOR : 0;
}

// Encontra os pacotes guardados na flash: o maior n valido (max) e, entre os que
// ainda esperam envio (n >= cursor), o menor (min). Devolve quantos esperam envio.
static uint32_t fl_varrer(uint32_t *min, uint32_t *max, bool *tem_algum)
{
    *tem_algum = false;
    *max = 0;
    for (int passo = 0; passo < 2; passo++) {
        uint32_t limite = 0, qtd = 0;
        if (passo == 1) {
            if (!*tem_algum) {
                return 0;
            }
            limite = fl_tem_cursor ? fl_cursor_salvo : 0;
            if (*max + 1 > fl_cap) {
                limite = maior(limite, *max + 1 - fl_cap);
            }
            *min = UINT32_MAX;
        }
        for (uint32_t s = 0; s < fl_setores; s++) {
            if (esp_partition_read(part, (size_t)s * FL_SETOR, lote, sizeof(lote)) != ESP_OK) {
                continue;
            }
            for (uint32_t i = 0; i < FL_POR_SETOR; i++) {
                const registro_t *r = &lote[i];
                if (r->marca != FILA_MARCA || (r->n / FL_POR_SETOR) % fl_setores != s ||
                    r->n % FL_POR_SETOR != i || !registro_valido(r, r->n)) {
                    continue;
                }
                if (passo == 0) {
                    if (!*tem_algum || r->n > *max) {
                        *max = r->n;
                    }
                    *tem_algum = true;
                } else if (r->n >= limite) {
                    qtd++;
                    if (r->n < *min) {
                        *min = r->n;
                    }
                }
            }
        }
        if (passo == 1) {
            return qtd;
        }
    }
    return 0;
}

static bool fl_iniciar(void)
{
    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)FL_SUBTIPO,
                                    FL_NOME);
    if (part == NULL || part->size / FL_SETOR <= FL_SETORES_CUR + 1) {
        ESP_LOGW(TAG, "Sem a particao \"fila\" na flash (tabela de particoes antiga?)");
        return false;
    }
    fl_setores = part->size / FL_SETOR - FL_SETORES_CUR;
    fl_cap = fl_setores * FL_POR_SETOR;
    fl_ler_cursor();
    return true;
}

// Gravacao na flash: o que a AWS nao confirmou em 2 s (e ainda nao esta no cartao)
static void gravar_flash(void)
{
    while (flash_ok) {
        xSemaphoreTake(trava, portMAX_DELAY);
        uint32_t ini = fronteira();
        uint32_t agora = (uint32_t)relogio_uptime_ms();
        unsigned qtd = 0;
        for (uint32_t n = ini; n < cabeca && na_ram(n) && qtd < FL_POR_SETOR; n++) {
            if (n != ini && n % FL_POR_SETOR == 0) {
                break;   // proximo setor: proxima volta do laco
            }
            if (agora - ram[n % RAM_MAX].uptime_ms < FLASH_APOS_MS) {
                break;
            }
            lote[qtd++] = ram[n % RAM_MAX];
        }
        xSemaphoreGive(trava);
        if (qtd == 0 || !fl_gravar(ini, lote, qtd)) {
            return;
        }
        xSemaphoreTake(trava, portMAX_DELAY);
        no_flash = maior(no_flash, ini + qtd);
        xSemaphoreGive(trava);
    }
}

// Registro n que nao esta no cartao: da RAM ou da flash
static bool obter(uint32_t n, registro_t *r)
{
    xSemaphoreTake(trava, portMAX_DELAY);
    bool ram_ok = na_ram(n);
    if (ram_ok) {
        *r = ram[n % RAM_MAX];
    }
    xSemaphoreGive(trava);
    return ram_ok || (flash_ok && fl_ler(n, r));
}

// ---------------------------------------------------------------------------
// Cartao (chamar com trava_sd)
// ---------------------------------------------------------------------------

static void fechar(FILE **f)
{
    if (*f) {
        fclose(*f);
        *f = NULL;
    }
}

// Cartao com erro (removido, mal encaixado): segue com a flash e a RAM ate reiniciar.
// O que ja estava no cartao fica la e e enviado no proximo boot com o cartao bom.
static void falha_sd(const char *onde)
{
    if (estado != SD_OK) {
        return;
    }
    ESP_LOGE(TAG, "Erro no cartao (%s). Seguindo sem o cartao ate reiniciar.", onde);
    fechar(&f_escrita);
    fechar(&f_leitura);
    seg_escrita = seg_leitura = UINT32_MAX;
    esp_vfs_fat_sdcard_unmount(PONTO, cartao);

    xSemaphoreTake(trava, portMAX_DELAY);
    estado = SD_FALHOU;
    if (flash_ok) {
        // O que estava no cartao pode estar tambem na flash (le de la; o que nao
        // estiver e pulado). Mais antigo que uma volta da flash, nao esta.
        no_flash = maior(no_flash, gravado);
        if (cabeca - cauda > fl_cap) {
            cauda = cabeca - fl_cap;
        }
    } else {
        // O que so estava no cartao nao e mais acessivel neste boot
        uint32_t m = min_ram();
        if (cauda < m) {
            cauda = m;
        }
    }
    xSemaphoreGive(trava);
}

static bool fechar_escrita(void)
{
    if (f_escrita == NULL) {
        return true;
    }
    bool ok = fflush(f_escrita) == 0 && fsync(fileno(f_escrita)) == 0;
    fechar(&f_escrita);
    seg_escrita = proximo_escrita = UINT32_MAX;
    if (!ok) {
        falha_sd("fechar arquivo");
    }
    return ok;
}

static bool gravar(uint32_t n, const registro_t *r)
{
    uint32_t seg = n / SEG_MAX;
    if (seg != seg_escrita) {
        if (!fechar_escrita()) {
            return false;
        }
        if (seg == seg_leitura) {
            fechar(&f_leitura);
            seg_leitura = UINT32_MAX;
        }
        char p[32];
        caminho(seg, p, sizeof(p));
        f_escrita = fopen(p, "r+b");
        if (f_escrita == NULL) {
            f_escrita = fopen(p, "w+b");
        }
        if (f_escrita == NULL) {
            falha_sd("criar arquivo");
            return false;
        }
        setvbuf(f_escrita, NULL, _IOFBF, BUF_ESCRITA);
        seg_escrita = seg;
        proximo_escrita = UINT32_MAX;
        if (!arquivos_existem) {
            arquivos_existem = true;
            seg_min = seg;
        }
    }
    // Pacotes em sequencia: sem fseek (que esvaziaria o buffer a cada registro)
    if (n != proximo_escrita && fseek(f_escrita, (long)(n % SEG_MAX) * TAM, SEEK_SET) != 0) {
        falha_sd("gravar");
        return false;
    }
    if (fwrite(r, TAM, 1, f_escrita) != 1) {
        falha_sd("gravar");
        return false;
    }
    proximo_escrita = n + 1;
    return true;
}

static bool sincronizar(void)
{
    if (f_escrita && (fflush(f_escrita) != 0 || fsync(fileno(f_escrita)) != 0)) {
        falha_sd("gravar");
        return false;
    }
    return estado == SD_OK;
}

static void salvar_cursor(uint32_t c)
{
    cursor_t cur = {.marca = CURSOR_MARCA, .cauda = c};
    cur.crc = crc_de(&cur, offsetof(cursor_t, crc));
    FILE *f = fopen(ARQ_CURSOR, "wb");
    if (f == NULL) {
        falha_sd("salvar cursor");
        return;
    }
    bool ok = fwrite(&cur, sizeof(cur), 1, f) == 1 && fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    if (!ok) {
        falha_sd("salvar cursor");
        return;
    }
    cursor_salvo = c;
}

static bool ler_cursor(uint32_t *c)
{
    FILE *f = fopen(ARQ_CURSOR, "rb");
    if (f == NULL) {
        return false;
    }
    cursor_t cur;
    bool ok = fread(&cur, sizeof(cur), 1, f) == 1 && cur.marca == CURSOR_MARCA &&
              cur.crc == crc_de(&cur, offsetof(cursor_t, crc));
    fclose(f);
    if (ok) {
        *c = cur.cauda;
    }
    return ok;
}

// Apaga os arquivos em que tudo o que foi gravado ja foi confirmado.
// Chamar com o cursor ja salvo com c: assim, sem arquivos, o proximo boot comeca a
// numerar depois de tudo o que ja foi gravado (o n nunca se repete no cartao).
static void apagar_enviados(uint32_t c, uint32_t g)
{
    if (!arquivos_existem || g == 0) {
        return;
    }
    uint32_t ultimo = (g - 1) / SEG_MAX;   // ultimo arquivo com algo gravado
    while (seg_min <= ultimo) {
        uint32_t fim = (seg_min + 1) * SEG_MAX;
        if (fim > g) {
            fim = g;
        }
        if (fim > c) {
            break;   // ainda tem pacote nao confirmado neste arquivo
        }
        if (seg_min == seg_escrita && !fechar_escrita()) {
            return;
        }
        if (seg_min == seg_leitura) {
            fechar(&f_leitura);
            seg_leitura = UINT32_MAX;
        }
        char p[32];
        caminho(seg_min, p, sizeof(p));
        if (unlink(p) == 0) {
            ESP_LOGI(TAG, "Arquivo %08lu.BIN enviado por completo: apagado", (unsigned long)seg_min);
        }
        seg_min++;
    }
    if (seg_min > ultimo) {
        arquivos_existem = false;
        ESP_LOGI(TAG, "Tudo o que estava no cartao foi enviado");
    }
}

// Nome "00000012.BIN" -> 12. false para outros arquivos (CURSOR.BIN etc.)
static bool numero_do_arquivo(const char *nome, uint32_t *seg)
{
    if (strlen(nome) != 12 || strcasecmp(nome + 8, ".BIN") != 0) {
        return false;
    }
    for (int i = 0; i < 8; i++) {
        if (nome[i] < '0' || nome[i] > '9') {
            return false;
        }
    }
    *seg = (uint32_t)strtoul(nome, NULL, 10);
    return true;
}

// Depois de montar: descobre o que ficou gravado (inclusive depois de uma queda de energia)
static void recuperar(void)
{
    mkdir(PASTA, 0777);   // ja existir nao e erro

    uint32_t min = UINT32_MAX, max = 0, arquivos = 0;
    DIR *d = opendir(PASTA);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            uint32_t seg;
            if (numero_do_arquivo(e->d_name, &seg)) {
                min = seg < min ? seg : min;
                max = seg > max ? seg : max;
                arquivos++;
            }
        }
        closedir(d);
    }

    uint32_t cur = 0;
    bool tem_cursor = ler_cursor(&cur);

    if (arquivos == 0) {
        // Fila vazia: comeca num arquivo novo, depois do ultimo numero usado
        uint32_t inicio = tem_cursor ? ((cur + SEG_MAX - 1) / SEG_MAX) * SEG_MAX : 0;
        cabeca = cauda = gravado = inicio;
        seg_min = inicio / SEG_MAX;
        arquivos_existem = false;
    } else {
        char p[32];
        caminho(max, p, sizeof(p));
        struct stat st;
        uint32_t nrec = 0;
        if (stat(p, &st) == 0) {
            nrec = st.st_size / TAM;   // registro pela metade (queda de energia) e regravado
        }
        if (nrec > SEG_MAX) {
            nrec = SEG_MAX;
        }
        // O ultimo registro inteiro pode ter ficado com lixo na queda de energia
        if (nrec > 0) {
            FILE *f = fopen(p, "rb");
            registro_t r;
            uint32_t n = max * SEG_MAX + nrec - 1;
            if (f == NULL || fseek(f, (long)(nrec - 1) * TAM, SEEK_SET) != 0 ||
                fread(&r, TAM, 1, f) != 1 || !registro_valido(&r, n)) {
                nrec--;
            }
            if (f) {
                fclose(f);
            }
        }
        cabeca = gravado = max * SEG_MAX + nrec;
        seg_min = min;
        arquivos_existem = true;
        uint32_t primeiro = min * SEG_MAX;
        if (tem_cursor && cur >= primeiro) {
            cauda = cur <= cabeca ? cur : cabeca;
        } else {
            cauda = primeiro;   // sem cursor: reenvia tudo o que esta no cartao
        }
    }
    cursor_salvo = tem_cursor ? cur : UINT32_MAX;
}

// Depois de recuperar: salva o cursor e apaga o que ja foi enviado
static void arrumar_cartao(void)
{
    if (arquivos_existem && cursor_salvo != cauda) {
        salvar_cursor(cauda);   // apagar_enviados precisa do cursor em dia
    }
    if (estado == SD_OK && cursor_salvo == cauda) {
        apagar_enviados(cauda, gravado);
    }
}

static esp_err_t montar(void)
{
    spi_bus_config_t bus = {
        .mosi_io_num = SD_PINO_MOSI,
        .miso_io_num = SD_PINO_MISO,
        .sclk_io_num = SD_PINO_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };
    esp_err_t err = spi_bus_initialize(SD_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        return err;
    }
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SD_HOST;
    host.max_freq_khz = SD_FREQ_KHZ;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = SD_HOST;
    slot.gpio_cs = SD_PINO_CS;
    // Nunca formata sozinho: o cartao pode ter outros arquivos. Use um cartao FAT32.
    esp_vfs_fat_mount_config_t cfg = {
        .format_if_mount_failed = false,
        .max_files = 4,
        .allocation_unit_size = 16 * 1024,
    };
    err = esp_vfs_fat_sdspi_mount(PONTO, &host, &slot, &cfg, &cartao);
    if (err != ESP_OK) {
        spi_bus_free(SD_HOST);
        return err;
    }
    ESP_LOGI(TAG, "Cartao montado: %s, %llu MB", cartao->cid.name,
             ((unsigned long long)cartao->csd.capacity * cartao->csd.sector_size) / (1024 * 1024));
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Tarefa: sem rede, grava na flash o que passou de 2 s sem confirmacao e, em bloco,
// no cartao o que passou de 1 min. Com rede, so salva os cursores e apaga do cartao
// o que ja foi enviado.
// ---------------------------------------------------------------------------

// Hora de gravar no cartao? (chamar com trava)
static bool precisa_gravar(void)
{
    uint32_t ini = maior(cauda, gravado);
    if (ini == cabeca) {
        return false;   // tudo confirmado ou ja no cartao
    }
    if (!na_ram(ini)) {
        return true;    // atrasado: ja saiu da RAM (esta na flash)
    }
    uint32_t idade = (uint32_t)relogio_uptime_ms() - ram[ini % RAM_MAX].uptime_ms;
    return idade >= GRAVAR_APOS_MS || cabeca - ini >= GRAVAR_CHEIA;
}

// Grava de uma vez tudo o que ainda nao foi confirmado nem gravado, com um so fsync
static void gravar_bloco(void)
{
    static registro_t r;

    xSemaphoreTake(trava_sd, portMAX_DELAY);
    xSemaphoreTake(trava, portMAX_DELAY);
    uint32_t fim = cabeca;
    uint32_t primeiro = maior(cauda, gravado);
    xSemaphoreGive(trava);

    unsigned qtd = 0;
    while (estado == SD_OK) {
        xSemaphoreTake(trava, portMAX_DELAY);
        // A AWS pode confirmar no meio: o que ja foi confirmado nao precisa ir
        uint32_t n = maior(cauda, gravado);
        xSemaphoreGive(trava);
        if (n >= fim) {
            break;
        }
        // Fora da RAM e da flash: perdido, fica um buraco no arquivo
        if (obter(n, &r)) {
            if (!gravar(n, &r)) {
                break;
            }
            qtd++;
        }
        xSemaphoreTake(trava, portMAX_DELAY);
        gravado = maior(gravado, n + 1);
        xSemaphoreGive(trava);
    }
    if (qtd > 0 && sincronizar()) {
        ESP_LOGI(TAG, "%u pacotes sem confirmacao da AWS gravados no cartao (#%lu a #%lu)",
                 qtd, (unsigned long)primeiro, (unsigned long)(fim - 1));
    }
    // Com o cursor junto, um boot depois de queda de energia nao reenvia o que ja foi
    if (estado == SD_OK && arquivos_existem) {
        xSemaphoreTake(trava, portMAX_DELAY);
        uint32_t c = cauda;
        xSemaphoreGive(trava);
        if (c != cursor_salvo) {
            salvar_cursor(c);
        }
    }
    xSemaphoreGive(trava_sd);
}

static void manter_cartao(void)
{
    xSemaphoreTake(trava_sd, portMAX_DELAY);
    if (estado == SD_OK && arquivos_existem) {
        xSemaphoreTake(trava, portMAX_DELAY);
        uint32_t c = cauda, g = gravado;
        xSemaphoreGive(trava);
        if (c != cursor_salvo) {
            salvar_cursor(c);
        }
        if (estado == SD_OK && cursor_salvo == c) {
            apagar_enviados(c, g);
        }
    }
    xSemaphoreGive(trava_sd);
}

// Cursor da flash: so enquanto pode haver pacote dela esperando envio (n >= cursor)
static void manter_flash(void)
{
    if (!flash_ok) {
        return;
    }
    xSemaphoreTake(trava, portMAX_DELAY);
    uint32_t c = cauda, nf = no_flash;
    xSemaphoreGive(trava);
    if (!fl_tem_cursor || (c > fl_cursor_salvo && nf > fl_cursor_salvo)) {
        fl_salvar_cursor(c);
    }
}

static void fila_task(void *arg)
{
    (void)arg;
    int64_t ultimo_cursor = relogio_uptime_ms();

    while (estado == SD_OK || flash_ok) {
        vTaskDelay(pdMS_TO_TICKS(500));

        gravar_flash();

        if (estado == SD_OK) {
            xSemaphoreTake(trava, portMAX_DELAY);
            bool gravar_agora = precisa_gravar();
            xSemaphoreGive(trava);
            if (gravar_agora) {
                gravar_bloco();
            }
        }

        int64_t agora = relogio_uptime_ms();
        if (agora - ultimo_cursor >= CURSOR_MS) {
            ultimo_cursor = agora;
            manter_cartao();
            manter_flash();
        }
    }
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Inicio: junta o que ficou no cartao e na flash (depois de uma queda de energia)
// ---------------------------------------------------------------------------

static void recuperar_tudo(void)
{
    uint32_t fl_min = 0, fl_max = 0;
    bool fl_algum = false;
    uint32_t fl_pendentes = 0;
    if (flash_ok) {
        fl_pendentes = fl_varrer(&fl_min, &fl_max, &fl_algum);
    }

    xSemaphoreTake(trava_sd, portMAX_DELAY);
    if (estado == SD_OK) {
        recuperar();
    } else {
        cauda = cabeca = gravado = 0;
    }
    bool pendente = cauda != cabeca || fl_pendentes > 0;

    // Numeracao sempre crescente: depois de tudo o que esta no cartao e na flash.
    // Na flash, comeca num setor novo (o setor do ultimo pacote pode ter pendentes).
    uint32_t novo = cabeca;
    if (flash_ok) {
        if (fl_algum) {
            novo = maior(novo, fl_max + 1);
        }
        if (fl_tem_cursor) {
            novo = maior(novo, fl_cursor_salvo);
        }
        novo = (novo + FL_POR_SETOR - 1) / FL_POR_SETOR * FL_POR_SETOR;
    }

    if (fl_pendentes > 0 && estado == SD_OK) {
        // Pacotes que nao chegaram ao cartao (energia caiu antes do bloco de 1 min):
        // vao para o cartao agora
        if (!arquivos_existem) {
            cauda = gravado = fl_min;
            seg_min = fl_min / SEG_MAX;
        }
        static registro_t r;
        unsigned copiados = 0;
        for (uint32_t n = maior(fl_min, gravado); n <= fl_max && estado == SD_OK; n++) {
            if (fl_ler(n, &r)) {
                if (!gravar(n, &r)) {
                    break;
                }
                copiados++;
            }
        }
        if (copiados > 0 && sincronizar()) {
            ESP_LOGI(TAG, "%u pacotes da flash (energia caiu sem rede) copiados para o cartao",
                     copiados);
        }
    } else if (fl_pendentes > 0) {
        cauda = fl_min;   // sem cartao: a flash e a fila
    }

    xSemaphoreTake(trava, portMAX_DELAY);
    if (!pendente) {
        cauda = novo;
    }
    cabeca = gravado = no_flash = inicio_ram = novo;
    if (flash_ok && estado != SD_OK && cabeca - cauda > fl_cap) {
        cauda = cabeca - fl_cap;   // cartao falhou na copia: so a flash, ate uma volta atras
    }
    xSemaphoreGive(trava);

    if (estado == SD_OK) {
        arrumar_cartao();
    }
    xSemaphoreGive(trava_sd);

    const char *onde = estado == SD_OK ? (flash_ok ? "cartao e flash" : "cartao") : "flash";
    if (estado == SD_OK || flash_ok) {
        if (cabeca != cauda) {
            ESP_LOGI(TAG, "Fila (%s): %lu pacotes guardados esperando envio", onde,
                     (unsigned long)(cabeca - cauda));
        } else {
            ESP_LOGI(TAG, "Fila (%s): nenhum pacote pendente", onde);
        }
    }
}

// ---------------------------------------------------------------------------
// API
// ---------------------------------------------------------------------------

esp_err_t fila_iniciar(void)
{
    trava = xSemaphoreCreateMutex();
    trava_sd = xSemaphoreCreateMutex();
    if (trava == NULL || trava_sd == NULL) {
        return ESP_ERR_NO_MEM;
    }
    do {
        boot_id = (uint16_t)esp_random();
    } while (boot_id == 0);

    flash_ok = fl_iniciar();

    esp_err_t err = montar();
    if (err != ESP_OK) {
        if (flash_ok) {
            ESP_LOGW(TAG, "Sem cartao microSD (%s): fila na flash (%lu pacotes, ~%lu min)",
                     esp_err_to_name(err), (unsigned long)fl_cap,
                     (unsigned long)(fl_cap * 220 / 60000));
        } else {
            ESP_LOGW(TAG, "Sem cartao microSD (%s): fila so na RAM (%d pacotes, ~%d s)",
                     esp_err_to_name(err), RAM_MAX, RAM_MAX * 220 / 1000);
        }
        estado = SD_SEM_CARTAO;
    } else {
        estado = SD_OK;
    }

    recuperar_tudo();

    if (estado != SD_OK && !flash_ok) {
        return ESP_FAIL;   // so RAM
    }
    if (xTaskCreate(fila_task, "fila_task", 4096, NULL, 3, NULL) != pdPASS) {
        xSemaphoreTake(trava_sd, portMAX_DELAY);
        falha_sd("criar tarefa");
        xSemaphoreGive(trava_sd);
        falha_flash("criar tarefa", ESP_ERR_NO_MEM);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

uint16_t fila_boot(void)
{
    return boot_id;
}

void fila_acrescentar(registro_t *r)
{
    if (trava == NULL) {
        return;   // fila_iniciar falhou (sem memoria)
    }
    r->marca = FILA_MARCA;
    r->formato = FILA_FORMATO;

    xSemaphoreTake(trava, portMAX_DELAY);
    if (cabeca - fronteira() >= RAM_MAX) {
        // O mais antigo vai sair da RAM sem estar confirmado, na flash ou no cartao
        // (gravacao atrasada ou so RAM): perde ele
        uint32_t n0 = cabeca - RAM_MAX;
        if (flash_ok) {
            no_flash = n0 + 1;
        } else if (estado == SD_OK) {
            gravado = n0 + 1;
        } else {
            cauda = n0 + 1;
        }
        descartados++;
    }
    r->n = cabeca;
    r->crc = crc_de(r, TAM_SEM_CRC);
    ram[cabeca % RAM_MAX] = *r;
    cabeca++;
    xSemaphoreGive(trava);
}

uint32_t fila_cauda(void)
{
    if (trava == NULL) {
        return 0;
    }
    xSemaphoreTake(trava, portMAX_DELAY);
    uint32_t c = cauda;
    xSemaphoreGive(trava);
    return c;
}

uint32_t fila_cabeca(void)
{
    if (trava == NULL) {
        return 0;
    }
    xSemaphoreTake(trava, portMAX_DELAY);
    uint32_t c = cabeca;
    xSemaphoreGive(trava);
    return c;
}

fila_leitura_t fila_ler(uint32_t n, registro_t *r)
{
    if (trava == NULL) {
        return FILA_INDISPONIVEL;
    }
    xSemaphoreTake(trava, portMAX_DELAY);
    if (n - cauda >= cabeca - cauda) {   // fora de [cauda, cabeca)
        xSemaphoreGive(trava);
        return FILA_INDISPONIVEL;
    }
    if (na_ram(n)) {
        *r = ram[n % RAM_MAX];
        xSemaphoreGive(trava);
        return FILA_OK;
    }
    bool do_cartao = estado == SD_OK && n < gravado;
    xSemaphoreGive(trava);

    if (!do_cartao) {
        // Na flash; se nao estiver (perdido), FILA_CORROMPIDO e o envio pula
        if (flash_ok) {
            return fl_ler(n, r) ? FILA_OK : FILA_CORROMPIDO;
        }
        return estado == SD_OK ? FILA_CORROMPIDO : FILA_INDISPONIVEL;
    }

    // No cartao (n < gravado). Se nao foi gravado (perdido), o lugar dele no arquivo e
    // um buraco e a leitura da FILA_CORROMPIDO.
    fila_leitura_t res = FILA_INDISPONIVEL;
    xSemaphoreTake(trava_sd, portMAX_DELAY);
    if (estado == SD_OK) {
        uint32_t seg = n / SEG_MAX;
        FILE *f = NULL;
        if (seg == seg_escrita) {
            f = f_escrita;
            proximo_escrita = UINT32_MAX;   // a leitura muda a posicao do arquivo
        } else {
            if (seg != seg_leitura) {
                fechar(&f_leitura);
                seg_leitura = UINT32_MAX;
                char p[32];
                caminho(seg, p, sizeof(p));
                f_leitura = fopen(p, "rb");
                if (f_leitura) {
                    seg_leitura = seg;
                }
            }
            f = f_leitura;
        }
        if (f == NULL) {
            res = FILA_CORROMPIDO;   // arquivo sumiu
        } else if (fseek(f, (long)(n % SEG_MAX) * TAM, SEEK_SET) != 0 || fread(r, TAM, 1, f) != 1) {
            if (ferror(f)) {
                falha_sd("ler");
            } else {
                res = FILA_CORROMPIDO;   // arquivo menor que o esperado
            }
        } else {
            res = registro_valido(r, n) ? FILA_OK : FILA_CORROMPIDO;
        }
    }
    xSemaphoreGive(trava_sd);
    return res;
}

void fila_confirmar(uint32_t nova_cauda)
{
    if (trava == NULL) {
        return;
    }
    xSemaphoreTake(trava, portMAX_DELAY);
    if (nova_cauda - cauda <= cabeca - cauda) {   // cauda <= nova_cauda <= cabeca
        cauda = nova_cauda;
    }
    xSemaphoreGive(trava);
}

unsigned fila_descartados(void)
{
    return descartados;
}

const char *fila_onde(void)
{
    return estado == SD_OK ? "SD" : (flash_ok ? "flash" : "RAM");
}

void fila_texto(char *buf, size_t tam)
{
    unsigned long pendentes = (unsigned long)(fila_cabeca() - fila_cauda());
    if (estado == SD_OK) {
        snprintf(buf, tam, "SD: ok, fila %lu", pendentes);
    } else if (flash_ok) {
        snprintf(buf, tam, "%s, flash %lu",
                 estado == SD_FALHOU ? "SD erro" : "Sem SD", pendentes);
    } else if (estado == SD_FALHOU) {
        snprintf(buf, tam, "SD: falhou (so RAM)");
    } else {
        snprintf(buf, tam, "SD: sem cartao");
    }
}
