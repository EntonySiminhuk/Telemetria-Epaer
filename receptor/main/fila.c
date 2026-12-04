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
#define CURSOR_MS       10000   // salva a cauda a cada 10 s (so com pacotes no cartao)
#define BUF_ESCRITA     4096    // buffer do arquivo: o bloco vai em pedacos de 4 kB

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

// Protegidos por `trava` (operacoes rapidas, sem cartao):
static registro_t ram[RAM_MAX];   // registro n em ram[n % RAM_MAX], para n >= cabeca - RAM_MAX
static uint32_t cauda, cabeca;
// Modo SD: todo n < gravado esta no cartao, ou foi confirmado antes de precisar ir
// para la, ou se perdeu (RAM cheia). Sempre max(cauda, gravado) >= cabeca - RAM_MAX:
// o que nao esta na RAM e anterior a gravado.
static uint32_t gravado;
static uint32_t inicio_ram;       // primeiro n deste boot: os anteriores so estao no cartao
static volatile estado_sd_t estado = SD_SEM_CARTAO;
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
// antigo do cartao, ate um registro inteiro de outro arquivo
static bool registro_valido(const registro_t *r, uint32_t n)
{
    return r->marca == FILA_MARCA && r->formato == FILA_FORMATO && r->n == n &&
           r->crc == crc_de(r, TAM_SEM_CRC);
}

static uint32_t maior(uint32_t a, uint32_t b)
{
    return a > b ? a : b;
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

// Cartao com erro (removido, mal encaixado): segue so com a RAM ate reiniciar.
// O que ja estava no cartao fica la e e enviado no proximo boot com o cartao bom.
static void falha_sd(const char *onde)
{
    if (estado != SD_OK) {
        return;
    }
    ESP_LOGE(TAG, "Erro no cartao (%s). Seguindo so com a RAM ate reiniciar.", onde);
    fechar(&f_escrita);
    fechar(&f_leitura);
    seg_escrita = seg_leitura = UINT32_MAX;
    esp_vfs_fat_sdcard_unmount(PONTO, cartao);

    xSemaphoreTake(trava, portMAX_DELAY);
    estado = SD_FALHOU;
    // O que so estava no cartao nao e mais acessivel neste boot
    uint32_t min_ram = cabeca - inicio_ram > RAM_MAX ? cabeca - RAM_MAX : inicio_ram;
    if (cauda < min_ram) {
        cauda = min_ram;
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
    inicio_ram = cabeca;
    cursor_salvo = tem_cursor ? cur : UINT32_MAX;
    if (arquivos_existem && cursor_salvo != cauda) {
        salvar_cursor(cauda);   // apagar_enviados precisa do cursor em dia
    }
    if (cursor_salvo == cauda) {
        apagar_enviados(cauda, gravado);
    }

    if (cabeca != cauda) {
        ESP_LOGI(TAG, "Cartao: %lu pacotes guardados esperando envio",
                 (unsigned long)(cabeca - cauda));
    } else {
        ESP_LOGI(TAG, "Cartao: nenhum pacote pendente");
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
// Tarefa: sem rede, grava no cartao, em bloco, o que passou de 1 min na RAM.
// Com rede, so salva o cursor e apaga o que ja foi enviado do cartao.
// ---------------------------------------------------------------------------

// Hora de gravar? (chamar com trava)
static bool precisa_gravar(void)
{
    uint32_t ini = maior(cauda, gravado);
    if (ini == cabeca) {
        return false;   // tudo confirmado ou ja no cartao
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
        bool tem = n < fim;
        if (tem) {
            r = ram[n % RAM_MAX];
        }
        xSemaphoreGive(trava);
        if (!tem || !gravar(n, &r)) {
            break;
        }
        xSemaphoreTake(trava, portMAX_DELAY);
        gravado = maior(gravado, n + 1);
        xSemaphoreGive(trava);
        qtd++;
    }
    if (estado == SD_OK && qtd > 0) {
        if (fflush(f_escrita) != 0 || fsync(fileno(f_escrita)) != 0) {
            falha_sd("gravar");
        } else {
            ESP_LOGI(TAG, "%u pacotes sem confirmacao da AWS gravados no cartao (#%lu a #%lu)",
                     qtd, (unsigned long)primeiro, (unsigned long)(fim - 1));
        }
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

static void fila_task(void *arg)
{
    (void)arg;
    int64_t ultimo_cursor = relogio_uptime_ms();

    while (estado == SD_OK) {
        vTaskDelay(pdMS_TO_TICKS(500));

        xSemaphoreTake(trava, portMAX_DELAY);
        bool gravar_agora = precisa_gravar();
        xSemaphoreGive(trava);
        if (gravar_agora) {
            gravar_bloco();
        }

        int64_t agora = relogio_uptime_ms();
        if (agora - ultimo_cursor >= CURSOR_MS) {
            ultimo_cursor = agora;
            manter_cartao();
        }
    }
    vTaskDelete(NULL);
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

    esp_err_t err = montar();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Sem cartao microSD (%s): fila so na RAM (%d pacotes, ~%d s)",
                 esp_err_to_name(err), RAM_MAX, RAM_MAX * 220 / 1000);
        estado = SD_SEM_CARTAO;
        return err;
    }
    estado = SD_OK;
    xSemaphoreTake(trava_sd, portMAX_DELAY);
    recuperar();
    xSemaphoreGive(trava_sd);
    if (estado != SD_OK) {
        return ESP_FAIL;   // cartao falhou na recuperacao: segue so com a RAM
    }
    if (xTaskCreate(fila_task, "fila_task", 4096, NULL, 3, NULL) != pdPASS) {
        xSemaphoreTake(trava_sd, portMAX_DELAY);
        falha_sd("criar tarefa");
        xSemaphoreGive(trava_sd);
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
    if (estado == SD_OK) {
        if (cabeca - maior(cauda, gravado) >= RAM_MAX) {
            // O mais antigo ainda nao foi confirmado nem gravado (cartao lento ou
            // pacotes chegando rapido demais): perde ele
            uint32_t n0 = cabeca - RAM_MAX;
            gravado = n0 + 1;
            descartados++;
        }
    } else if (cabeca - cauda >= RAM_MAX) {
        cauda++;   // so RAM: descarta o mais antigo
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
    if (cabeca - n <= RAM_MAX && n >= inicio_ram) {   // ainda na RAM
        *r = ram[n % RAM_MAX];
        xSemaphoreGive(trava);
        return FILA_OK;
    }
    xSemaphoreGive(trava);

    // Mais antigo: so no cartao (n < gravado). Se nao foi gravado (perdido com a RAM
    // cheia), o lugar dele no arquivo e um buraco e a leitura da FILA_CORROMPIDO.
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

bool fila_no_sd(void)
{
    return estado == SD_OK;
}

void fila_texto(char *buf, size_t tam)
{
    unsigned long pendentes = (unsigned long)(fila_cabeca() - fila_cauda());
    switch (estado) {
    case SD_OK:
        snprintf(buf, tam, "SD: ok, fila %lu", pendentes);
        break;
    case SD_FALHOU:
        snprintf(buf, tam, "SD: falhou (so RAM)");
        break;
    default:
        snprintf(buf, tam, "SD: sem cartao");
        break;
    }
}
