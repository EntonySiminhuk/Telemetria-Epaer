#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <math.h>
#include <time.h>
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "oled.h"
#include "lora.h"
#include "gps_filtro.h"
#include "imu.h"
#include "pacote.h"
#include "altitude.h"
#include "flog.h"

static const char *TAG = "GPS";
static const char *TAG_IMU = "IMU";
static const char *TAG_LORA = "LORA";

// Intervalo entre transmissoes LoRa (~4,5 pacotes/s; com SF7 cada pacote de 33 bytes ocupa ~72 ms no ar)
#define LORA_INTERVALO_MS  220 

#define GPS_UART    UART_NUM_1
#define GPS_RX_PIN  4    // ligado ao TX do GPS
#define GPS_TX_PIN  5    // ligado ao RX do GPS (necessario para configurar o GPS)
#define GPS_BAUD_PADRAO 9600   // velocidade de fabrica do NEO-6M
#define GPS_BAUD    38400      // velocidade usada depois da configuracao
#define GPS_TAXA_HZ 5          // posicoes por segundo desejadas (NEO-6M: 1 a 5)
#define BUF_SIZE    1024

// Heltec WiFi LoRa 32 V3: Vext (GPIO36) alimenta o pino 3V3 "Vext" e o OLED.
// Nivel LOW = ligado. Necessario se o GPS estiver alimentado pelo Vext.
#define VEXT_PIN    GPIO_NUM_36

// LED que mostra o estado do GPS: o LED branco da propria Heltec V3 (marcado "LED"
// na placa), ligado de fabrica no GPIO35. Nao precisa de nenhuma ligacao externa.
#define GPS_LED_PIN    GPIO_NUM_35
#define GPS_LED_ATIVO  1   // 1 = o LED acende com nivel alto; 0 = nivel baixo

// Fuso horario em horas em relacao ao UTC (Brasilia = -3)
#define FUSO_HORARIO   (-3)

// 1 = mostra tambem as sentencas NMEA brutas (para depuracao)
#define MOSTRAR_NMEA   0

// 1 = imprime TODAS as leituras (5 Hz) em linhas "CSV,..." para analise no PC.
// Capture o monitor serial em arquivo e filtre as linhas que comecam com "CSV,".
#define SAIDA_CSV      0

// Modelo dinamico do filtro interno do GPS (UBX-CFG-NAV5):
// 0 portatil, 2 parado, 3 pedestre, 4 automotivo, 5 maritimo,
// 6 aereo < 1g, 7 aereo < 2g, 8 aereo < 4g
#define GPS_MODELO_DINAMICO 6

// Sentencas que formam uma epoca (uma medicao completa)
#define SENT_RMC  (1 << 0)
#define SENT_GGA  (1 << 1)
#define SENT_GSA  (1 << 2)
#define SENT_GST  (1 << 3)

// Epoca publicada para as outras tasks
typedef struct {
    gps_leitura_t l;
    gps_motivo_t  motivo;  // GPS_OK = aprovada pelo filtro
    TickType_t    tick;    // instante em que foi publicada
} gps_estado_t;

static gps_leitura_t gps;            // epoca sendo montada (so a gps_task usa)
static gps_validador_t validador;    // estado da camada 1 (so a gps_task usa)
static gps_estado_t gps_ultimo;      // ultima epoca completa, aprovada ou nao
static gps_estado_t gps_aceito;      // ultima epoca aprovada
static bool gps_tem_aceito;
static portMUX_TYPE gps_lock = portMUX_INITIALIZER_UNLOCKED;

// Montagem da epoca: RMC, GGA e GST trazem a hora; a GSA nao
static uint8_t epoca_esperadas = SENT_RMC | SENT_GGA | SENT_GSA;  // GST entra se o GPS aceitar
static uint8_t epoca_recebidas;
static bool epoca_publicada;
static char epoca_hora[16];

// Pacote enviado pelo LoRa: struct binaria pacote_t de 33 bytes (pacote.h).
// O receptor converte para a linha de texto "TLM:..." usada pelo dashboard.
// pacote.h tem que ser identico nos dois projetos.

static bool oled_ok;
static bool imu_ok;
static int lora_ultimo_enviado = -1;  // contador do ultimo pacote enviado (-1 = nenhum)
static bool lora_erro;

// Altura sobre o solo (fusao barometro + GPS). Calculada pela lora_tx_task;
// o display so le alt_solo_m / alt_solo_ok.
static altitude_t alt_fusao;
static volatile float alt_solo_m;
static volatile bool alt_solo_ok;

// ---------------------------------------------------------------------------
// FORMATO DE SAIDA: gps_print() define o que aparece no terminal;
// tela_gps() e tela_imu() definem o display (21 colunas x 8 linhas)
// ---------------------------------------------------------------------------
static const char *fix_str(int fix)
{
    switch (fix) {
    case 3:  return "3D";
    case 2:  return "2D";
    case 1:  return "--";
    default: return "?";
    }
}

// Valor opcional (negativo = desconhecido) como texto: "1.2" ou "--"
static const char *opcional(char *buf, size_t n, const char *fmt, float v)
{
    if (v < 0) {
        return "--";
    }
    snprintf(buf, n, fmt, v);
    return buf;
}

