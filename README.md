# Telemetria da EPAER

Projeto desenvolvido no semestre 2026/2, no âmbito das disciplinas de **Desenvolvimento de
Aplicações para Internet das Coisas** e **Oficina de Integração**, do curso de Engenharia de
Computação da Universidade Tecnológica Federal do Paraná (UTFPR), Campus Pato Branco.

## Integrantes de Internet das Coisas

- Laura Copetti
- Entony Siminhuk
- Lorenzo Bonetti

## Integrantes de Oficina de Integração

- Laura Copetti
- Entony Siminhuk
- Isaque Santana

## Sobre o projeto

O sistema foi desenvolvido para a EPAER, Equipe Patobranquense de AeroDesign. O transmissor,
embarcado no aeromodelo, envia as medições por **LoRa** (915 MHz) à estação de solo, que as
publica por **MQTT** no **AWS IoT Core**. O painel web permite acompanhar os voos ao vivo e rever
os trajetos. Os testes em movimento foram feitos com o transmissor em um carro; o ensaio em voo
é a próxima etapa (veja [Testes realizados e próximos passos](#testes-realizados-e-próximos-passos)).

**Painel online:** https://main.dw0xmioifo49q.amplifyapp.com

![Fluxo completo da telemetria](Docs/03_fluxo_completo.png)

## Sumário

1. [Contexto](#contexto)
2. [O que o sistema faz](#o-que-o-sistema-faz)
3. [Conteúdo do repositório](#conteúdo-do-repositório)
4. [Materiais](#materiais)
5. [Arquitetura do hardware](#arquitetura-do-hardware)
6. [Montagem](#montagem)
7. [Arquitetura do software](#arquitetura-do-software)
8. [Dependências](#dependências)
9. [Como executar](#como-executar)
10. [Arquivos de configuração](#arquivos-de-configuração)
11. [Formato dos dados](#formato-dos-dados)
12. [Testes realizados e próximos passos](#testes-realizados-e-próximos-passos)
13. [Uso de inteligência artificial generativa](#uso-de-inteligência-artificial-generativa)
14. [Licença](#licença)

## Contexto

A EPAER é um projeto de extensão em que os alunos desenvolvem aeromodelos para a competição
**SAE Brasil AeroDesign**.

- **Problema:** nos testes e nas competições, a equipe não tem informações objetivas sobre o
  comportamento da aeronave durante o voo.
- **Por que importa:** sem esses dados, fica difícil analisar o voo e identificar melhorias no projeto.
- **Solução:** um transmissor embarcado mede posição, velocidade, atitude, altura e aceleração e
  envia tudo por LoRa a uma estação de solo, que publica na nuvem. Qualquer pessoa da equipe
  acompanha o voo pelo navegador, ao vivo ou depois.

## O que o sistema faz

```
Coletar (sensores) → Transmitir (LoRa) → Publicar (MQTT/TLS) → Armazenar (DynamoDB) → Visualizar (dashboard)
```

| Categoria | Dados | Origem |
|---|---|---|
| Posição e velocidade | latitude, longitude, velocidade sobre o solo, satélites, data e hora | GPS NEO-6M (5 Hz), filtrado por qualidade |
| Atitude | roll, pitch (filtro complementar) e rumo magnético | GY-91: MPU9250 + AK8963 (100 Hz) |
| Altura | altura sobre o solo: barômetro corrigido pelo GPS | GY-91: BMP280 + GPS |
| Carga | aceleração nos 3 eixos (g) | GY-91: MPU9250 |
| Enlace | RSSI, SNR, pacotes perdidos e corrompidos | Rádio SX1262 da estação |

- **4,5 pacotes por segundo** (um a cada 220 ms), pacote binário de **33 bytes**.
- Estação de solo com **fila em RAM, flash e cartão microSD**: sem internet, nada se perde e
  tudo é reenviado em ordem quando a conexão volta.
- Dashboard com mapa, horizonte artificial, bússola, gráficos, painel do enlace, **replay** de
  voos antigos e **exportação em CSV**.

## Conteúdo do repositório

| Pasta / arquivo | O que é | Documentação |
|---|---|---|
| [`transmissor/`](transmissor) | **Firmware** do transmissor embarcado (ESP-IDF, C) | [transmissor/README.md](transmissor/README.md) |
| [`transmissor/ferramentas/decodifica_log.py`](transmissor/ferramentas/decodifica_log.py) | Converte o log de voo gravado na flash em CSV | [seção "Log em flash"](transmissor/README.md#log-em-flash) |
| [`receptor/`](receptor) | **Firmware** da estação de solo: LoRa → Wi-Fi/MQTT → AWS (ESP-IDF, C) | [receptor/README.md](receptor/README.md) |
| [`dashboard/`](dashboard) | **Software** web: página estática (HTML, CSS, JavaScript) | [dashboard/README.md](dashboard/README.md) |
| [`nuvem/`](nuvem) | **Software** da nuvem e do PC: Lambda da API, ponte da serial, simulador de voo, scripts de publicação | [dashboard/README.md](dashboard/README.md#receptor-real-ponte-da-serial-para-a-aws) |
| [`config_exemplo/`](config_exemplo) | **Arquivos de configuração de exemplo**: policy, regra do IoT, tabela, permissões | [config_exemplo/README.md](config_exemplo/README.md) |
| [`Docs/`](Docs) | Diagramas da arquitetura e imagens | — |
| [`Iniciar_Ponte.bat`](Iniciar_Ponte.bat) | Atalho do Windows para a ponte da serial (alternativa ao Wi-Fi do receptor) | [dashboard/README.md](dashboard/README.md#uso-no-dia-a-dia-iniciar_pontebat) |
| [`DADOS_PARA_DASHBOARD.md`](DADOS_PARA_DASHBOARD.md) | Formato completo dos dados, da serial ao JSON | — |
| [`captura_bancada.txt`](captura_bancada.txt), [`InformacoesGPSParado.txt`](InformacoesGPSParado.txt) | Capturas reais da serial do receptor, para testar sem hardware | [Como executar](#4-testar-sem-hardware) |

## Materiais

### Transmissor (a bordo do aeromodelo)

| Qtd. | Componente | Função |
|---|---|---|
| 1 | **Heltec WiFi LoRa 32 V3** (ESP32-S3 + rádio LoRa SX1262 + OLED 0,96") | Microcontrolador, rádio e display |
| 1 | Antena 915 MHz com conector IPEX/U.FL (vem com a placa) | Enlace LoRa |
| 1 | **GPS u-blox NEO-6M** (módulo GY-GPS6MV2) com antena cerâmica | Posição, velocidade e hora |
| 1 | **GY-91** (MPU9250 + BMP280) | Acelerômetro, giroscópio, magnetômetro e barômetro |
| 1 | Placa perfurada, barras de pinos e fios | Ligação dos módulos |
| 1 | Caixa impressa em 3D (bandeja deslizante, janela do display) | Fixação no aeromodelo ([imagem](Docs/06_caixa_3d.png)) |
| 1 | Alimentação: bateria LiPo 1S 3,7 V no conector de bateria da Heltec, ou 5 V pela USB-C | Energia a bordo |

### Estação de solo

| Qtd. | Componente | Função |
|---|---|---|
| 1 | **Heltec WiFi LoRa 32 V3** + antena 915 MHz | Recebe o LoRa e envia por Wi-Fi |
| 1 | Módulo **microSD** SPI de 6 pinos ("MicroSD Card Adapter") + cartão de até 32 GB em FAT32 | Fila longa sem internet (**opcional**) |
| 1 | Cabo USB-C e carregador, power bank ou notebook | Alimentação (e serial, se usar a ponte) |
| — | Rede Wi-Fi de 2,4 GHz com internet (doméstica, roteador do celular ou `eduroam`) | Acesso à AWS |

### Nuvem e software (sem custo de hardware)

| Serviço / biblioteca | Função |
|---|---|
| AWS IoT Core | Recebe as mensagens MQTT (certificado X.509) |
| AWS DynamoDB | Banco de dados dos voos (tabela `epaer-telemetria`) |
| AWS Lambda (`epaer-api`) | API somente leitura para o dashboard |
| AWS Amplify Hosting | Hospedagem da página |
| Leaflet 1.9.4 e Chart.js 4.4.7 | Mapa e gráficos do dashboard (carregados por CDN) |

## Arquitetura do hardware

A mesma placa, a **Heltec WiFi LoRa 32 V3**, é usada nas duas pontas: ela já tem o ESP32-S3
(com Wi-Fi), o rádio LoRa SX1262, o display OLED e o conector de antena. Isso simplifica o
desenvolvimento e garante rádios configurados de forma idêntica.

### Transmissor

![Hardware do transmissor](Docs/01_transmissor.png)

| Periférico | Barramento | GPIO do ESP32-S3 |
|---|---|---|
| GPS NEO-6M | UART1, 38400 baud (configurado por UBX no boot) | 4 (RX ← TX do GPS), 5 (TX → RX do GPS) |
| GY-91 | I2C_NUM_1, 400 kHz | 40 (SDA), 41 (SCL) |
| OLED SSD1306 (da placa) | I2C_NUM_0 | 17 (SDA), 18 (SCL), 21 (RST) |
| Rádio SX1262 (da placa) | SPI2 | 8 NSS, 9 SCK, 10 MOSI, 11 MISO, 12 RST, 13 BUSY, 14 DIO1 |
| LED branco (da placa): estado do GPS | GPIO | 35 |
| Vext: alimentação do OLED | GPIO | 36 (LOW = ligado) |

### Estação de solo (receptor)

![Hardware da estação de solo](Docs/02_receptor.png)

| Periférico | Barramento | GPIO do ESP32-S3 |
|---|---|---|
| Rádio SX1262 (da placa) | SPI2 | 8 NSS, 9 SCK, 10 MOSI, 11 MISO, 12 RST, 13 BUSY, 14 DIO1 |
| Cartão microSD (opcional) | SPI3 | 4 CS, 5 SCK, 6 MOSI, 7 MISO |
| OLED SSD1306 (da placa) | I2C_NUM_0 | 17 (SDA), 18 (SCL), 21 (RST) |
| LED branco (da placa): estado da nuvem | GPIO | 35 |
| Botão PRG (da placa): configurar o Wi-Fi | GPIO | 0 |
| Wi-Fi 2,4 GHz | interno | — |

### Enlace de rádio (igual nas duas placas)

| Parâmetro | Valor |
|---|---|
| Frequência | 915 MHz (faixa ISM do Brasil) |
| Spreading factor / largura de banda / coding rate | SF7 / 125 kHz / 4/5 |
| Potência do transmissor | 17 dBm |
| Preâmbulo, cabeçalho, CRC | 8 símbolos, explícito, ligado |
| Tempo no ar | ~72 ms por pacote de 33 bytes (~33% do tempo, a 4,5 pacotes/s) |
| Sensibilidade | ~−123 dBm |

### Nuvem

![Arquitetura na AWS](Docs/04_arquitetura_aws.png)

## Montagem

> **Nunca ligue uma placa sem a antena LoRa conectada.** A potência refletida pode danificar o SX1262.

Os esquemáticos abaixo foram feitos no **EasyEDA** antes de soldar as placas e serviram de guia
para a montagem. As tabelas de ligação de cada placa repetem o que eles mostram.

### Transmissor

![Esquemático do transmissor (EasyEDA)](Docs/07_esquematico_transmissor.jpg)

1. Solde a Heltec V3, o GY-91 e o GPS na placa perfurada, com fios curtos, seguindo o esquemático.
2. Faça as ligações:

   | GPS NEO-6M | Heltec V3 |
   |---|---|
   | TX | GPIO 4 |
   | RX | GPIO 5 |
   | VCC | 3V3 (não use o Vext: ele também alimenta o OLED) |
   | GND | GND |

   | GY-91 | Heltec V3 |
   |---|---|
   | VIN | 3V3 |
   | GND | GND |
   | SDA | GPIO 40 |
   | SCL | GPIO 41 |
   | 3V3, SAO/SDO, NCS, CSB | não ligar (MPU em `0x68`, BMP280 em `0x76`) |

3. Rosqueie a antena LoRa no conector da placa e deixe a antena do GPS voltada para o céu.
4. Monte o conjunto na caixa impressa em 3D: a bandeja deslizante leva a placa e a tampa frontal,
   com janela para o display e furos para o botão, a USB e a antena. Assim o transmissor sai do
   aeromodelo sem desmontar a eletrônica.
5. Fixe o GY-91 alinhado com o avião: **eixo X para o nariz, Y para a asa esquerda, Z para cima**.
   Roll positivo = asa direita desce; pitch positivo = nariz desce.

![Caixa do transmissor](Docs/06_caixa_3d.png)

### Estação de solo

![Esquemático da estação de solo com o módulo microSD (EasyEDA)](Docs/08_esquematico_receptor.jpg)

1. Rosqueie a antena LoRa.
2. (Opcional) Ligue o módulo microSD, como no esquemático:

   | Módulo microSD | Heltec V3 |
   |---|---|
   | VCC | **5V** (o módulo tem regulador; em 3V3 não funciona direito) |
   | GND | GND |
   | CS | GPIO 4 |
   | SCK | GPIO 5 |
   | MOSI | GPIO 6 |
   | MISO | GPIO 7 |

3. Formate o cartão em **FAT32** e coloque-o **antes** de ligar a placa.
4. Alimente pela USB-C. Deixe a estação em local alto e com visada para a área de voo.

## Arquitetura do software

O sistema tem quatro camadas: **dispositivo** (transmissor), **borda** (estação de solo),
**nuvem** (AWS) e **aplicação** (dashboard). Os firmwares são escritos em **C sobre o ESP-IDF
v6.1 e o FreeRTOS**, com uma tarefa para cada função.

### Firmware do transmissor ([`transmissor/`](transmissor))

```
NEO-6M ─UART─> gps_task ─> parser NMEA ─> filtro de qualidade ─┐
                                                               ├─> lora_tx_task (220 ms) ─> pacote_t 33 B ─> SX1262
GY-91 ─I2C──> imu_task (100 Hz) ─> filtro complementar ────────┤      └─> fusão de altura (barômetro + GPS)
                                                               ├─> display_task ─> OLED
                                                               └─> flog_task ─> log de voo na flash (~30 min)
```

| Tarefa | Prioridade | O que faz |
|---|---|---|
| `imu_task` | 6 (núcleo 1) | Lê o GY-91 a 100 Hz; calcula roll e pitch (filtro complementar, α = 0,98), rumo compensado pela inclinação e altitude barométrica |
| `gps_task` | 5 | Configura o NEO-6M por UBX (38400 baud, 5 Hz, modelo aéreo, só fix 3D), interpreta RMC/GGA/GSA/GST e aprova a posição só com fix 3D, ≥ 5 satélites, HDOP ≤ 2,5, erro ≤ 10 m e 5 leituras estáveis |
| `lora_tx_task` | 4 | A cada 220 ms junta GPS e IMU, calcula a altura sobre o solo e envia o `pacote_t` binário |
| `display_task` | 3 | Alterna duas telas no OLED (GPS e GY-91) |
| `flog_task` | 2 | Grava na flash IMU (100 Hz), barômetro (25 Hz) e todas as épocas do GPS, para análise depois do voo |
| `gps_led` | 1 | LED: fixo = posição aprovada; pisca devagar = sem posição; pisca rápido = GPS sem dados |

Principais módulos: `main.c` (GPS, rádio, display), `gy91.c` (driver do sensor), `imu.c`
(atitude), `gps_filtro.c` (validação), `altitude.c` (fusão barômetro + GPS), `lora.c` (driver do
SX1262), `flog.c` (log em flash), `pacote.h` (formato do pacote).

### Firmware da estação de solo ([`receptor/`](receptor))

```
SX1262 ─> lora_rx_task ─> valida (CRC, 33 B, versão) ─> decodifica ─┬─> serial USB (TLM:/EXT:/ACC:)
                                                                    ├─> OLED
                                                                    └─> fila (RAM → flash → microSD)
                                                                           └─> nuvem_task ─MQTT/TLS 443, QoS 1─> AWS IoT Core
rede_task (Wi-Fi, até 5 redes, WPA2 e Enterprise) · portal (página de configuração pelo celular) · SNTP
```

| Tarefa | Prioridade | O que faz |
|---|---|---|
| `lora_rx_task` | 5 | Recepção contínua; descarta pacotes corrompidos ou de outra versão, conta perdas pelo contador, nomeia o voo e mostra no OLED e na serial |
| `nuvem_task` | 4 | Conecta no AWS IoT Core (TLS mútuo, porta 443, ALPN `x-amzn-mqtt-ca`) e publica cada pacote em JSON no tópico `epaer/telemetria`; só tira da fila o que a AWS confirmou (PUBACK) |
| `rede_task` | 4 | Procura as redes salvas e conecta na mais forte |
| `fila_task` | 3 | Sem confirmação há 2 s, grava na flash; há 1 min, grava em bloco no microSD; reenvia em ordem quando a rede volta |
| `botao_task`, `dns_task` | 3 | Botão PRG (3 s) abre a página de configuração do Wi-Fi (ponto de acesso + DNS cativo) |
| `led_task` | 2 | LED: fixo = enviando para a AWS; pisca devagar = sem rede; pisca rápido = configurando |

### Nuvem ([`nuvem/`](nuvem))

| Componente | Detalhe |
|---|---|
| **AWS IoT Core** (us-east-2) | Certificado X.509 com policy que só permite o client id `epaer-estacao-solo` e o tópico `epaer/telemetria` |
| **Regra do IoT** | `SELECT *, CASE isUndefined(ts) WHEN true THEN timestamp() ELSE ts END AS ts FROM 'epaer/telemetria'` → DynamoDB |
| **DynamoDB** `epaer-telemetria` | Chave `voo` + `ts` (ms): reenviar o mesmo pacote sobrescreve o mesmo item, sem duplicar |
| **Lambda** `epaer-api` ([código](nuvem/lambda_api/lambda_function.py)) | Python + boto3, *Function URL* somente leitura: lista de voos ou pontos de um voo com `ts > desde`. CORS restrito ([cors.json](nuvem/lambda_api/cors.json)) |
| **Amplify Hosting** | Serve a página do dashboard ([publicar_dashboard.ps1](nuvem/publicar_dashboard.ps1)) |
| [ponte_serial.py](nuvem/ponte_serial.py) | Alternativa ao Wi-Fi: lê a serial do receptor num PC e publica no IoT Core, com fila em disco |
| [simulador_voo.py](nuvem/simulador_voo.py) | Publica um voo simulado para testar a nuvem e o dashboard sem o avião |
| [ajustar_regra_iot.py](nuvem/ajustar_regra_iot.py) | Ajusta o SQL da regra do IoT para usar o `ts` do pacote |

### Dashboard ([`dashboard/`](dashboard))

Página estática, sem etapa de build e sem nenhuma chave da AWS. Consulta a Lambda a cada 1 s,
pedindo só os pontos novos.

| Módulo | Função |
|---|---|
| `js/app.js` | Ciclo principal: lista de voos, consulta, cartões com os valores atuais |
| `js/dados.js` / `js/config.js` | Acesso à API e configuração (URL, intervalos) |
| `js/mapa.js` / `js/geo.js` | Trajetória no Leaflet, colorida pela altura; distância até a estação |
| `js/atitude.js` | Horizonte artificial e bússola |
| `js/graficos.js` | Gráficos no tempo (Chart.js): altura, velocidade, atitude, aceleração, sinal |
| `js/enlace.js` | RSSI, SNR e pacotes perdidos |
| `js/replay.js` / `js/exportar.js` | Rever um voo antigo e exportar CSV |

![Dashboard](Docs/05_dashboard.png)

## Dependências

| Para | Precisa | Versão / observação |
|---|---|---|
| Compilar os firmwares | [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) (pela Espressif IDE, extensão do VS Code ou terminal) | **v6.1**, alvo `esp32s3` (já definido no `sdkconfig`) |
| Firmware do receptor | Componente `espressif/mqtt` | `^1.0.0`, baixado sozinho pelo Component Manager na primeira compilação ([idf_component.yml](receptor/main/idf_component.yml)) |
| Gravar as placas | Driver USB da Heltec V3 (CP210x) | Normalmente instalado sozinho pelo Windows |
| Scripts Python (ponte, simulador, decodificador do log) | Python ≥ 3.10; recomendado o [uv](https://docs.astral.sh/uv/) | O `uv run` instala sozinho as dependências declaradas no topo de cada script: `boto3[crt]`, `pyserial` |
| Decodificar o log de voo | `esptool` (vem com o ESP-IDF) | — |
| Rodar o dashboard no PC | Python 3 (só a biblioteca padrão) e um navegador | — |
| Publicar na AWS / simulador | [AWS CLI v2](https://aws.amazon.com/cli/) com login (`aws login`) | Só para quem administra a nuvem |
| Envio do receptor para a AWS | Certificado do AWS IoT na pasta `certificados/` | Fora do git; veja [config_exemplo](config_exemplo/README.md#pasta-certificados-não-vai-para-o-git) |

## Como executar

### 1. Gravar os firmwares

Abra cada projeto no **terminal do ESP-IDF** (ou na Espressif IDE: *Build, Flash and Monitor*).
Troque `COMx` pela porta de cada placa (Gerenciador de Dispositivos).

**Transmissor:**

```powershell
cd transmissor
idf.py -p COMx flash monitor
```

Na **primeira gravação**, apague a partição do log de voo (a placa pode ter lixo de outro firmware):

```powershell
python -m esptool --chip esp32s3 -p COMx erase-region 0x190000 0x670000
```

**Estação de solo** (para enviar à AWS, coloque antes os arquivos do certificado em
`certificados/`, na raiz do repositório; sem eles o firmware compila e funciona só pela serial e
pelo display):

```powershell
cd receptor
idf.py -p COMy flash monitor
```

Se for a primeira gravação nessa placa e ela ficar reiniciando, use
`idf.py -p COMy erase-flash flash monitor`. Para sair do monitor: `Ctrl + ]`.

### 2. Configurar o Wi-Fi da estação (pelo celular)

1. Ligue a estação. Sem rede salva, a página de configuração abre sozinha; com redes salvas,
   **segure o botão PRG por 3 s**.
2. O display mostra a rede e a senha da estação (ex.: `Epaer-Receptor-1A2B` / `epaer1a2b`).
   Conecte o celular nela; a página abre sozinha (ou acesse `http://192.168.4.1`).
3. Toque em **Procurar**, escolha a rede de 2,4 GHz e digite a senha (para `eduroam`, usuário e
   senha da instituição, método **PEAP**). Toque em **Concluir e conectar**.
4. A linha 1 do display mostra `AWS: ok` e o LED branco fica **aceso fixo** quando os pacotes
   estão chegando à nuvem.

### 3. Usar em campo

1. Ligue o **transmissor no chão, no ponto de decolagem, parado por ~2 s** (calibra o
   giroscópio e define o zero da altura).
2. Espere o LED do transmissor ficar **aceso fixo** (posição GPS aprovada; de 1 a 5 min a céu aberto).
3. Ligue a estação de solo. Ela mostra no display o pacote recebido, RSSI, SNR e perdas.
4. Abra o **dashboard**: https://main.dw0xmioifo49q.amplifyapp.com. O voo aparece na lista com o
   nome da data e hora (ex.: `2026-12-06_15h30`) e é acompanhado ao vivo.
5. Depois do voo, escolha o voo na lista para o **replay** ou exporte o **CSV**.

**Sem Wi-Fi na estação:** os pacotes ficam guardados (flash e microSD) e são enviados quando a
rede voltar. Outra opção é ligar a estação num notebook com internet e rodar a **ponte da serial**
(dois cliques em [Iniciar_Ponte.bat](Iniciar_Ponte.bat), ou `uv run nuvem/ponte_serial.py`).
Não rode a ponte com a estação conectada à AWS pelo Wi-Fi: as duas usam o mesmo client id.

**Log completo do voo** (IMU a 100 Hz, GPS a 5 Hz), ligando o transmissor no PC depois do voo:

```powershell
python -m esptool --chip esp32s3 -p COMx -b 921600 read-flash 0x190000 0x670000 log.bin
python transmissor/ferramentas/decodifica_log.py log.bin saida_log
```

### 4. Testar sem hardware

**Dashboard no computador** (lê os voos reais da AWS):

```powershell
cd dashboard
python servir.py
```

Abra http://localhost:8123. O servidor local é necessário porque o navegador bloqueia módulos
JavaScript abertos direto do arquivo.

**Ler uma captura real da serial, sem publicar nada** (só mostra o JSON de cada pacote):

```powershell
uv run nuvem/ponte_serial.py --arquivo captura_bancada.txt --sem-publicar
```

**Voo simulado publicado na AWS** (precisa do login da AWS CLI):

```powershell
uv run nuvem/simulador_voo.py --duracao 180
```

## Arquivos de configuração

Os exemplos estão em [`config_exemplo/`](config_exemplo), com instruções para montar a nuvem em
outra conta da AWS:

| Arquivo | Conteúdo |
|---|---|
| [politica_iot.json](config_exemplo/politica_iot.json) | Policy do certificado do IoT Core (client id e tópico) |
| [regra_iot.json](config_exemplo/regra_iot.json) | Regra do IoT Core → DynamoDB |
| [tabela_dynamodb.json](config_exemplo/tabela_dynamodb.json) | Tabela `epaer-telemetria` |
| [politica_lambda.json](config_exemplo/politica_lambda.json) | Permissão de leitura da Lambda |
| [pacote_exemplo.json](config_exemplo/pacote_exemplo.json) | Mensagem de exemplo publicada no tópico |

Configurações dos firmwares e do dashboard (ficam no código, com valores padrão funcionando):

| Arquivo | O que se configura |
|---|---|
| [transmissor/main/main.c](transmissor/main/main.c) | Pinos do GPS, taxa (5 Hz), fuso horário, intervalo do LoRa (220 ms), saída CSV |
| [transmissor/main/gps_filtro.h](transmissor/main/gps_filtro.h) | Critérios de qualidade do GPS |
| [transmissor/main/imu.h](transmissor/main/imu.h) / [altitude.h](transmissor/main/altitude.h) | Filtro complementar, calibração do magnetômetro, fusão da altura |
| [transmissor/main/lora.h](transmissor/main/lora.h) / [receptor/main/lora.h](receptor/main/lora.h) | Rádio (frequência, SF, banda, potência): **iguais nas duas placas** |
| [receptor/main/nuvem.h](receptor/main/nuvem.h) | Endpoint do IoT Core, porta, tópico e client id |
| `*/partitions.csv`, `*/sdkconfig` | Partições da flash e configuração do ESP-IDF |
| [dashboard/js/config.js](dashboard/js/config.js) | URL da API e intervalos de consulta |
| Wi-Fi da estação | Pela página de configuração (celular); fica salvo na NVS da placa, nunca no código |

## Formato dos dados

O transmissor envia a struct binária `pacote_t` de **33 bytes** (versão 2), definida em
`pacote.h` (**idêntico** nos dois firmwares): contador, data e hora, latitude, longitude,
satélites, velocidade, roll, pitch, rumo, altura sobre o solo, aceleração nos 3 eixos e um byte
de `flags` que diz quais campos têm dado real. A estação publica cada pacote como JSON:

```json
{"voo":"2026-12-02_16h01","seq":42,"data":"02/12/2026 16:01:05","lat":-26.229174,"lon":-52.672226,
 "sats":9,"vel":12.35,"roll":1.4,"pitch":6.6,"rumo":285.0,"alt_solo":25.30,
 "ax":0.012,"ay":-0.034,"az":1.002,"flags":191,"rssi":-48,"snr":12.5,"ts":1764702065123}
```

Detalhes campo a campo: [formato do pacote binário](transmissor/README.md#formato-do-pacote-binário-33-bytes),
[linhas da serial](receptor/README.md#formato-da-telemetria) e
[DADOS_PARA_DASHBOARD.md](DADOS_PARA_DASHBOARD.md).

> Uma mudança em `pacote.h` deve alterar os dois firmwares **no mesmo commit** e subir
> `PACOTE_VERSAO`; as duas placas precisam ser gravadas juntas.

## Testes realizados e próximos passos

### Testes em solo (realizados)

Todos os ensaios foram feitos **em solo**. Os pacotes perdidos foram contados pelos números que
faltam no contador, e a distância foi calculada pelas posições do GPS.

| Ensaio | Data | Como foi | Resultado |
|---|---|---|---|
| **T1 – aeromodelo parado** | 02/12/2026, 63 s | Transmissor no aeromodelo parado, receptor ligado ao computador | 288 pacotes recebidos, **nenhuma perda**. GPS ainda sem posição aprovada: o painel deixou o mapa vazio em vez de mostrar posição falsa. Carga de 1,006 g; altura entre −2,8 e −1,8 m (deriva do barômetro sem correção do GPS) |
| **T2 – afastamento a pé** | 02/12/2026, 10 min | Transmissor levado a pé, ida e volta, até 142 m do receptor | Perda total de **1,6%** (43 de 2717). Uma única perda até ~120 m; 40 perdas entre 119 e 142 m, com RSSI médio de ~−100 dBm (percurso obstruído) |
| **T3 – ensaio com carro** | 06/12/2026, 14 min | Transmissor dentro de um carro, estação parada enviando à AWS; duas voltas, até ~200 m e ~460 m | **3570 de 3883** pacotes chegaram ao banco: perda de **8,1%**, média de **4,2 pacotes/s**, 99,8% com todos os dados válidos. Perda de até 1% a menos de 100 m, 6% entre 100 e 200 m, 25% entre 200 e 300 m e mais de 60% além de 300 m |

Observações do T3:

- Com as duas antenas perto do chão e o caminho bloqueado por prédios e vegetação, a região de
  operação (perda abaixo de 5%) foi até cerca de **150 m**.
- Houve uma falha de 26 pacotes seguidos com o carro parado a menos de 1 m da estação. As causas
  possíveis são saturação do receptor ou recepção travada; os dados não permitem distinguir.
- A altura marcou −5,3 m ao voltar ao ponto de partida, 14 min depois: um erro de ~6 m acumulado,
  esperado com a correção lenta pelo GPS.

Testes complementares, sem o avião:

- **Voo simulado de 1 h** (16.200 pacotes, [simulador_voo.py](nuvem/simulador_voo.py)): o painel
  abriu o voo em ~0,1 s, e cada atualização ao vivo levou ~40 ms.
- **Simulação da altura** em um voo de 12 min: a fusão barômetro + GPS manteve o erro em ~1 m,
  contra 10 m do barômetro sozinho ([detalhes](transmissor/README.md#altura-sobre-o-solo)).

### Voos previstos (ainda não realizados)

Nenhum ensaio foi feito em voo. O alcance e as medidas de atitude e altura **ainda não foram
avaliados nas condições reais**. Com o avião dezenas de metros acima do solo e com visada direta
para a estação, espera-se um alcance bem maior que o do T3, o que precisa ser verificado.

Próximos passos:

- Testar em voo, com a antena da estação elevada, para medir o alcance real.
- Medir o atraso entre a medição e a exibição no painel.
- Testar a fila da estação com quedas de internet controladas (implementada, mas não testada).
- Calibrar a bússola (`IMU_MAG_OFFSET_*`), o que não foi feito nos ensaios.
- Incluir o monitoramento de tensão e corrente da bateria, previsto no plano inicial.

## Uso de inteligência artificial generativa

O projeto foi desenvolvido pela equipe. Usamos o **Claude Code** (Anthropic), com o modelo
**Claude Opus 5.5**, como **ferramenta de auxílio** no desenvolvimento do código e da
documentação, da mesma forma que se usa a documentação dos fabricantes ou exemplos de
referência.

A equipe definiu os requisitos e a arquitetura, escolheu os componentes, montou e soldou o
hardware, fez os ensaios e tomou as decisões do projeto. A ferramenta foi usada para:

| Parte | Como a ferramenta auxiliou |
|---|---|
| Firmwares do transmissor e da estação de solo | Sugestões de implementação, revisão de código e ajuda na depuração (GY-91, rádio LoRa, Wi-Fi, envio MQTT e fila sem rede) |
| Painel e nuvem | Sugestões de implementação e revisão dos módulos do painel, da Lambda e dos scripts em Python |
| Documentação | Organização e revisão dos READMEs e dos arquivos de [config_exemplo/](config_exemplo) |

Todo trecho sugerido pela ferramenta foi lido, ajustado quando necessário e testado pela equipe
antes de entrar no repositório:

- **Compilação:** os dois firmwares compilam com os avisos tratados como erro (`-Wall -Wextra -Werror`).
- **Bancada:** com as duas placas gravadas, conferimos os dados no monitor serial, no display e
  no painel; as capturas reais estão em [captura_bancada.txt](captura_bancada.txt) e
  [InformacoesGPSParado.txt](InformacoesGPSParado.txt).
- **Nuvem e painel:** testados com o simulador de voo antes de usar o hardware real.
- **Ensaios em solo:** T1, T2 e T3, com os resultados da seção
  [Testes realizados](#testes-em-solo-realizados).

Os commits feitos com auxílio da ferramenta a partir de dezembro de 2026 trazem a linha
`Assisted-by: Claude Code (Claude Opus 5.5)`, como no projeto LLVM.

## Licença

- [Transmissor](transmissor/LICENSE) e [receptor](receptor/LICENSE): domínio público ou CC0.
- [Painel](dashboard/LICENSE): MIT.
- [Serviços em nuvem](nuvem/LICENSE): MIT.

As dependências (ESP-IDF, `espressif/mqtt`, Leaflet, Chart.js, `boto3`, `pyserial`) mantêm suas
próprias licenças.
