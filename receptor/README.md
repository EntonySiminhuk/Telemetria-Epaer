# Receptor LoRa com Heltec WiFi LoRa 32 V3

Firmware em **ESP-IDF** que recebe pelo rádio **LoRa (SX1262)** a telemetria enviada pelo
projeto transmissor ([transmissor](../transmissor)), com dados do GPS NEO-6M e do GY-91.
Ele confere cada linha recebida, conta os pacotes perdidos, mostra os dados no display OLED
e repassa tudo pela **serial** em um formato pronto para o dashboard. Com Wi-Fi, também
publica cada pacote **direto no AWS IoT Core** por MQTT (veja [Envio para a AWS](#envio-para-a-aws-mqtt)).

```
TLM:42,12/11/2026 20:55:58,-26.229174,-52.672226,0.0,9 - 1.4,6.6,285.0,25.30 - -48,12.5
EXT:42,12.35,0.00,0.00,191
ACC:42,0.012,-0.034,1.002
I (60292) RX: ===== RESUMO: recebidos 120 | perdidos 0 (0.0%) | corrompidos 0 | RSSI min -59 / med -53 / max -42 dBm | SNR med 12.5 dB =====
```

```
┌─────────────────────┐
│RX #42  Perd: 0      │
│─────────────────────│
│Lat: -26.229174      │
│Lon: -52.672226      │
│Alt:+25.3 V:12.3     │
│12/11 20:55:58 Sat:9 │
│R:+1 P:+7 Rumo:285   │
│RSSI:-48 SNR:12.5    │
└─────────────────────┘
```

## Formato da telemetria

### Pacote enviado pelo transmissor (binário)

Cada pacote LoRa é a struct binária `pacote_t` de **33 bytes**, versão 2 (`pacote.h`, idêntico
ao do transmissor), enviada a cada 220 ms (~4,5 por segundo). Ela leva contador, data e hora,
latitude, longitude, satélites, velocidade, roll, pitch, rumo, **altura sobre o solo** (fusão
barômetro + GPS feita no transmissor) e **aceleração nos 3 eixos**. O layout campo a campo
(offsets, escalas e flags) está em
[transmissor/README.md, seção "Formato do pacote"](../transmissor/README.md#formato-do-pacote-binário-33-bytes).
O receptor converte os inteiros escalados de volta para as unidades normais.

### Linhas que o receptor imprime na serial (para o dashboard)

As linhas `TLM:` e `EXT:` mantêm **o mesmo formato da versão 1**, para o dashboard continuar
funcionando sem alteração. O que mudou foi o conteúdo de alguns campos:

- `ALT_BAR` agora leva a **altura sobre o solo** (fusão barômetro + GPS);
- `ALT` (altitude GPS em relação ao nível do mar) não é mais enviada e vai sempre `0.0`;
- `TENSAO_V` e `CORRENTE_A` não são mais enviadas e vão sempre `0.00`.

```
TLM:CONTADOR,DATA,LAT,LON,ALT,SATS - ROLL,PITCH,RUMO,ALT_BAR - RSSI,SNR
TLM:42,12/11/2026 20:55:58,-26.229174,-52.672226,0.0,9 - 1.4,6.6,285.0,25.30 - -48,12.5
    └──────────── bloco 1: GPS ────────────────┘   └── bloco 2: GY-91 ──┘   └ bloco 3 ┘
```

A linha `EXT:` sai logo depois da `TLM:`:

```
EXT:CONTADOR,VEL_MS,TENSAO_V,CORRENTE_A,FLAGS
EXT:42,12.35,0.00,0.00,191
```

| Campo | Exemplo | Unidade |
|---|---|---|
| `CONTADOR` | `42` | o mesmo da linha `TLM:` (use para casar as duas) |
| `VEL_MS` | `12.35` | velocidade sobre o solo (GPS), m/s; `0.00` sem posição |
| `TENSAO_V` | `0.00` | sempre `0.00` (não é mais enviada) |
| `CORRENTE_A` | `0.00` | sempre `0.00` (não é mais enviada) |
| `FLAGS` | `191` | byte de flags em decimal: soma de 1 posição, 2 GPS vivo, 4 IMU, 8 rumo, 16 altura sobre o solo, 32 velocidade, 128 aceleração (o 64 não é mais usado) |

A aceleração sai numa **linha nova**, `ACC:`, depois da `EXT:`. Um parser que só lê `TLM:` e
`EXT:` simplesmente a ignora:

```
ACC:CONTADOR,AX_G,AY_G,AZ_G
ACC:42,0.012,-0.034,1.002
```

| Campo | Exemplo | Unidade |
|---|---|---|
| `CONTADOR` | `42` | o mesmo da linha `TLM:` |
| `AX_G` | `0.012` | aceleração no eixo X do GY-91 (para a frente), g, 3 casas |
| `AY_G` | `-0.034` | eixo Y (para a esquerda), g |
| `AZ_G` | `1.002` | eixo Z (para cima), g. Parado e nivelado: ~1 g (a gravidade) |

O dashboard deve ignorar as linhas que não reconhece, como já faz com os logs. O `FLAGS`
permite saber com certeza se um campo zerado é "sem dado" ou um zero real.

### Campos

| Bloco | # | Campo | Exemplo | Tipo | Unidade / formato | Valor quando não há dado |
|---|---|---|---|---|---|---|
| 1 GPS | 0 | `CONTADOR` | `42` | inteiro | sequencial 0–65535, +1 por pacote; volta a 0 depois de 65535 ou quando o transmissor reinicia | — |
| 1 GPS | 1 | `DATA` | `12/11/2026 20:55:58` | texto | `DD/MM/AAAA HH:MM:SS`, **horário de Brasília (UTC−3)**, vem do GPS | `00/00/0000 00:00:00` (GPS sem hora ou sem dados) |
| 1 GPS | 2 | `LAT` | `-26.229174` | decimal | graus, 6 casas (sul negativo) | `0.000000` (sem posição) |
| 1 GPS | 3 | `LON` | `-52.672226` | decimal | graus, 6 casas (oeste negativo) | `0.000000` (sem posição) |
| 1 GPS | 4 | `ALT` | `0.0` | decimal | **sempre `0.0`**: a altitude GPS não é mais enviada (use `ALT_BAR`) | `0.0` |
| 1 GPS | 5 | `SATS` | `9` | inteiro | satélites usados no cálculo | `0` (GPS sem dados) |
| 2 GY-91 | 0 | `ROLL` | `1.4` | decimal | graus, 1 casa; positivo = lado direito desce | `0.0` |
| 2 GY-91 | 1 | `PITCH` | `6.6` | decimal | graus, 1 casa; positivo = frente desce | `0.0` |
| 2 GY-91 | 2 | `RUMO` | `285.0` | decimal | graus **magnéticos**, 0–359.9 (0 = norte magnético) | `0.0` |
| 2 GY-91 | 3 | `ALT_BAR` | `25.30` | decimal | metros: **altura sobre o solo** (0 = onde o transmissor ligou), fusão barômetro + GPS. Resolução de 0,1 m | `0.00` |
| 3 sinal | 0 | `RSSI` | `-48` | inteiro | dBm, potência recebida (só na saída `TLM:`) | — |
| 3 sinal | 1 | `SNR` | `12.5` | decimal | dB, relação sinal/ruído (só na saída `TLM:`) | — |

Separador decimal é sempre o **ponto**. Não há aspas nem espaços extras, exceto o espaço
dentro de `DATA` e os espaços do separador `" - "`.

### Regras para interpretar

1. **Divida os blocos por `" - "` (espaço, hífen, espaço), nunca só por `-`.** Números
   negativos têm o `-` colado na vírgula (`,-26.229174` ou `6 - -1.4`). Um `split("-")`
   quebra a linha errado.
2. Divida cada bloco por `,`. O bloco 1 tem 6 campos, o bloco 2 tem 4 e o bloco 3 tem 2.
   Uma linha com outra quantidade deve ser descartada.
3. **GPS sem sinal** (posição reprovada pelo filtro do transmissor: sem fix, fix 2D, menos de 5
   satélites, HDOP alto ou posição com mais de 1 s): `LAT`, `LON` e `VEL_MS` vêm **zerados**.
   `DATA` e `SATS` continuam reais enquanto o GPS manda dados, o que mostra que ele está vivo,
   mas sem posição boa. Para saber se há posição, teste `LAT != 0 || LON != 0`.
4. **GPS desligado ou desconectado**: além disso, `DATA` vem `00/00/0000 00:00:00` e `SATS`
   vem `0`.
5. **GY-91 sem dados**: `ROLL`, `PITCH`, `RUMO` e a linha `ACC:` vêm zerados. Sem
   magnetômetro (módulo com MPU6500), só o `RUMO` fica sempre `0.0`. Um zero isolado em
   `ROLL`/`PITCH` pode ser real (placa nivelada). Use o `FLAGS` para ter certeza.
6. **Pacotes perdidos**: compare o `CONTADOR` com o anterior. Um salto de 41 para 44 significa
   2 perdidos. Se o contador **diminuir** muito, o transmissor reiniciou. Nesse caso
   recomece a contagem e não conte como perda, e lembre que o zero do `ALT_BAR` também mudou.
7. **Altura**: `ALT_BAR` é a altura sobre o **ponto onde o transmissor foi ligado**. Ligue o
   transmissor no chão, no ponto de decolagem. O barômetro dá a variação rápida e o GPS corrige
   a deriva dele aos poucos: nos primeiros ~30 s de GPS bom o transmissor mede a altitude do
   solo, e só então a correção começa.
8. **Hora**: `DATA` tem resolução de 1 s e chegam ~4,5 pacotes por segundo, então dois pacotes
   seguidos podem ter a mesma `DATA`. Para ordenar, use o `CONTADOR`, ou a hora em que o
   dashboard recebeu a linha.

### Lendo pela serial (dashboard)

Conecte o receptor por USB e leia a porta COM em **115200 baud, 8N1**. Além das linhas `TLM:`,
a serial também tem o log de boot e linhas de log do ESP-IDF (`I (...)`, `W (...)`, `E (...)`)
com o resumo e os avisos. **Considere só as linhas que começam com `TLM:`** e ignore as outras.

Exemplo em Python (`pip install pyserial`):

```python
import serial

def ler_tlm(linha: str):
    """Converte uma linha 'TLM:...' em dicionário. Retorna None se o formato não bater."""
    if not linha.startswith("TLM:"):
        return None
    blocos = linha[4:].strip().split(" - ")          # separa por " - ", nunca só por "-"
    if len(blocos) != 3:
        return None
    gps, imu, sinal = (b.split(",") for b in blocos)
    if len(gps) != 6 or len(imu) != 4 or len(sinal) != 2:
        return None
    lat, lon = float(gps[2]), float(gps[3])
    return {
        "contador": int(gps[0]),
        "data": gps[1],                               # "DD/MM/AAAA HH:MM:SS" (UTC-3)
        "com_hora": gps[1] != "00/00/0000 00:00:00",
        "lat": lat, "lon": lon,
        "com_posicao": lat != 0.0 or lon != 0.0,
        "sats": int(gps[5]),
        "roll": float(imu[0]), "pitch": float(imu[1]),
        "rumo": float(imu[2]),
        "alt_solo": float(imu[3]),                    # altura sobre o solo (campo ALT_BAR)
        "rssi": int(sinal[0]), "snr": float(sinal[1]),
    }

with serial.Serial("COM11", 115200, timeout=1) as porta:   # troque pela porta do receptor
    for bruta in porta:
        dados = ler_tlm(bruta.decode("ascii", errors="ignore"))
        if dados:
            print(dados)
```

Para converter a `DATA`: `datetime.strptime(d, "%d/%m/%Y %H:%M:%S")`. O resultado é o horário
de Brasília (UTC−3).

### Se o formato mudar

O formato do pacote está em `pacote.h` (idêntico nos dois projetos), preenchido em
`lora_tx_task` no transmissor e decodificado em `telemetria_decodifica` no
[main/main.c](main/main.c) do receptor. Para acrescentar um campo, edite o `pacote.h` dos
dois projetos, suba `PACOTE_VERSAO`, atualize os dois lados, os READMEs e o parser do dashboard
**juntos**. Um pacote de outra versão é descartado pelo receptor (`Pacote descartado: versao`).

## Hardware

| Item | Detalhe |
|---|---|
| Placa | Heltec WiFi LoRa 32 **V3** (ESP32-S3 + SX1262) |
| Rádio | SX1262 interno, 915 MHz, **com antena conectada** |
| Display | OLED SSD1306 128x64 da própria placa (I2C) |

O rádio, o display e o LED de rede são da própria placa. A única ligação externa é o
**cartão microSD** (opcional, veja [Cartão microSD](#cartão-microsd)).

O botão **PRG** (GPIO0) da placa abre e fecha a configuração do Wi-Fi (segurar 3 s).

| Função | GPIO |
|---|---|
| Vext (alimentação do OLED) | 36 (LOW = ligado) |
| OLED SDA / SCL / RST | 17 / 18 / 21 |
| SX1262 NSS / SCK / MOSI / MISO | 8 / 9 / 10 / 11 |
| SX1262 RST / BUSY / DIO1 | 12 / 13 / 14 |
| microSD CS / SCK / MOSI / MISO (SPI3) | 4 / 5 / 6 / 7 |
| LED de rede (LED branco da placa) | 35 |

> **Nunca ligue a placa sem a antena conectada.** Mesmo o receptor pode transmitir
> (o driver tem `lora_send`), e a potência refletida sem antena pode danificar o SX1262.
> Na recepção, sem antena o alcance cai para poucos metros.

## Como funciona

```
 Transmissor (transmissor/)                                    Esta placa (receptor)
 GPS + GY-91 -> lora_tx_task ~~~ 915 MHz, a cada 220 ms ~~~> SX1262 -> lora_rx_task -> serial "TLM:" -> dashboard
                                                                                  \-> display OLED
```

1. **Inicialização (`app_main`)**
   - Liga o **Vext** (GPIO36 em LOW), que alimenta o OLED.
   - Inicializa o **display** (`oled_init`). Se falhar, registra o erro e segue só com a serial.
   - Inicializa o **rádio** (`lora_init`). Se falhar, mostra o erro no log e no display e para.
   - Cria a tarefa `lora_rx_task`.

2. **Recepção (`lora_rx_task`)**
   - Coloca o rádio em **recepção contínua** (`lora_start_rx`): depois de cada pacote o
     SX1262 continua ouvindo sozinho, sem perder o próximo.
   - `lora_receive` consulta as interrupções do rádio a cada 10 ms. Quando chega um pacote,
     lê o tamanho, os dados e a qualidade do sinal (RSSI e SNR).
   - Descarta, com aviso no log:
     - pacotes **corrompidos** (erro de CRC ou de cabeçalho), que são contados;
     - pacotes que **não têm 33 bytes** (de outros aparelhos LoRa na mesma frequência);
       o pacote da versão 1 também tinha 33 bytes, então ele é descartado pela versão;
     - pacotes com `versao` diferente de `PACOTE_VERSAO` (transmissor e receptor com
       firmwares diferentes).

3. **Pacotes perdidos (`conta_perdidos`)**
   - Um salto no `CONTADOR` de `#10` para `#13` significa 2 pacotes perdidos.
   - A diferença é calculada em 16 bits, então a volta de 65535 para 0 não conta como perda.
   - Se o contador "volta para trás" (por exemplo de `#250` para `#0`), o transmissor foi
     reiniciado: o receptor só mostra um aviso e recomeça a contagem dali.

4. **Saída**
   - **Serial**: imprime as linhas `TLM:`, `EXT:` e `ACC:` de cada pacote (veja
     [Formato da telemetria](#formato-da-telemetria)).
   - **Display** (`telemetria_print`): sem posição, mostra `TX sem posicao`. Sem hora, mostra
     `Sem hora`.
   - Com `LOG_LEGIVEL 1`, também imprime cada pacote em formato de log legível.

5. **Resumo (`resumo_print`)**
   - A cada `RESUMO_A_CADA` pacotes válidos (~26 s), imprime recebidos, perdidos (e a
     porcentagem), corrompidos, RSSI mínimo/médio/máximo e SNR médio **desse bloco de pacotes**.

### Display (21 colunas x 8 linhas)

| Linha | Conteúdo |
|---|---|
| 0 | `RX #N  Perd: X` (contador do pacote e total de perdidos) |
| 1 | divisória |
| 2–3 | Latitude e longitude. Sem posição: `TX sem posicao` |
| 4 | Altura sobre o solo e velocidade em m/s (`Alt:+25.3 V:12.3`) |
| 5 | Data/hora curta e satélites (`12/11 20:55:58 Sat:9`), ou `Sem hora` |
| 6 | Roll, pitch e rumo em graus inteiros (`R:+1 P:+7 Rumo:285`) |
| 7 | RSSI e SNR do último pacote |

### Lendo RSSI e SNR

| Medida | Bom | No limite |
|---|---|---|
| RSSI | acima de −100 dBm | perto de −123 dBm (sensibilidade do SF7/125 kHz) |
| SNR | positivo | perto de −7,5 dB (limite de demodulação do SF7) |

Com as placas na mesma mesa o RSSI fica entre −30 e −60 dBm. Muito perto (menos de 1 m)
o receptor pode saturar e começar a corromper pacotes: afaste as placas.

## Wi-Fi (configuração pelo celular)

O receptor guarda até **5 redes** Wi-Fi (domésticas ou Enterprise, como `eduroam` e
`estudante` da UTFPR) e conecta sozinho na mais forte que estiver ao alcance. Com rede, ele
envia a telemetria para a AWS (veja [Envio para a AWS](#envio-para-a-aws-mqtt)).
A serial continua igual, então o notebook pode só alimentar o receptor.

### Abrir a página de configuração

1. **Sem nenhuma rede salva**, a página abre sozinha ao ligar (fica aberta por 10 min).
   Com redes salvas, **segure o botão PRG por 3 segundos**.
2. O display mostra o nome da rede do receptor e a senha, por exemplo
   `Epaer-Receptor-1A2B` / `epaer1a2b` (os 4 últimos dígitos vêm do MAC de cada placa).
3. Conecte o celular nessa rede. A página abre sozinha; se não abrir, acesse
   `http://192.168.4.1`.
4. Toque em **Procurar**, escolha a rede e preencha:
   - **Doméstica**: só a senha (mínimo de 8 caracteres).
   - **Enterprise** (`eduroam`, `estudante`): o mesmo **usuário** e **senha** que você usa
     no celular. Deixe o método em **Automático (PEAP)**; se não conectar, teste
     **TTLS / MSCHAPv2** ou **TTLS / PAP**. A identidade anônima é opcional.
5. Toque em **Concluir e conectar** (ou segure PRG por 3 s de novo). A rede do receptor some e
   ele tenta as redes salvas.

Para editar uma rede salva sem trocar a senha, deixe o campo de senha em branco.
As senhas ficam só na flash do receptor (NVS) e a página nunca as mostra de volta.

> O receptor não valida o certificado do servidor Enterprise (o mesmo que escolher
> "Não validar" no Android). É o necessário para funcionar sem instalar o certificado da
> universidade, mas significa confiar na rede com aquele nome.

### Linha 1 do display

| Texto | Significado |
|---|---|
| `WiFi: iniciando` | Ligando o Wi-Fi |
| `WiFi: PRG 3s config` | Nenhuma rede salva |
| `WiFi: sem rede` | Nenhuma rede salva ao alcance; procura de novo a cada 10 s |
| `WiFi> nome` | Conectando (Enterprise pode levar até ~10 s) |
| `WiFi: nome` | Conectado, com IP (some quando o envio para a AWS começa; veja abaixo) |
| `WiFi: configurando` | Página de configuração aberta |

Com o Wi-Fi conectado, a linha mostra o envio para a AWS:

| Texto | Significado |
|---|---|
| `AWS: conectando...` | Abrindo a conexão MQTT |
| `AWS: ok` | Conectado; os pacotes estão sendo confirmados pela AWS |
| `AWS: ok fila N` | Conectado, esvaziando N pacotes acumulados |
| `AWS: falhou (log)` | A conexão falhou; o motivo está no log (`NUVEM`). Tenta de novo a cada 5 s |

Sem rede, com pacotes guardados esperando envio, a linha mostra `Sem rede SD:N` (com cartão),
`Sem rede flash:N` (sem cartão) ou `Sem rede RAM:N` (sem cartão e sem a partição `fila`).

Se a conexão falhar, o motivo aparece no log da serial e na página (**Última tentativa**):
`senha recusada`, `rede fora de alcance`, `usuario/senha recusados` (Enterprise), `falha ao associar` ou `sinal perdido`.

## Envio para a AWS (MQTT)

Com Wi-Fi, o receptor publica cada pacote no **AWS IoT Core** (tópico `epaer/telemetria`),
no mesmo JSON da ponte da serial ([nuvem/ponte_serial.py](../nuvem/ponte_serial.py)). A regra
do IoT Core grava no DynamoDB e o dashboard mostra, sem nenhum PC no meio.

```
{"voo":"2026-12-02_16h01","seq":42,"data":"02/12/2026 16:01:05","lat":-26.229174,"lon":-52.672226,
 "sats":9,"roll":1.4,"pitch":6.6,"rumo":285.0,"alt_solo":25.30,"rssi":-48,"snr":12.5,"vel":12.35,
 "flags":191,"ax":0.012,"ay":-0.034,"az":1.002,"ts":1764702065123}
```

- **Conexão**: TLS mútuo na porta **443** com ALPN `x-amzn-mqtt-ca`, que passa por redes que
  bloqueiam a porta 8883 do MQTT (comum em universidades). QoS 1: cada pacote só sai da fila
  quando a AWS confirma o recebimento.
- **Certificado**: o mesmo da ponte, **embutido no firmware na compilação** a partir da pasta
  `certificados/` da raiz do repositório (fora do git, veja abaixo).
- **Client id**: `epaer-estacao-solo`, o único que a policy `epaer-estacao-policy` permite. A
  ponte da serial usa o mesmo: **não rode a ponte com o receptor conectado na AWS**, senão a
  AWS derruba uma conexão cada vez que a outra conecta. Para usar as duas, crie na policy um
  segundo client id e troque `NUVEM_CLIENT_ID` em [main/nuvem.h](main/nuvem.h).
- **ts** (chave do pacote no DynamoDB, junto com o voo): hora em que o pacote chegou, em ms,
  sempre crescente. O relógio vem da internet (SNTP: `a.st1.ntp.br` e `pool.ntp.org`); se a rede
  bloquear o NTP, da hora do GPS que vem no pacote. Reenviar um pacote cai no mesmo item:
  não duplica.
- **voo**: mesmas regras da ponte. Data e hora (Brasília) do primeiro pacote, por exemplo
  `2026-12-02_16h01`, pela hora do GPS ou, sem ela, pelo relógio do receptor. Logo depois de
  ligar, com o GPS sem satélites e o Wi-Fi ainda conectando, o voo começa com um nome
  provisório (`sem-hora_N`) e é renomeado com a hora do primeiro pacote assim que o relógio
  acerta; os pacotes que estavam na fila saem com o nome certo. Voo novo quando o transmissor
  reinicia (`_r1`, `_r2`... no mesmo minuto).
  O receptor reiniciado no meio do voo (queda de energia, cabo) continua o mesmo voo se o
  contador seguiu em frente e faz menos de 15 min (estado salvo na NVS a cada 10 s).
- **Com rede**: o pacote sai da RAM direto para a AWS; nada é gravado (nem na flash, nem no
  cartão).
- **Sem rede**: o que a AWS não confirmou em **2 s** é gravado na hora na **flash do micro**
  (protege contra queda de energia) e o que não confirmou em **1 minuto** vai para o **cartão
  microSD** num bloco só. Tudo é enviado em ordem quando a conexão volta (veja
  [Fila sem rede: flash e cartão](#fila-sem-rede-flash-e-cartão)). Sem cartão, a flash é a
  fila (~40 min); passando disso, os mais antigos são descartados (o log mostra quantos).

A cada 30 s o log mostra o resumo do envio:

```
I (95123) NUVEM: AWS: conectado | publicados 410 | na fila 0 | descartados 0 | corrompidos 0 | SD: ok, fila 0 | RAM livre 61234 (minima 48012)
```

### Certificado na compilação

Coloque na pasta `certificados/` (raiz do repositório, já no `.gitignore`) os três arquivos
baixados do AWS IoT Core:

```
certificados/AmazonRootCA1.pem
certificados/<id>-certificate.pem.crt
certificados/<id>-private.pem.key
```

Ao compilar aparece `AWS IoT: certificado embutido (...)`. Sem esses arquivos, o firmware compila
do mesmo jeito, com o aviso `Compilando SEM o envio para a AWS`, e funciona só pela serial e
pelo display.

> A chave privada fica dentro do firmware gravado na placa. Quem tiver a placa pode lê-la
> pela USB. Se a placa for perdida, desative o certificado no console do AWS IoT Core e gere outro.

### Regra do IoT Core

A regra que grava no DynamoDB usa o `ts` que vem no pacote e só usa a hora da AWS quando ele
não vem (simulador, ou pacote de outro boot que chegou antes do relógio acertar):

```
SELECT *, CASE isUndefined(ts) WHEN true THEN timestamp() ELSE ts END AS ts FROM 'epaer/telemetria'
```

Assim os pacotes guardados no cartão durante uma queda ficam com a hora em que chegaram ao
receptor, e não com a hora do reenvio. Se a regra for recriada, use esse SQL (ou rode
[nuvem/ajustar_regra_iot.py](../nuvem/ajustar_regra_iot.py), veja o README do dashboard).

## Fila sem rede: flash e cartão

Enquanto não há rede (ou enquanto a AWS não confirma), os pacotes são guardados em três
níveis e enviados em ordem quando a conexão volta, inclusive depois de desligar e religar o
receptor:

| Onde | Quando o pacote vai para lá | Capacidade | Para que serve |
|---|---|---|---|
| RAM | sempre, ao chegar | 384 pacotes (~84 s) | envio direto com rede |
| Flash do micro (partição `fila`, 1 MB) | sem confirmação da AWS há **2 s** | 10.668 pacotes (~40 min) | não perder o último minuto numa queda de energia |
| Cartão microSD (opcional) | sem confirmação da AWS há **1 minuto**, em bloco | dias (~1,5 MB por hora) | quedas de rede longas |

- **Com rede** a AWS confirma em menos de 1 s: nada é gravado, nem na flash nem no cartão.
- **Queda de energia sem rede**: perde-se só o que chegou nos últimos ~2 s. Ao religar, o que
  estava na flash e ainda não tinha ido para o cartão é copiado para ele (log `pacotes da flash
  (energia caiu sem rede) copiados para o cartao`) e o envio continua.
- **Sem cartão**, a flash é a fila: ~40 min sem rede. Passando disso, os mais antigos são
  descartados (contados em `descartados` no log).
- **Flash**: fila circular de 254 setores de 4 kB (42 pacotes cada). Os pacotes de cada setor
  são gravados à medida que chegam; o setor só é apagado quando a fila dá a volta, então o
  desgaste é desprezível (cada setor é apagado uma vez a cada ~40 min sem rede). A posição do
  primeiro pacote não confirmado fica nos 2 últimos setores da partição, salva a cada 10 s só
  enquanto há pacotes na flash.
- `idf.py flash` **não apaga** a partição `fila`; `idf.py erase-flash` apaga (junto com as redes
  Wi-Fi salvas).

## Cartão microSD

O depósito grande da fila, para quedas de rede longas (veja
[Fila sem rede: flash e cartão](#fila-sem-rede-flash-e-cartão)). Com rede, o cartão não é
usado. É opcional: sem o cartão, o receptor funciona igual, com a fila de ~40 min na flash.

### Ligação (módulo azul de 6 pinos, "MicroSD Card Adapter")

| Módulo | Heltec V3 | Observação |
|---|---|---|
| GND | GND | |
| VCC | **5V** | O módulo tem regulador de 3,3 V e conversor de nível: em 3V3 ele não funciona direito |
| MISO | GPIO **7** | |
| MOSI | GPIO **6** | |
| SCK | GPIO **5** | |
| CS | GPIO **4** | |

Os GPIO 4 a 7 e o 5V ficam nos conectores laterais da placa (confira a serigrafia). O pino 5V
vem da USB: com o receptor ligado no notebook ou num carregador, o cartão é alimentado. Use fios
curtos (até ~15 cm). O cartão usa o barramento SPI3, separado do rádio (SPI2).

**Cartão**: microSD de até 32 GB formatado em **FAT32** (o receptor nunca formata sozinho).
Coloque o cartão **antes de ligar** o receptor: ele só procura o cartão na inicialização.

### Como os pacotes são guardados

Para poupar o cartão, ele só é gravado quando falta rede, e em blocos:

- Os últimos **384 pacotes** (~84 s) ficam na RAM. Com Wi-Fi e AWS, cada pacote é enviado
  da RAM e confirmado em menos de 1 s: **nada é gravado no cartão**.
- Sem rede, os pacotes acumulam na RAM. Quando o mais antigo ainda não confirmado completa
  **1 minuto**, todos os que estão esperando vão para o cartão **de uma vez** (~270 pacotes,
  ~26 kB) com um único fsync. Sem rede, isso dá ~1 gravação por minuto. Se a RAM chegar a 3/4
  antes disso (pacotes chegando mais rápido), o bloco é gravado antes.
- Arquivos `fila/00000000.BIN`, `fila/00000001.BIN`... (2000 pacotes por arquivo, ~7 min,
  192 kB). Cada pacote é um registro de 96 bytes com CRC e o próprio número: o pacote binário,
  RSSI, SNR, hora (`ts`) e voo. Um registro pela metade (queda de energia no meio da gravação) é
  detectado no próximo boot.
- **Queda de energia sem rede**: o que já foi para o cartão fica, e o que ainda não tinha ido
  (até ~1 min) está na flash e vai para o cartão no próximo boot. Perde-se só o que chegou nos
  últimos ~2 s.
- O envio segue a ordem de chegada. A posição do primeiro pacote ainda não confirmado pela AWS
  fica em `fila/CURSOR.BIN`, salva a cada 10 s **só enquanto há pacotes no cartão**. Depois de
  reiniciar, o envio continua dali; o que for reenviado não duplica nada no DynamoDB (voo + ts).
- Quando todos os pacotes de um arquivo foram confirmados, o arquivo é apagado. Com a rede de
  volta e tudo enviado, o cartão fica parado de novo.
- O cartão enche devagar: 4,5 pacotes/s x 96 bytes = ~1,5 MB por hora sem rede.

Pacotes que chegaram antes do relógio acertar (sem SNTP e sem hora do GPS) e que só são enviados
depois de um reinício vão sem `ts`; a regra do IoT Core usa a hora do servidor.

Se o cartão der erro com o receptor ligado (mau contato, cartão retirado), o log mostra
`Erro no cartao` e a fila passa para a flash até reiniciar. O que já estava gravado continua no
cartão e é enviado no próximo boot com o cartão funcionando.

O display mostra o estado da fila na tela inicial (`SD: ok, fila N`, `Sem SD, flash N`,
`SD erro, flash N`; sem a partição `fila`, `SD: sem cartao` ou `SD: falhou (so RAM)`) e, sem
rede, a linha 1 mostra quantos pacotes estão guardados (`Sem rede SD:1234`).

## LED de rede

O LED branco da própria placa (GPIO 35) mostra se os pacotes estão indo para a nuvem:

| LED | Significado |
|---|---|
| Aceso fixo | Com rede: Wi-Fi e AWS conectados, os pacotes estão indo para a nuvem |
| Piscando devagar (1 vez por segundo) | Sem rede: os pacotes ficam guardados na flash e no cartão |
| Piscando rápido | Página de configuração do Wi-Fi aberta |

"Com rede" quer dizer que a AWS está conectada, não só o Wi-Fi: numa rede com login no
navegador ou sem internet, o LED continua piscando. Firmware compilado sem o certificado:
aceso basta o Wi-Fi conectado.

## Parâmetros que precisam bater com o transmissor

Em [main/lora.h](main/lora.h) e [main/lora.c](main/lora.c). Se **qualquer** um for diferente,
o receptor não recebe nada (nem pacotes corrompidos).

| Parâmetro | Valor |
|---|---|
| Frequência (`LORA_FREQ_HZ`) | 915 MHz |
| Modulação | LoRa |
| Spreading factor (`LORA_SF`) | **7** |
| Largura de banda (`LORA_BW`) | 0x04 = 125 kHz |
| Coding rate (`LORA_CR`) | 0x01 = 4/5 |
| Preâmbulo (`LORA_PREAMBULO`) | 8 símbolos |
| Cabeçalho | explícito |
| CRC | ligado |
| IQ | normal |
| Sync word | padrão do SX1262 (0x1424, não alterado) |

Configuração do SX1262 na Heltec V3: TCXO de 1,8 V pelo DIO3, chave de antena pelo DIO2 e
regulador DC-DC. Cada pacote (33 bytes) ocupa o ar por ~72 ms; o transmissor envia um a cada
220 ms (~4,5 por segundo).

## Estrutura do projeto

| Arquivo | Conteúdo |
|---|---|
| [main/pacote.h](main/pacote.h) | Struct `pacote_t` (33 bytes, versão 2) e flags; idêntico ao do transmissor |
| [main/main.c](main/main.c) | Estatísticas, saída serial/display, tarefa de recepção e `app_main` |
| [main/telemetria.c](main/telemetria.c) / [main/telemetria.h](main/telemetria.h) | Decodificação do pacote para unidades normais e o JSON publicado na AWS |
| [main/nuvem.c](main/nuvem.c) / [main/nuvem.h](main/nuvem.h) | Envio para o AWS IoT Core por MQTT: fila em RAM, confirmação (QoS 1) e endpoint/tópico/client id |
| [main/relogio.c](main/relogio.c) / [main/relogio.h](main/relogio.h) | Relógio pelo SNTP ou pela hora do GPS (campo `ts`) |
| [main/voo.c](main/voo.c) / [main/voo.h](main/voo.h) | Id do voo (campo `voo`), salvo na NVS |
| [main/led.c](main/led.c) / [main/led.h](main/led.h) | LED de rede (aceso = com rede, piscando = sem rede) |
| [main/fila.c](main/fila.c) / [main/fila.h](main/fila.h) | Fila de envio: últimos pacotes na RAM; sem rede, grava na flash o que passou de 2 s e em bloco no cartão microSD o que passou de 1 min, com recuperação depois de queda de energia |
| [main/idf_component.yml](main/idf_component.yml) | Componente baixado do registro da Espressif (`espressif/mqtt`) |
| [main/lora.c](main/lora.c) / [main/lora.h](main/lora.h) | Driver do SX1262 por SPI (recepção contínua e transmissão) e parâmetros do rádio |
| [main/oled.c](main/oled.c) / [main/oled.h](main/oled.h) | Driver do SSD1306 por I2C com fonte 5x7 (21 colunas x 8 linhas) |
| [main/rede.c](main/rede.c) / [main/rede.h](main/rede.h) | Wi-Fi: procura as redes salvas, conecta (doméstica ou Enterprise), botão PRG e modo de configuração |
| [main/rede_cfg.c](main/rede_cfg.c) / [main/rede_cfg.h](main/rede_cfg.h) | Redes salvas na NVS (até 5) |
| [main/portal.c](main/portal.c) / [main/portal.h](main/portal.h) | Servidor web e DNS da página de configuração |
| [main/portal.html](main/portal.html) | Página de configuração (embutida no firmware) |
| [partitions.csv](partitions.csv) | Tabela de partições: NVS + app de 3 MB + fila de 1 MB (flash de 8 MB) |
| [main/CMakeLists.txt](main/CMakeLists.txt) | Componentes usados (GPIO, I2C, SPI, Wi-Fi, servidor web, MQTT), certificado da AWS embutido e avisos tratados como erro (`-Wall -Wextra -Werror`) |
| [CMakeLists.txt](CMakeLists.txt) | Projeto `lora-receptor` com `MINIMAL_BUILD`: compila só os componentes necessários |
| [.clangd](.clangd) | Configuração do analisador do editor |

## Configuração

No topo de [main/main.c](main/main.c):

| Define | Padrão | Função |
|---|---|---|
| `RESUMO_A_CADA` | 120 | Pacotes válidos entre cada resumo (120 × 220 ms ≈ 26 s) |
| `RX_TIMEOUT_MS` | 1000 | Tempo de cada espera do `lora_receive` |
| `LOG_LEGIVEL` | 0 | `1` imprime também cada pacote em formato legível (além da linha `TLM:`) |
| `SAIDA_PREFIXO` | `"TLM:"` | Prefixo das linhas de telemetria na serial |

Para mudar **o display**, edite `telemetria_print()`. Use `oled_printf(coluna, linha, ...)`
(coluna 0–20, linha 0–7) entre `oled_clear()` e `oled_update()`. A fonte só tem ASCII, sem acentos.

## Compilar e gravar

Requer **ESP-IDF v6.1**, com o alvo `esp32s3` já definido no `sdkconfig`.

Pela IDE da Espressif, use **Build, Flash and Monitor**. Pelo terminal do ESP-IDF
(troque `COMx` pela porta da placa receptora):

```bash
idf.py -p COMx flash monitor
```

Para sair do monitor, use `Ctrl + ]`.

A primeira gravação depois desta versão troca a tabela de partições (flash de 8 MB). Se a
placa ficar reiniciando, apague tudo e grave de novo: `idf.py -p COMx erase-flash flash monitor`
(isso apaga as redes salvas).

Com duas placas ligadas no mesmo PC, cada uma aparece em uma porta COM diferente. Veja no
Gerenciador de Dispositivos qual é qual e abra um terminal para cada uma. A porta que o
dashboard lê não pode estar aberta ao mesmo tempo no PuTTY ou no `idf.py monitor`.

## Problemas comuns

| Sintoma | Causa / solução |
|---|---|
| `Receptor pronto` e nenhum pacote | Confira se o transmissor mostra `#N enviado`, se os parâmetros de `lora.h` são iguais nos dois projetos e se as duas placas têm antena. Teste primeiro com as placas a 2–5 m. |
| `Pacote corrompido (CRC/cabecalho)` frequente | Sinal fraco (RSSI perto de −120 dBm) ou placas encostadas uma na outra (saturação). Ajuste a distância ou a posição das antenas. |
| `Pacote descartado: N bytes (esperado 33)` esporádico | Pacote de outro aparelho LoRa na mesma frequência. É normal e não atrapalha. |
| `Pacote descartado: N bytes (esperado 33)` em **todos** os pacotes | O transmissor está com um formato antigo (linha de texto de ~85 bytes ou binário de outro tamanho). Grave a versão atual nas **duas** placas. |
| `Pacote descartado: versao X (esperada 2)` | Transmissor e receptor têm `pacote.h` diferentes (por exemplo, só uma das placas foi atualizada). Copie o mesmo arquivo para os dois projetos e grave as duas placas. |
| Nenhum pacote depois da atualização | Transmissor e receptor precisam estar ambos em **SF7**. Uma placa antiga em SF9 não conversa com uma nova em SF7. |
| `ROLL`, `PITCH`, `RUMO` e `ACC:` sempre zerados | O GY-91 do transmissor falhou ou não está ligado. Veja o log do transmissor (`Falha ao iniciar o GY-91`). |
| `ALT_BAR` "andando" com o transmissor parado | Nos primeiros minutos o barômetro aquece e deriva, e o GPS só corrige isso devagar. Dentro de casa a altitude do GPS é ruim e pode puxar a altura alguns metros: teste a céu aberto. O zero é o lugar em que o transmissor ligou. |
| `Perdidos` aumentando | Pacotes que não chegaram (distância, obstáculos, interferência). Veja RSSI e SNR no resumo. |
| `Contador voltou ... transmissor reiniciado?` | O transmissor foi reiniciado e o contador recomeçou em 0. É só um aviso. |
| `TX sem posicao` / `LAT` e `LON` zerados | O rádio funciona, mas o GPS do transmissor ainda não tem posição aprovada. Leve-o para o céu aberto. |
| `Sem hora` / `DATA` = `00/00/0000 00:00:00` | O GPS do transmissor ainda não recebeu a hora dos satélites ou parou de mandar dados. |
| `Falha ao iniciar o radio: ESP_ERR_NOT_FOUND` | O SX1262 não respondeu pelo SPI. Confira se a placa é a V3. |
| `Falha ao iniciar o display` | O I2C não encontrou o OLED. Confira se a placa é a V3 (pinos 17/18/21). O receptor continua funcionando pela serial. |
| `WiFi: sem rede` com a rede ao alcance | O ESP32 só enxerga redes de **2,4 GHz**. Confira o nome exato (maiúsculas contam) na página. |
| Enterprise não conecta (`usuario/senha recusados`) | Usuário ou senha errados, ou método diferente: teste PEAP, TTLS/MSCHAPv2 e TTLS/PAP. Use o usuário exatamente como no celular. |
| A página não abre sozinha no celular | Desligue os dados móveis ou acesse `http://192.168.4.1` no navegador. |
| `AWS: falhou (log)` com `esp-tls ... socket` no log | Sem internet de verdade (rede com login no navegador), certificado inativo no console da AWS ou client id fora da policy. Confira também se a ponte da serial não está rodando ao mesmo tempo. |
| `AWS: conectando...` que nunca conecta | A rede pode bloquear a porta 443 para fora (raro). Teste com o roteador do celular. |
| `descartados` aumentando no log `NUVEM` | Sem cartão: ficou mais de ~40 min sem conexão com a AWS e os pacotes mais antigos se perderam (continuam no log de voo do transmissor). Use o cartão microSD. |
| `Sem a particao "fila" na flash` no log | O receptor foi gravado com a tabela de partições antiga: grave de novo com `idf.py -p COMx flash` (grava a tabela nova). |
| `Sem cartao microSD (...)` no log com o cartão colocado | Confira a ligação (VCC no **5V**, MISO 7, MOSI 6, SCK 5, CS 4), se o cartão está em **FAT32** e se foi colocado antes de ligar. `ESP_ERR_TIMEOUT`/`0x107` costuma ser fio solto; `ESP_FAIL` costuma ser cartão sem FAT32. |
| `Erro no cartao (...)` com o receptor ligado | Mau contato ou cartão retirado. A fila passa para a flash; reinicie o receptor com o cartão bem encaixado. |
| `Compilando SEM o envio para a AWS` ao compilar | Faltam os arquivos em `certificados/` (veja [Certificado na compilação](#certificado-na-compilação)). |
| `Could not open COM.. Acesso negado` | A porta está aberta por outro programa (PuTTY, monitor serial, dashboard). Feche-o e grave de novo. |
| Aviso de Unicode do `idf.py` | Só afeta o terminal do Windows. Ative "UTF-8 Beta" nas configurações regionais ou defina `PYTHONUTF8=1`. |
| Editor acusa `stddef.h file not found` | O [.clangd](.clangd) aponta `-resource-dir` para o `esp-clang`; ajuste a versão no caminho se atualizar as ferramentas. |

## Próximos passos

- Calcular a distância e a direção até o transmissor a partir de uma posição fixa.
- Gravar as linhas recebidas em CSV para análise depois do voo.

## Licença

Domínio público ou CC0, conforme o arquivo [LICENSE](LICENSE).