static void gps_print(const gps_estado_t *e)
{
    const gps_leitura_t *g = &e->l;
    const bool aceito = (e->motivo == GPS_OK);

    // Converte o timestamp UTC para o horario local
    time_t local = g->timestamp + FUSO_HORARIO * 3600;
    struct tm t;
    gmtime_r(&local, &t);

    char buf_hdop[8], buf_erro[8];
    const char *hdop = opcional(buf_hdop, sizeof(buf_hdop), "%.1f", g->hdop);
    const char *erro = opcional(buf_erro, sizeof(buf_erro), "%.1f m", gps_erro_horizontal(g));

    // Terminal: no maximo 1 linha por segundo, com a taxa medida (leituras/s)
    static TickType_t ultimo_log;
    static int leituras;
    leituras++;
    TickType_t agora = xTaskGetTickCount();
    if (agora - ultimo_log < pdMS_TO_TICKS(1000)) {
        return;
    }
    int taxa = leituras;
    leituras = 0;
    ultimo_log = agora;

    if (e->motivo == GPS_REJ_SEM_FIX) {
        ESP_LOGW(TAG, "Aguardando posicao... (satelites: %d) | %d Hz", g->sats, taxa);
        return;
    }
    if (!aceito) {
        ESP_LOGW(TAG, "Rejeitada (%s) | Fix: %s | Sats: %d | HDOP: %s | Erro: %s | %d Hz",
                 gps_motivo_str(e->motivo), fix_str(g->fix), g->sats, hdop, erro, taxa);
        return;
    }

    ESP_LOGI(TAG, "%02d/%02d/%04d %02d:%02d:%02d.%d | Lat: %.6f | Lon: %.6f | Alt: %.1f m | "
                  "Sats: %d | HDOP: %s | Erro: %s | %d Hz",
             t.tm_mday, t.tm_mon + 1, t.tm_year + 1900,
             t.tm_hour, t.tm_min, t.tm_sec, g->ms / 100,
             g->lat, g->lon, g->alt, g->sats, hdop, erro, taxa);
}

// ---------------------------------------------------------------------------
// Display: alterna entre a tela do GPS e a do GY-91.
// Depois da inicializacao, so a display_task desenha no OLED.
// ---------------------------------------------------------------------------
#define TELA_TROCA_MS     3000   // tempo que cada tela fica visivel
#define TELA_ATUALIZA_MS  200    // redesenho a 5 Hz
#define TELA_NUM          2

// Tela 1: GPS (ultima epoca, aprovada ou nao)
static void tela_gps(void)
{
    gps_estado_t e;
    taskENTER_CRITICAL(&gps_lock);
    e = gps_ultimo;
    taskEXIT_CRITICAL(&gps_lock);
    const gps_leitura_t *g = &e.l;

    if (g->timestamp) {
        time_t local = g->timestamp + FUSO_HORARIO * 3600;
        struct tm t;
        gmtime_r(&local, &t);
        oled_printf(0, 0, "%02d/%02d/%04d %02d:%02d:%02d.%d",
                    t.tm_mday, t.tm_mon + 1, t.tm_year + 1900,
                    t.tm_hour, t.tm_min, t.tm_sec, g->ms / 100);
    } else {
        oled_text(0, 0, "GPS NEO-6M");
    }
    oled_hline(1);

    // Nenhuma epoca nos ultimos 2 s: GPS desligado ou fio solto
    if (e.tick == 0 || xTaskGetTickCount() - e.tick > pdMS_TO_TICKS(2000)) {
        oled_text(0, 3, "GPS sem dados");
        return;
    }

    if (e.motivo == GPS_OK) {
        oled_printf(0, 2, "Lat: %.6f", g->lat);
        oled_printf(0, 3, "Lon: %.6f", g->lon);
        oled_printf(0, 4, "Alt: %.1f m", g->alt);
    } else if (e.motivo == GPS_REJ_SEM_FIX) {
        oled_text(0, 3, "Aguardando posicao...");
    } else {
        oled_text(0, 2, "Posicao rejeitada:");
        oled_printf(0, 3, "  %s", gps_motivo_str(e.motivo));
    }
    // Erro estimado arredondado para caber nas 21 colunas
    char buf_h[8], buf_e[8];
    oled_printf(0, 5, "%s HDOP:%s e:%s", fix_str(g->fix),
                opcional(buf_h, sizeof(buf_h), "%.1f", g->hdop),
                opcional(buf_e, sizeof(buf_e), "%.0fm", gps_erro_horizontal(g)));
    oled_printf(0, 6, "Satelites: %d", g->sats);
}

// Tela 2: GY-91 (atitude, rumo, barometro)
static void tela_imu(void)
{
    imu_estado_t imu = {0};
    if (!imu_ok) {
        oled_text(0, 0, "GY-91");
        oled_hline(1);
        oled_text(0, 3, "GY-91: falha");
        oled_text(0, 4, "Confira SDA40/SCL41");
        return;
    }
    if (!imu_obter(&imu)) {
        oled_text(0, 0, "GY-91");
        oled_hline(1);
        oled_text(0, 3, "GY-91 sem dados");
        return;
    }

    // Cabecalho: aceleracao total em g (1.00 parado; mostra a carga em voo)
    const float g_total = sqrtf(imu.ax * imu.ax + imu.ay * imu.ay + imu.az * imu.az);
    oled_printf(0, 0, "GY-91        G:%5.2f", g_total);
    oled_hline(1);
    oled_printf(0, 2, "Roll : %+7.1f graus", imu.roll);
    oled_printf(0, 3, "Pitch: %+7.1f graus", imu.pitch);
    if (imu.tem_rumo) {
        oled_printf(0, 4, "Rumo : %7.1f graus", imu.rumo);
    } else {
        oled_text(0, 4, "Rumo :      --");
    }
    if (imu.tem_baro) {
        if (alt_solo_ok) {
            oled_printf(0, 5, "Alt solo: %+.1f m", alt_solo_m);
        } else {
            oled_printf(0, 5, "Alt rel: %+.2f m", imu.alt_rel_m);
        }
        oled_printf(0, 6, "%.2f hPa  %.1f C", imu.pressao_pa / 100.0f, imu.temp_c);
    } else {
        oled_text(0, 5, "Barometro: --");
        oled_printf(0, 6, "Temp: %.1f C", imu.temp_c);
    }
}

// Linha 7, comum as duas telas: status do LoRa e numero da tela
static void tela_rodape(int tela)
{
    if (lora_erro) {
        oled_text(0, 7, "LoRa: erro");
    } else if (lora_ultimo_enviado >= 0) {
        oled_printf(0, 7, "LoRa: #%d", lora_ultimo_enviado);
    } else {
        oled_text(0, 7, "LoRa: --");
    }
    // Estado do log em flash, entre o LoRa e o numero da tela (colunas 13 a 17)
    const int log_pct = flog_percentual();
    if (flog_cheio()) {
        oled_text(13, 7, "CHEIO");
    } else if (log_pct >= 0) {
        oled_printf(13, 7, "L%d%%", log_pct);
    } else {
        oled_text(13, 7, "L--");
    }
    oled_printf(18, 7, "%d/%d", tela + 1, TELA_NUM);
}

static void display_task(void *arg)
{
    int tela = 0;
    TickType_t proximo = xTaskGetTickCount();
    TickType_t troca = proximo;

    while (1) {
        const TickType_t agora = xTaskGetTickCount();
        if (agora - troca >= pdMS_TO_TICKS(TELA_TROCA_MS)) {
            tela = (tela + 1) % TELA_NUM;
            troca = agora;
        }

        oled_clear();
        if (tela == 0) {
            tela_gps();
        } else {
            tela_imu();
        }
        tela_rodape(tela);
        oled_update();

        xTaskDelayUntil(&proximo, pdMS_TO_TICKS(TELA_ATUALIZA_MS));
    }
}

#if SAIDA_CSV
// Uma linha por epoca, aprovada ou nao, para reprocessar no PC
static void gps_csv(const gps_estado_t *e)
{
    static bool cabecalho;
    if (!cabecalho) {
        printf("CSV,tick_ms,unix,ms,lat,lon,alt,vel_ms,curso,qualidade,fix,sats,"
               "hdop,pdop,vdop,erro_lat,erro_lon,erro_alt,motivo\n");
        cabecalho = true;
    }
    const gps_leitura_t *g = &e->l;
    printf("CSV,%lu,%lld,%d,%.7f,%.7f,%.1f,%.2f,%.1f,%d,%d,%d,%.2f,%.2f,%.2f,%.1f,%.1f,%.1f,%s\n",
           (unsigned long)pdTICKS_TO_MS(e->tick), (long long)g->timestamp, g->ms,
           g->lat, g->lon, g->alt, g->vel_ms, g->curso, g->qualidade, g->fix, g->sats,
           g->hdop, g->pdop, g->vdop, g->erro_lat, g->erro_lon, g->erro_alt,
           gps_motivo_str(e->motivo));
}
#endif

// ---------------------------------------------------------------------------
// Parser NMEA
// ---------------------------------------------------------------------------

// Confere o checksum "*XX" (XOR de tudo entre '$' e '*')
static bool nmea_checksum_ok(const char *s)
{
    if (*s != '$') {
        return false;
    }
    uint8_t sum = 0;
    for (s++; *s && *s != '*'; s++) {
        sum ^= (uint8_t)*s;
    }
    if (*s != '*') {
        return false;
    }
    return sum == (uint8_t)strtol(s + 1, NULL, 16);
}

// Divide a sentenca nos campos separados por ',' (mantem campos vazios)
static int nmea_split(char *s, char *campos[], int max)
{
    int n = 0;
    campos[n++] = s;
    for (; *s && n < max; s++) {
        if (*s == ',' || *s == '*') {
            *s = '\0';
            campos[n++] = s + 1;
        }
    }
    return n;
}

// "ddmm.mmmm" + hemisferio -> graus decimais
static double nmea_coord(const char *valor, const char *hemi)
{
    double v = atof(valor);
    int graus = (int)(v / 100);
    double d = graus + (v - graus * 100) / 60.0;
    return (hemi[0] == 'S' || hemi[0] == 'W') ? -d : d;
}

// Campo numerico opcional: vazio -> -1 (desconhecido)
static float nmea_float(const char *s)
{
    return (*s) ? (float)atof(s) : -1.0f;
}

static int nmea_int(const char *s)
{
    return (*s) ? atoi(s) : 0;
}

// hhmmss.ss + ddmmyy -> Unix time (UTC)
static time_t nmea_time(const char *hora, const char *data)
{
    if (strlen(hora) < 6 || strlen(data) < 6) {
        return 0;
    }
    struct tm t = {0};
    t.tm_hour = (hora[0] - '0') * 10 + (hora[1] - '0');
    t.tm_min  = (hora[2] - '0') * 10 + (hora[3] - '0');
    t.tm_sec  = (hora[4] - '0') * 10 + (hora[5] - '0');
    t.tm_mday = (data[0] - '0') * 10 + (data[1] - '0');
    t.tm_mon  = (data[2] - '0') * 10 + (data[3] - '0') - 1;
    t.tm_year = (data[4] - '0') * 10 + (data[5] - '0') + 100;  // 20yy
    return mktime(&t);  // TZ do ESP32 e UTC por padrao
}

// Marca todos os campos como "nao recebido" no inicio de cada epoca, para
// que uma sentenca perdida nao deixe valores da medicao anterior
static void epoca_limpar(void)
{
    gps = (gps_leitura_t){
        .vel_ms = -1, .curso = -1,
        .hdop = -1, .pdop = -1, .vdop = -1,
        .erro_lat = -1, .erro_lon = -1, .erro_alt = -1,
    };
}

// Passa a epoca montada pela camada 1 e publica para as outras tasks
static void epoca_publicar(void)
{
    gps_estado_t e = {
        .l      = gps,
        .motivo = gps_validar(&validador, &gps),
        .tick   = xTaskGetTickCount(),
    };

    taskENTER_CRITICAL(&gps_lock);
    gps_ultimo = e;
    if (e.motivo == GPS_OK) {
        gps_aceito = e;
        gps_tem_aceito = true;
    }
    taskEXIT_CRITICAL(&gps_lock);

    epoca_publicada = true;
    flog_gps(&e.l, (int)e.motivo);   // toda epoca vai para o log em flash, aprovada ou nao
#if SAIDA_CSV
    gps_csv(&e);
#endif
    gps_print(&e);
}

// Uma nova epoca comeca quando a hora muda ou quando chega de novo um tipo
// de sentenca que ja foi recebido. A epoca anterior e publicada mesmo
// incompleta (ex.: GST perdida) desde que tenha RMC ou GGA.
static void epoca_sentenca(uint8_t sent, const char *hora)
{
    bool nova = (epoca_recebidas & sent) != 0;
    if (hora && strcmp(hora, epoca_hora) != 0) {
        nova = true;
    }
    if (nova) {
        if (!epoca_publicada && (epoca_recebidas & (SENT_RMC | SENT_GGA))) {
            epoca_publicar();
        }
        epoca_limpar();
        epoca_recebidas = 0;
        epoca_publicada = false;
    }
    if (hora) {
        strlcpy(epoca_hora, hora, sizeof(epoca_hora));
    }
}

// Chamada depois de interpretar a sentenca: publica assim que a epoca fica completa
static void epoca_recebida(uint8_t sent)
{
    epoca_recebidas |= sent;
    if (!epoca_publicada && (epoca_recebidas & epoca_esperadas) == epoca_esperadas) {
        epoca_publicar();
    }
}

static void nmea_parse(char *linha)
{
    if (!nmea_checksum_ok(linha) || strlen(linha) < 6) {
        return;
    }

    char *f[20];
    int n = nmea_split(linha, f, 20);
    const char *tipo = f[0] + 3;  // ignora "$GP"/"$GN"

    // $GPRMC,hora,status,lat,N/S,lon,E/W,vel(nos),curso,data,...
    if (strcmp(tipo, "RMC") == 0 && n >= 10) {
        epoca_sentenca(SENT_RMC, f[1]);
        gps.rmc_ativo = (f[2][0] == 'A');
        if (gps.rmc_ativo) {
            gps.lat = nmea_coord(f[3], f[4]);
            gps.lon = nmea_coord(f[5], f[6]);
        }
        float nos = nmea_float(f[7]);
        gps.vel_ms = (nos >= 0) ? nos * 0.514444f : -1;
        gps.curso = nmea_float(f[8]);
        gps.timestamp = nmea_time(f[1], f[9]);
        // fracao do segundo: "183535.20" -> 200 ms
        gps.ms = (strlen(f[1]) > 6) ? (int)(atof(f[1] + 6) * 1000 + 0.5) : 0;
        epoca_recebida(SENT_RMC);
    }
    // $GPGGA,hora,lat,N/S,lon,E/W,qualidade,sats,hdop,alt,M,...
    else if (strcmp(tipo, "GGA") == 0 && n >= 10) {
        epoca_sentenca(SENT_GGA, f[1]);
        gps.qualidade = nmea_int(f[6]);
        gps.sats = nmea_int(f[7]);
        gps.hdop = nmea_float(f[8]);
        gps.alt  = atof(f[9]);
        epoca_recebida(SENT_GGA);
    }
    // $GPGSA,modo,fix,sat1..sat12,pdop,hdop,vdop  (sem hora)
    else if (strcmp(tipo, "GSA") == 0 && n >= 18) {
        epoca_sentenca(SENT_GSA, NULL);
        gps.fix  = nmea_int(f[2]);
        gps.pdop = nmea_float(f[15]);
        gps.vdop = nmea_float(f[17]);
        epoca_recebida(SENT_GSA);
    }
    // $GPGST,hora,rms,semieixo_maior,semieixo_menor,orientacao,erro_lat,erro_lon,erro_alt
    else if (strcmp(tipo, "GST") == 0 && n >= 9) {
        epoca_sentenca(SENT_GST, f[1]);
        gps.erro_lat = nmea_float(f[6]);
        gps.erro_lon = nmea_float(f[7]);
        gps.erro_alt = nmea_float(f[8]);
        epoca_recebida(SENT_GST);
    }
}

// ---------------------------------------------------------------------------
// Configuracao do GPS (protocolo binario UBX da u-blox)
// ---------------------------------------------------------------------------

// Pacote UBX: B5 62 | classe | id | tamanho (2 bytes, LE) | payload | CK_A CK_B
static void ubx_send(uint8_t cls, uint8_t id, const uint8_t *payload, uint16_t len)
{
    uint8_t hdr[6] = {0xB5, 0x62, cls, id, (uint8_t)(len & 0xFF), (uint8_t)(len >> 8)};
    uint8_t ck[2] = {0, 0};

    // Checksum Fletcher de 8 bits, da classe ate o fim do payload
    for (int i = 2; i < 6; i++) {
        ck[0] += hdr[i];
        ck[1] += ck[0];
    }
    for (int i = 0; i < len; i++) {
        ck[0] += payload[i];
        ck[1] += ck[0];
    }

    uart_write_bytes(GPS_UART, hdr, sizeof(hdr));
    uart_write_bytes(GPS_UART, payload, len);
    uart_write_bytes(GPS_UART, ck, sizeof(ck));
    uart_wait_tx_done(GPS_UART, pdMS_TO_TICKS(100));
}

// Espera o UBX-ACK-ACK (B5 62 05 01 02 00 cls id) do comando enviado
static bool ubx_wait_ack(uint8_t cls, uint8_t id)
{
    const uint8_t ack[] = {0xB5, 0x62, 0x05, 0x01, 0x02, 0x00, cls, id};
    size_t match = 0;
    TickType_t inicio = xTaskGetTickCount();
    uint8_t b;

    while (xTaskGetTickCount() - inicio < pdMS_TO_TICKS(500)) {
        if (uart_read_bytes(GPS_UART, &b, 1, pdMS_TO_TICKS(10)) != 1) {
            continue;
        }
        if (b == ack[match]) {
            if (++match == sizeof(ack)) {
                return true;
            }
        } else {
            match = (b == ack[0]) ? 1 : 0;
        }
    }
    return false;
}

static bool ubx_cmd(uint8_t cls, uint8_t id, const uint8_t *payload, uint16_t len)
{
    ubx_send(cls, id, payload, len);
    return ubx_wait_ack(cls, id);
}

// Muda a velocidade, desliga sentencas nao usadas e ajusta a taxa de
// atualizacao. A configuracao fica na RAM do GPS: ao perder a alimentacao
// ele volta ao padrao (9600 baud, 1 Hz), por isso e refeita a cada boot.
// Retorna a taxa aceita em Hz, ou 0 se o GPS nao respondeu em GPS_BAUD
// (nesse caso ele continua em GPS_BAUD_PADRAO).
static int gps_config(void)
{
    // UBX-CFG-PRT: UART1 do GPS em GPS_BAUD, 8N1, entrada UBX+NMEA, saida UBX+NMEA
    const uint8_t cfg_prt[20] = {
        0x01, 0x00, 0x00, 0x00,                          // porta 1, reservado, txReady
        0xD0, 0x08, 0x00, 0x00,                          // modo 8N1
        (uint8_t)(GPS_BAUD & 0xFF), (uint8_t)((GPS_BAUD >> 8) & 0xFF),
        (uint8_t)((GPS_BAUD >> 16) & 0xFF), (uint8_t)(GPS_BAUD >> 24),
        0x03, 0x00,                                      // protocolos de entrada
        0x03, 0x00,                                      // protocolos de saida
        0x00, 0x00, 0x00, 0x00,                          // flags, reservado
    };

    // O GPS pode estar em 9600 (acabou de ligar) ou ja em GPS_BAUD (so o
    // ESP32 reiniciou): envia o comando nas duas velocidades.
    const uint32_t bauds[] = {GPS_BAUD_PADRAO, GPS_BAUD};
    for (size_t i = 0; i < sizeof(bauds) / sizeof(bauds[0]); i++) {
        uart_set_baudrate(GPS_UART, bauds[i]);
        ubx_send(0x06, 0x00, cfg_prt, sizeof(cfg_prt));
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    uart_set_baudrate(GPS_UART, GPS_BAUD);
    uart_flush_input(GPS_UART);

    // UBX-CFG-MSG: RMC e GGA ja vem ligadas de fabrica. Liga GSA (tipo de fix
    // e DOP) e GST (erro estimado em metros), desliga GLL, GSV e VTG.
    // Se o primeiro ACK chegar, o GPS esta mesmo em GPS_BAUD.
    static const struct { uint8_t id; uint8_t taxa; uint8_t sent; const char *nome; } msgs[] = {
        {0x01, 0, 0,        "GLL"},
        {0x02, 1, SENT_GSA, "GSA"},
        {0x03, 0, 0,        "GSV"},
        {0x05, 0, 0,        "VTG"},
        {0x07, 1, SENT_GST, "GST"},
    };
    for (size_t i = 0; i < sizeof(msgs) / sizeof(msgs[0]); i++) {
        const uint8_t cfg_msg[3] = {0xF0, msgs[i].id, msgs[i].taxa};  // classe NMEA, id, taxa
        if (ubx_cmd(0x06, 0x01, cfg_msg, sizeof(cfg_msg))) {
            epoca_esperadas |= msgs[i].sent;
        } else if (i == 0) {
            return 0;
        } else {
            ESP_LOGW(TAG, "GPS nao aceitou configurar a sentenca %s", msgs[i].nome);
        }
    }

    // UBX-CFG-NAV5: modelo dinamico e fix somente 3D. Com 3 satelites o
    // NEO-6M faz fix 2D supondo a altitude, e a posicao pode errar centenas
    // de metros: assim ele passa a informar "sem fix" nesses casos.
    uint8_t cfg_nav5[36] = {0};
    cfg_nav5[0] = 0x05;                 // mascara: aplica dynModel (bit 0) e fixMode (bit 2)
    cfg_nav5[2] = GPS_MODELO_DINAMICO;
    cfg_nav5[3] = 2;                    // fixMode: 1 = so 2D, 2 = so 3D, 3 = automatico
    if (!ubx_cmd(0x06, 0x24, cfg_nav5, sizeof(cfg_nav5))) {
        ESP_LOGW(TAG, "GPS nao aceitou o CFG-NAV5 (modelo dinamico / fix 3D)");
    }

    // UBX-CFG-RATE: intervalo entre medicoes em ms, 1 navegacao por medicao, hora GPS.
    // Alguns modulos (clones ou firmwares antigos) recusam taxas altas:
    // tenta GPS_TAXA_HZ e vai descendo ate 1 Hz. O baud continua GPS_BAUD.
    for (int taxa = GPS_TAXA_HZ; taxa > 1; taxa--) {
        const uint16_t periodo = 1000 / taxa;
        const uint8_t cfg_rate[6] = {
            (uint8_t)(periodo & 0xFF), (uint8_t)(periodo >> 8),
            0x01, 0x00,
            0x01, 0x00,
        };
        if (ubx_cmd(0x06, 0x08, cfg_rate, sizeof(cfg_rate))) {
            return taxa;
        }
        ESP_LOGW(TAG, "GPS recusou %d Hz, tentando uma taxa menor", taxa);
    }
    return 1;  // padrao de fabrica do GPS
}

// ---------------------------------------------------------------------------

static void vext_on(void)
{
    gpio_reset_pin(VEXT_PIN);
    gpio_set_direction(VEXT_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(VEXT_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
}

// LED de status do GPS (LED branco da placa, GPIO35):
//   aceso fixo        = PRONTO: ha posicao aprovada pelo filtro (e a mesma que vai no pacote LoRa)
//   piscando devagar  = o GPS esta mandando dados, mas ainda sem posicao aprovada (procurando satelites)
//   piscando rapido   = o GPS nao manda dados (fio solto, sem energia ou GPS desligado)
// Ao ligar, o LED acende por 0,5 s para voce conferir que ele funciona.
static void gps_led_set(bool aceso)
{
    gpio_set_level(GPS_LED_PIN, GPS_LED_ATIVO ? aceso : !aceso);
}

static void gps_led_task(void *arg)
{
    gpio_reset_pin(GPS_LED_PIN);
    gpio_set_direction(GPS_LED_PIN, GPIO_MODE_OUTPUT);
    gps_led_set(true);
    vTaskDelay(pdMS_TO_TICKS(500));
    gps_led_set(false);

    uint32_t fase = 0;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(100));
        fase++;

        TickType_t tick_aceito, tick_ultimo;
        bool tem_aceito;
        taskENTER_CRITICAL(&gps_lock);
        tick_aceito = gps_aceito.tick;
        tick_ultimo = gps_ultimo.tick;
        tem_aceito = gps_tem_aceito;
        taskEXIT_CRITICAL(&gps_lock);

        const TickType_t agora = xTaskGetTickCount();
        const TickType_t idade_max = pdMS_TO_TICKS(GPS_MAX_IDADE_MS);
        const bool pronto = tem_aceito && (agora - tick_aceito) <= idade_max;
        const bool vivo = tick_ultimo != 0 && (agora - tick_ultimo) <= idade_max;

        bool aceso;
        if (pronto) {
            aceso = true;
        } else if (vivo) {
            aceso = (fase % 10) < 5;   // 1 Hz
        } else {
            aceso = (fase % 2) == 0;   // 5 Hz
        }
        gps_led_set(aceso);
    }
}

static void gps_task(void *arg)
{
    // static: fora da pilha da task
    static uint8_t rx[BUF_SIZE];
    static char line[128];
    size_t pos = 0;

    while (1) {
        int len = uart_read_bytes(GPS_UART, rx, sizeof(rx), pdMS_TO_TICKS(100));
        for (int i = 0; i < len; i++) {
            char c = (char)rx[i];
            if (c == '$') {// inicio de sentenca NMEA
                pos = 0;
            }
            if (c == '\r' || c == '\n') {
                if (pos > 0) {
                    line[pos] = '\0';
#if MOSTRAR_NMEA
                    ESP_LOGI(TAG, "%s", line);
#endif
                    nmea_parse(line);
                    pos = 0;
                }
            } else if (pos < sizeof(line) - 1) {
                line[pos++] = c;
            } else {
                pos = 0;// linha longa demais: descarta
            }
        }
    }
}

// ---------------------------------------------------------------------------
// LoRa
// ---------------------------------------------------------------------------

// Converte float em inteiro escalado, arredondando e saturando no limite do tipo
static int16_t sat_i16(float v)
{
    v = roundf(v);
    if (v > 32767.0f) {
        return 32767;
    }
    if (v < -32768.0f) {
        return -32768;
    }
    return (int16_t)v;
}

static uint16_t sat_u16(float v)
{
    v = roundf(v);
    if (v < 0.0f) {
        return 0;
    }
    if (v > 65535.0f) {
        return 65535;
    }
    return (uint16_t)v;
}

// TRANSMISSOR: a cada LORA_INTERVALO_MS monta o pacote binario com a ultima leitura e envia
static void lora_tx_task(void *arg)
{
    uint16_t contador = 0;
    TickType_t ultimo_envio = xTaskGetTickCount();
    TickType_t tick_gps_usado = 0;           // ultima leitura do GPS que entrou na fusao
    TickType_t tick_alt_ant = ultimo_envio;  // para o dt da fusao
    altitude_init(&alt_fusao);

    while (1) {
        xTaskDelayUntil(&ultimo_envio, pdMS_TO_TICKS(LORA_INTERVALO_MS));

        gps_estado_t ultimo, aceito;
        bool tem_aceito;
        taskENTER_CRITICAL(&gps_lock);
        ultimo = gps_ultimo;
        aceito = gps_aceito;
        tem_aceito = gps_tem_aceito;
        taskEXIT_CRITICAL(&gps_lock);

        // So transmite posicao aprovada pelo filtro e recente
        const TickType_t agora = xTaskGetTickCount();
        const TickType_t idade_max = pdMS_TO_TICKS(GPS_MAX_IDADE_MS);
        const bool com_posicao = tem_aceito && (agora - aceito.tick) <= idade_max;

        // Motivo exibido no log quando o pacote vai sem posicao
        const char *estado = "com posicao";
        if (!com_posicao) {
            if (ultimo.tick == 0 || agora - ultimo.tick > idade_max) {
                estado = "GPS sem dados";
            } else if (ultimo.motivo != GPS_OK) {
                estado = gps_motivo_str(ultimo.motivo);
            } else {
                estado = "leitura antiga";
            }
        }

        // Atitude: copia publicada pela imu_task (nao acessa o I2C daqui)
        imu_estado_t imu = {0};
        const bool com_atitude = imu_ok && imu_obter(&imu);

        // ---- Altura sobre o solo: fusao barometro + GPS (altitude.h) ----
        // So entra no filtro uma leitura do GPS que ainda nao foi usada
        const bool gps_novo = com_posicao && aceito.tick != tick_gps_usado;
        if (gps_novo) {
            tick_gps_usado = aceito.tick;
        }
        const float dt = pdTICKS_TO_MS(agora - tick_alt_ant) / 1000.0f;
        tick_alt_ant = agora;
        bool alt_ok;
        const float alt = altitude_atualizar(&alt_fusao, dt,
                                             com_atitude && imu.tem_alt_rel, imu.alt_rel_m,
                                             gps_novo, aceito.l.alt, aceito.l.sats, aceito.l.vdop,
                                             aceito.l.erro_alt, &alt_ok);
        alt_solo_m = alt;
        alt_solo_ok = alt_ok;

        // ---- Monta o pacote binario (campos sem dado vao zerados, com a flag apagada) ----
        const bool gps_vivo = ultimo.tick != 0 && (agora - ultimo.tick) <= idade_max;
        const gps_leitura_t *g = com_posicao ? &aceito.l : &ultimo.l;

        pacote_t p = {0};
        p.versao = PACOTE_VERSAO;
        p.seq = contador;

        if (gps_vivo) {
            p.flags |= PKT_F_GPS_VIVO;
            p.unix_s = (g->timestamp > 0) ? (uint32_t)g->timestamp : 0;
            p.sats = (uint8_t)((g->sats < 0) ? 0 : (g->sats > 255 ? 255 : g->sats));
        }
        if (com_posicao) {
            p.flags |= PKT_F_POSICAO;
            p.lat_e7 = (int32_t)llround(g->lat * 1e7);
            p.lon_e7 = (int32_t)llround(g->lon * 1e7);
            if (g->vel_ms >= 0) {
                p.flags |= PKT_F_VEL;
                p.vel_cms = sat_u16(g->vel_ms * 100.0f);
            }
        }
        if (com_atitude) {
            p.flags |= PKT_F_IMU;
            p.roll_cd = sat_i16(imu.roll * 100.0f);
            p.pitch_cd = sat_i16(imu.pitch * 100.0f);
            if (imu.tem_rumo) {
                p.flags |= PKT_F_RUMO;
                const uint16_t rumo_cd = sat_u16(fmodf(imu.rumo, 360.0f) * 100.0f);
                p.rumo_cd = (rumo_cd >= 36000) ? 0 : rumo_cd;   // 359.999 arredonda para 360.00
            }
            // Aceleracao: ultima amostra do MPU (lido a 100 Hz)
            p.flags |= PKT_F_ACEL;
            p.acel_x_mg = sat_i16(imu.ax * 1000.0f);
            p.acel_y_mg = sat_i16(imu.ay * 1000.0f);
            p.acel_z_mg = sat_i16(imu.az * 1000.0f);
        }
        if (alt_ok) {
            p.flags |= PKT_F_ALT;
            p.alt_dm = sat_i16(alt * 10.0f);
        }

        esp_err_t err = lora_send((const uint8_t *)&p, sizeof(p));
        if (err == ESP_OK) {
            lora_ultimo_enviado = contador;
            flog_tx(p.seq);
            ESP_LOGI(TAG_LORA, "#%u enviado (%u bytes, %s%s) lat=%.6f lon=%.6f vel=%.1f m/s "
                               "roll=%.1f pitch=%.1f rumo=%.0f alt=%.1f m (baro %.2f, deriva %.2f%s) "
                               "acel=%.2f,%.2f,%.2f g sats=%u flags=0x%02X",
                     contador, (unsigned)sizeof(p), com_posicao ? "" : "sem posicao: ", estado,
                     p.lat_e7 / 1e7, p.lon_e7 / 1e7, p.vel_cms / 100.0,
                     p.roll_cd / 100.0, p.pitch_cd / 100.0, p.rumo_cd / 100.0,
                     p.alt_dm / 10.0, imu.alt_rel_m, alt_fusao.deriva,
                     alt_fusao.ref_pronta ? "" : ", medindo o solo pelo GPS",
                     p.acel_x_mg / 1000.0, p.acel_y_mg / 1000.0, p.acel_z_mg / 1000.0,
                     p.sats, p.flags);
        } else {
            ESP_LOGW(TAG_LORA, "Falha ao enviar pacote #%u: %s", contador, esp_err_to_name(err));
        }
        contador++;
    }
}

void app_main(void)
{
    vext_on();

    esp_err_t err = oled_init();
    oled_ok = (err == ESP_OK);
    if (oled_ok) {
        oled_text(0, 0, "GPS NEO-6M + GY-91");
        oled_text(0, 3, "Calibrando IMU...");
        oled_text(0, 4, "Nao mova a placa");
        oled_update();
    } else {
        ESP_LOGE(TAG, "Falha ao iniciar o display: %s", esp_err_to_name(err));
    }

    // Log em flash: le a particao para achar onde continuar (1 a 3 s).
    // Se falhar ou estiver cheia, o resto continua funcionando, so sem log.
    if (oled_ok) {
        oled_text(0, 5, "Verificando log...");
        oled_update();
    }
    esp_err_t err_log = flog_iniciar();
    if (err_log != ESP_OK) {
        ESP_LOGW(TAG, "Log em flash desligado: %s", esp_err_to_name(err_log));
    }

    // GY-91 primeiro: a calibracao precisa da placa parada logo ao ligar.
    // Usa o I2C_NUM_1 (SDA GPIO40 / SCL GPIO41), separado do OLED (I2C_NUM_0, GPIO17/18).
    err = imu_iniciar();
    imu_ok = (err == ESP_OK);
    if (!imu_ok) {
        ESP_LOGE(TAG_IMU, "Falha ao iniciar o GY-91: %s (seguindo so com o GPS)",
                 esp_err_to_name(err));
    }
    if (oled_ok) {
        oled_clear();
        oled_text(0, 0, "GPS NEO-6M + GY-91");
        oled_text(0, 3, imu_ok ? "IMU pronta" : "IMU: falha");
        oled_text(0, 4, "Iniciando GPS...");
        oled_update();
    }

    const uart_config_t cfg = {
        .baud_rate  = GPS_BAUD_PADRAO,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_driver_install(GPS_UART, BUF_SIZE * 2, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(GPS_UART, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(GPS_UART, GPS_TX_PIN, GPS_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    int taxa = gps_config();
    if (taxa > 0) {
        ESP_LOGI(TAG, "GPS configurado: UART%d (RX=%d, TX=%d), %d baud, %d Hz",
                 GPS_UART, GPS_RX_PIN, GPS_TX_PIN, GPS_BAUD, taxa);
    } else {
        // Sem resposta (ex.: fio GPIO5 -> RX do GPS desligado): volta ao padrao
        uart_set_baudrate(GPS_UART, GPS_BAUD_PADRAO);
        ESP_LOGW(TAG, "GPS nao confirmou a configuracao (verifique GPIO%d -> RX do GPS). "
                      "Usando o padrao: %d baud, 1 Hz",
                 GPS_TX_PIN, GPS_BAUD_PADRAO);
    }

    gps_validador_init(&validador);
    epoca_limpar();
    xTaskCreate(gps_task, "gps_task", 6144, NULL, 5, NULL);  // printf de float usa bastante pilha
    xTaskCreate(gps_led_task, "gps_led", 2048, NULL, 1, NULL);
    ESP_LOGI(TAG, "LED de status do GPS no GPIO%d (aceso fixo = posicao pronta)", (int)GPS_LED_PIN);

    err = lora_init();
    if (err == ESP_OK) {
        ESP_LOGI(TAG_LORA, "Transmissor pronto: %.1f MHz, SF%d, %d dBm, a cada %d ms",
                 LORA_FREQ_HZ / 1e6, LORA_SF, LORA_TX_DBM, LORA_INTERVALO_MS);
        xTaskCreate(lora_tx_task, "lora_tx_task", 6144, NULL, 4, NULL);  // log com float
    } else {
        lora_erro = true;
        ESP_LOGE(TAG_LORA, "Falha ao iniciar o radio: %s", esp_err_to_name(err));
    }

    // A partir daqui so a display_task usa o OLED. Prioridade mais baixa:
    // o display pode atrasar um pouco sem prejudicar sensores e radio.
    if (oled_ok) {
        xTaskCreate(display_task, "display_task", 6144, NULL, 3, NULL);  // printf de float
    }
}
