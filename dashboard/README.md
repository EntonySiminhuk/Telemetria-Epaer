# Dashboard de telemetria

Página estática (HTML, CSS e JavaScript, sem etapa de build) que mostra a telemetria do
aeromodelo lida da AWS. Não guarda nenhuma chave da AWS: só chama a URL pública da Lambda
`epaer-api`, que apenas lê a tabela.

```
Receptor --USB--> ponte_serial.py (PC) --HTTPS--> IoT Core (epaer/telemetria) --regra--> DynamoDB (epaer-telemetria)
                                                                                              ^
Esta página --a cada 1 s, só os pontos novos--> Lambda epaer-api -----------------------------+
```

**Online:** https://main.dw0xmioifo49q.amplifyapp.com (AWS Amplify Hosting, us-east-2). Veja
[Publicar online](#publicar-online-aws-amplify) para atualizar a página publicada.

## Dados que a página lê (pacote versão 2)

O formato completo, com a origem de cada campo nas linhas `TLM:`, `EXT:` e `ACC:` do receptor,
está em [DADOS_PARA_DASHBOARD.md](../DADOS_PARA_DASHBOARD.md). Cada mensagem no tópico
`epaer/telemetria` é um JSON por pacote, e o receptor real manda **~4,5 pacotes por segundo**:

```json
{
  "voo": "2026-12-02_16h01", "seq": 2186, "data": "02/12/2026 16:01:47",
  "lat": -26.197828, "lon": -52.691675, "sats": 7, "vel": 1.25,
  "roll": -11.7, "pitch": 25.0, "rumo": 20.0, "alt_solo": -2.40,
  "ax": -0.133, "ay": -0.182, "az": 0.947,
  "flags": 191, "rssi": -59, "snr": 12.2
}
```

| Bit de `flags` | Valor | Campo válido | No dashboard |
|---|---|---|---|
| 0 | 1 | `lat`, `lon` | mapa, distância até a estação |
| 1 | 2 | `data`, `sats` | cartão GPS, hora do último pacote |
| 2 | 4 | `roll`, `pitch` | cartão e horizonte artificial, gráfico |
| 3 | 8 | `rumo` | cartão e bússola |
| 4 | 16 | `alt_solo` (altura sobre o solo, 0 = chão) | cartão, cor da trajetória, gráfico |
| 5 | 32 | `vel` | cartão e gráfico |
| 6 | 64 | — sem uso (era a bateria na versão 1) | ignorado |
| 7 | 128 | `ax`, `ay`, `az` (g) | cartão de carga, gráficos de aceleração |

Um campo sem o bit em `flags` aparece como `—` e interrompe a linha dos gráficos, em vez de
virar um zero falso. **Voos antigos (versão 1)** continuam abrindo: a altura vem do campo antigo
`alt_bar` (o mesmo dado, com outro nome), e as partes de aceleração mostram "Sem dados de
aceleração neste voo".

## Rodar no computador

A página não abre com dois cliques no `index.html`: o navegador bloqueia os módulos
JavaScript vindos de `file://`. É preciso um servidor local, que é o [servir.py](servir.py)
(só usa a biblioteca padrão do Python). Ele desliga o cache do navegador, então depois de
alterar um arquivo basta recarregar a página (F5).

Os caminhos abaixo são de exemplo (usuário `Lbben`). Em outro computador, troque pelo
caminho onde o repositório foi baixado.

### Windows (PowerShell)

```powershell
cd "C:\Users\Lbben\Documents\Faculdade\IoT\EpaerTrabalhoFinal\Telemetria-Epaer-main\dashboard"
uv run --no-project python servir.py
```

Com o Python instalado pelo site python.org, `python servir.py` também funciona. O `uv`
baixa um Python sozinho se não houver nenhum.

### WSL (Ubuntu)

O disco `C:` do Windows aparece no WSL em `/mnt/c`. O Ubuntu já vem com o Python 3:

```bash
cd /mnt/c/Users/Lbben/Documents/Faculdade/IoT/EpaerTrabalhoFinal/Telemetria-Epaer-main/dashboard
python3 servir.py
```

### Abrir a página

Nos dois casos, abra http://localhost:8123 no navegador do Windows. O WSL repassa a porta
para o Windows automaticamente. Para parar o servidor, use `Ctrl+C` no terminal.

| Opção | Para quê |
|---|---|
| `--porta 9000` | Usar outra porta, se a 8123 estiver ocupada. **A página abre, mas não recebe dados**, porque a API só aceita `localhost:8123` e `127.0.0.1:8123` (veja [CORS](#cors-quem-pode-ler-a-api-pelo-navegador)). Para usar outra porta de vez, inclua a nova origem em `nuvem/lambda_api/cors.json` e aplique. |
| `--rede` | Abrir a página em outro aparelho da mesma rede, como o celular, em `http://<IP do PC>:8123`. No Windows, o firewall pede permissão na primeira vez. |

### Voo simulado (para testar sem o avião)

O simulador publica no IoT Core o JSON da versão 2, a ~4,5 pacotes por segundo, com altura,
aceleração (a carga sobe para ~1,1 g nas curvas) e ~3% de pacotes perdidos. Ele usa
o login da AWS CLI, que está configurado no **Windows**: rode-o pelo PowerShell, em outro
terminal, a partir da pasta raiz do repositório.

```powershell
cd "C:\Users\Lbben\Documents\Faculdade\IoT\EpaerTrabalhoFinal\Telemetria-Epaer-main"
uv run nuvem/simulador_voo.py --duracao 180
```

Se aparecer erro de credencial, o login expirou (vale 12 horas). Renove com
`aws login --profile utfpr-projeto`.

No WSL não há AWS CLI nem `uv` instalados. Para rodar o simulador lá, seria preciso instalar os
dois e fazer o `aws login` também dentro do WSL.

## Receptor real: ponte da serial para a AWS

O receptor imprime cada pacote em 3 linhas na serial USB (`TLM:`, `EXT:` e `ACC:`, veja
[DADOS_PARA_DASHBOARD.md](../DADOS_PARA_DASHBOARD.md)). A ponte
[nuvem/ponte_serial.py](../nuvem/ponte_serial.py) roda no computador ligado ao receptor, junta as
3 linhas pelo contador, monta o JSON da versão 2 e publica no IoT Core:

```
Receptor --USB serial--> ponte_serial.py (PC) --internet--> IoT Core --> DynamoDB --> dashboard
```

Ela envia de um destes dois jeitos, escolhido sozinho:

| Jeito | Quando | Login |
|---|---|---|
| **MQTT com certificado do AWS IoT** (porta 443, QoS 1) | Há arquivos em `certificados/`, na raiz do repositório | Nenhum. O certificado vale até 2049 e só pode o que a policy dele permite |
| **HTTPS** (`boto3`, `iot-data.publish`) | Sem certificado, ou com `--https` | `aws login --profile utfpr-projeto`, que vence a cada 12 h |

Com MQTT, os pacotes saem em lotes de até 50 e o IoT Core confirma cada um (PUBACK). Assim a fila
pendente esvazia bem mais rápido que pelo HTTPS, que envia um pedido por pacote.

### Certificado do AWS IoT (MQTT)

1. No console do **IoT Core** (us-east-2), em *Segurança → Certificados*, crie o certificado e baixe
   os arquivos `…-certificate.pem.crt`, `…-private.pem.key` e `AmazonRootCA1.pem`.
2. Copie esses três arquivos para a pasta **`certificados/`**, na raiz do repositório. A pasta está
   no `.gitignore`: **a chave privada nunca pode ir para o git**. Se ela vazar, desative o certificado no console.
3. No console, deixe o certificado **Ativo** e anexe a ele uma **policy** que permita conectar com o
   client id `epaer-estacao-solo` (o padrão da ponte) e publicar no tópico `epaer/telemetria`. A policy
   do projeto é a `epaer-estacao-policy`; ela precisa ter pelo menos isto:

   ```json
   {
     "Version": "2012-10-17",
     "Statement": [
       { "Effect": "Allow", "Action": "iot:Connect",
         "Resource": "arn:aws:iot:us-east-2:189761005183:client/epaer-estacao-solo" },
       { "Effect": "Allow", "Action": "iot:Publish",
         "Resource": "arn:aws:iot:us-east-2:189761005183:topic/epaer/telemetria" }
     ]
   }
   ```

   Se a policy usar outro client id, rode a ponte com `--client-id <nome>`.

Se a policy não permite a conexão, o IoT Core aceita o certificado e logo fecha a conexão. A ponte
mostra `AWS_ERROR_MQTT_UNEXPECTED_HANGUP` e guarda os pacotes no disco. Confira se o certificado
está ativo, se a policy está anexada **a esse certificado** e se o client id e o tópico batem.

O certificado só publica telemetria. Ajustar a regra do IoT (`ajustar_regra_iot.py`, abaixo) e
publicar o dashboard continuam precisando do `aws login`.

### Uso no dia a dia: `Iniciar_Ponte.bat`

1. Dê dois cliques em **`Iniciar_Ponte.bat`**, na raiz do repositório.
2. Ligue o receptor no USB, antes ou depois. A ponte acha a porta COM sozinha e começa a publicar.
3. Para parar, use **Ctrl+C** ou feche a janela.

O `.bat` confere se o `uv` está instalado. Com o certificado em `certificados/`, começa direto.
Sem certificado, se o login da AWS tiver vencido, abre o `aws login` no navegador antes de começar.
Sem certificado, sem AWS CLI ou sem internet, a ponte abre do mesmo jeito e guarda os pacotes no disco. O que vem depois do nome do `.bat` é repassado à ponte
(`Iniciar_Ponte.bat --prefixo teste-`).

Pelo PowerShell, na pasta raiz do repositório, o mesmo comando é:

```powershell
uv run nuvem/ponte_serial.py
```

**Como ela acha o receptor.** A ponte escuta cada porta USB por até 4 s. Uma porta que imprime
`TLM:`/`EXT:`/`ACC:` ou o log `RX:` é o receptor. Uma que imprime `CSV,` ou os logs `GPS:`/`IMU:`/`FLOG:`
é o transmissor e fica de fora até ser desligada. Um receptor ligado com o transmissor desligado não
imprime nada: se ele for a única placa USB (conversor CP210x, CH340, FTDI ou USB da Espressif), é
escolhido assim mesmo. Uma porta aberta no `idf.py monitor`, no PuTTY ou na IDE aparece como "não
abriu" e é tentada de novo a cada 2 s.

**Cabo solto ou receptor reiniciado:** a ponte avisa e volta a procurar o receptor sozinha, sem
fechar. O nome do voo continua o mesmo, enquanto o contador seguir em frente.

| Opção | Para quê |
|---|---|
| (nenhuma) | Ler o receptor ao vivo, achando a porta sozinha |
| `--porta COM10` | Ler sempre a mesma porta (também volta sozinha se o cabo sair) |
| `--listar-portas` | Mostrar as portas seriais e sair |
| `--salvar captura.txt` | Ao vivo: grava também as linhas recebidas, para reenviar ou analisar depois |
| `--arquivo captura.txt` | Reenviar uma captura da serial, no ritmo do receptor (`--ritmo`, padrão 4,5 pacotes/s) |
| `--voo nome` | Escolher o nome do voo. Sem isso, o nome é a data e hora do GPS no primeiro pacote (`2026-12-02_16h01`); sem hora do GPS, a do computador |
| `--prefixo teste-` | Prefixo do nome automático (`teste-2026-12-02_16h01`) |
| `--manter-voo` | Não abrir um voo novo quando o transmissor reiniciar |
| `--sem-publicar` | Só mostra o JSON de cada pacote, sem enviar nada (para conferir a leitura) |

O que ela faz sozinha:

- **Ignora** as linhas de log do ESP32 (`I (...)`, `W (...)`, `E (...)`) e as linhas vazias.
- **Descarta** só o pacote com uma linha cortada ou com contadores trocados, sem misturar dados
  de pacotes diferentes. O total de linhas descartadas aparece no fim.
- **Transmissor reiniciado** (o contador volta para trás): abre um voo novo (`…_r1`), porque o zero
  da altura mudou. A volta de 65535 para 0 não conta como reinício.
- **Firmware sem a linha `ACC:`** (versão 1): publica sem aceleração.
- **Ponte reaberta no meio do voo** (até 15 min depois): continua o mesmo voo, se o contador
  seguiu em frente. O último voo fica em `dados_ponte/estado.json`.
- **Uma ponte por vez:** uma segunda janela avisa que já há outra rodando e fecha.
- A cada 5 s mostra se está online, quantos pacotes leu e publicou e quantos estão pendentes no disco.

### Sem internet: `dados_ponte/pendentes.jsonl`

A leitura da serial nunca espera o envio. Com internet, os pacotes saem direto da memória, em
ordem. **No primeiro envio que falha** (sem rede, login vencido, policy recusando o certificado), a ponte
avisa `Sem conexao com a AWS` e passa a gravar cada pacote em `dados_ponte/pendentes.jsonl`, na raiz
do repositório. É um JSON por linha, no mesmo formato publicado. Ela tenta de novo a cada 2, 4, 8
e depois 15 s. Quando um envio funciona, avisa `Conexao com a AWS de volta`, envia o arquivo inteiro
em ordem e só depois os pacotes novos.

| Situação | O que acontece |
|---|---|
| Internet cai e volta com a ponte aberta | Nada se perde. Os pacotes do período chegam depois, em ordem |
| Ponte fechada (Ctrl+C ou janela) sem internet | O que estava na memória vai para o arquivo. Na próxima vez que a ponte abrir, envia os pendentes antes dos novos |
| PC desligado ou travado sem internet | Entre tentativas, os pacotes vão para o disco a cada 0,2 s. Durante uma tentativa de envio (até ~10 s, se a rede está conectada mas sem internet), os que chegam ficam só na memória: são esses que se perdem. Uma última linha cortada é descartada ao abrir |
| Tudo enviado | `pendentes.jsonl` e `pendentes.pos` são apagados |

`pendentes.pos` guarda até onde o arquivo já foi enviado, então nada é enviado duas vezes por causa
de uma reabertura. A pasta `dados_ponte/` está no `.gitignore`.

**Sem conflito no DynamoDB.** Cada pacote sai com o campo `ts`: a hora, em ms, em que ele chegou no
PC, sempre crescente. A chave da tabela é (`voo`, `ts`), então:

- reenviar o mesmo pacote (por exemplo, o envio deu timeout mas tinha chegado) **sobrescreve o
  mesmo item**, em vez de duplicar;
- um pacote enviado atrasado entra **na hora certa** do voo, e não na hora em que a internet
  voltou. Como tudo é enviado em ordem, o dashboard ao vivo recebe os atrasados normalmente.

Para isso a **regra do IoT** precisa usar o `ts` do pacote em vez de `timestamp()` (hora de chegada
na AWS). O script abaixo mostra o SQL atual e o novo, e só grava com `--aplicar`:

```powershell
uv run nuvem/ajustar_regra_iot.py
uv run nuvem/ajustar_regra_iot.py --aplicar
```

O SQL novo usa `CASE isUndefined(ts) WHEN true THEN timestamp() ELSE ts END AS ts`, então o
simulador e quem publicar sem `ts` continuam com a hora de chegada. **Sem esse ajuste a ponte funciona
igual**, mas um pacote reenviado vira um item duplicado e os atrasados ficam com a hora do reenvio.

A hora do `ts` vem do relógio do PC (o Windows acerta pela internet). O cartão "Último pacote" do
dashboard compara essa hora com o relógio de quem abre a página.

**Exemplo: teste do GPS parado** (`InformacoesGPSParado.txt`, na raiz do repositório, capturado
em 02/12/2026 com o avião parado, sem voo):

```powershell
uv run nuvem/ponte_serial.py --arquivo InformacoesGPSParado.txt --prefixo "teste-gps-parado-"
```

Publicou os 288 pacotes (contador 2186 a 2473, 0 perdidos, ~63 s) como o voo
`teste-gps-parado-2026-12-02_16h01`. No dashboard aparecem: GPS ligado mas **sem posição**
(`flags` 158: o mapa e a distância até a estação ficam vazios), 0 a 7 satélites, altura entre −2,8
e −1,8 m (só a deriva do barômetro, parado) e carga de ~1 g. O pitch ficou entre +19° e +25° o
teste inteiro: a placa provavelmente estava inclinada ou montada fora do nível.

## Como funciona

| Arquivo | Conteúdo |
|---|---|
| [servir.py](servir.py) | Servidor local sem cache (Windows e WSL) |
| [index.html](index.html) | Estrutura da página e os cartões |
| [estilo.css](estilo.css) | Visual (claro por padrão, escuro se o sistema estiver no modo escuro) |
| [js/config.js](js/config.js) | URL da API e intervalos (consulta a cada 1 s, lista de voos a cada 30 s) |
| [js/dados.js](js/dados.js) | Consulta à API, pontos do voo, pacotes perdidos e flags (não mexe na tela) |
| [js/mapa.js](js/mapa.js) | Mapa com a trajetória (Leaflet) |
| [js/atitude.js](js/atitude.js) | Horizonte artificial e bússola (SVG, sem biblioteca) |
| [js/graficos.js](js/graficos.js) | Gráficos no tempo (Chart.js) e tabela dos últimos pacotes |
| [js/enlace.js](js/enlace.js) | Qualidade do enlace LoRa, perdas, distância e sinal × distância |
| [js/geo.js](js/geo.js) | Distância e direção entre dois pontos (haversine) |
| [js/replay.js](js/replay.js) | Replay de um voo (barra de tempo, velocidade) |
| [js/exportar.js](js/exportar.js) | Exportar o voo em CSV |
| [js/app.js](js/app.js) | Liga os dados aos cartões, ao mapa, à lista de voos e ao indicador de conexão |

- **Lista de voos:** a API sem parâmetros devolve os voos gravados. A página abre em
  **"Selecione um voo"** e não carrega nenhum voo até você escolher um na lista. Marcando
  **Seguir o voo mais recente** (desmarcado por padrão), a página carrega o voo mais novo e
  troca sozinha quando um voo novo aparece; escolher um voo na lista desmarca essa opção.
- **Cartões:** 8 valores do último pacote, em 2 fileiras de 4 em tela larga, 2 por linha no
  tablet e 1 no celular:

  | Cartão | Valor | Detalhe |
  |---|---|---|
  | Altura sobre o solo | `alt_solo` (m) | máxima do voo |
  | Velocidade | `vel` (m/s) | em km/h |
  | Atitude | `roll`, `pitch`, `rumo` | sentido dos sinais |
  | GPS | `sats` | latitude e longitude |
  | Carga (aceleração) | √(ax² + ay² + az²), em g | X, Y e Z, e a carga máxima do voo |
  | Sinal LoRa | `rssi` (dBm) | `snr` |
  | Pacotes | recebidos | perdidos (%) e pacotes/s nos últimos 10 s |
  | Último pacote | há quanto tempo chegou | contador, hora do GPS e tempo de voo |

  A **carga** é o módulo da aceleração: ~1 g parado ou em voo reto e nivelado, mais que isso
  em curvas e manobras (numa curva coordenada inclinada a 25°, ~1,10 g).
- **Textos:** tamanho base de 16 px. Nenhum texto fica abaixo de ~14 px, incluindo os eixos
  dos gráficos (13 px) e os números dos instrumentos.
- **Pontos novos:** a cada 1 s a página pede `?voo=<id>&desde=<ts do último ponto>`.
- **Pacotes perdidos:** mesma conta do receptor (`conta_perdidos`), pelo salto no `seq`.
- **Flags:** um campo sem o bit correspondente em `flags` aparece como `—` (sem dado), em
  vez de um zero que pareceria real.
- **Indicador de conexão:** "Ao vivo" com pacote nos últimos 3 s, "Sem dados novos" até 30 s,
  depois "Sem dados desde HH:MM:SS". Se a API falhar, mostra o erro e tenta de novo,
  esperando cada vez mais (até 15 s).
- **Erros isolados:** se uma parte visual falhar (por exemplo, o mapa sem internet), o erro
  vai para o console do navegador e o resto da página continua atualizando.

### Mapa

- Biblioteca **Leaflet 1.9.4**, carregada de um CDN com versão fixa. Os blocos do mapa
  vêm da internet: **Satélite** (Esri) ou **Mapa** (OpenStreetMap), escolhidos no botão de
  camadas. A página lembra a escolha.
- A trajetória é colorida pela **altura sobre o solo**, em faixas fixas (`FAIXAS_ALT` em
  [js/mapa.js](js/mapa.js)): azul perto do chão, até vermelho acima de 150 m. Com faixas
  fixas, um ponto novo nunca obriga a redesenhar o resto do voo.
- Só entram pontos com posição aprovada pelo GPS (flag `POSICAO`). Se a posição sumir por
  mais de 3 s, a linha é interrompida, em vez de ligar dois pontos com uma reta que o avião
  não fez.
- O ícone do avião aponta para a **direção do deslocamento**, calculada pelas posições.
  O `RUMO` do GY-91 é magnético (quase 20° de diferença do norte do mapa no Paraná), então
  só é usado antes de o avião se mover.
- O círculo preto marca a **partida** (primeira posição do voo).
- **Seguir o avião** centraliza o mapa a cada pacote. Arrastar o mapa ou clicar em
  **Ver voo inteiro** desliga essa opção.

### Instrumentos de atitude

Desenhados em SVG em [js/atitude.js](js/atitude.js). Ficam ao lado do mapa em telas com
1100 px ou mais e embaixo dele nas menores. Lado a lado, o painel **Trajetória** estica até a
altura do painel **Atitude** (o mapa ocupa o espaço que sobra, com no mínimo 420 px). Mostram o
**último pacote**; entre um pacote e outro, o movimento é suavizado em 0,45 s.

- **Horizonte artificial:** o símbolo amarelo do avião fica parado e o horizonte se move,
  como no instrumento real. A escada marca o pitch de 5 em 5°, e as marcas do topo indicam a
  inclinação (10, 20, 30, 45 e 60°).
- **Bússola:** o cartão gira para o rumo atual ficar sob o índice laranja. Pontos cardeais em
  português: N, L, S, O.
- Embaixo de cada instrumento, o valor vem em palavras ("Inclinado 24° à esquerda",
  "Nariz 5° acima do horizonte", "158° · S").
- Sem a flag `IMU` ou `RUMO`, o instrumento fica escurecido com o aviso "Sem dados do
  GY-91" ou "Sem magnetômetro".

**Sinais (convenção do receptor):** roll positivo = asa direita desce; **pitch positivo =
nariz desce** (o contrário do habitual na aviação). Por isso:

| Situação | Roll | Pitch | Horizonte na tela |
|---|---|---|---|
| Curva à direita | `+` | | gira no sentido anti-horário (ponta direita sobe) |
| Curva à esquerda | `−` | | gira no sentido horário (ponta esquerda sobe) |
| Subida (nariz acima) | | `−` | desce |
| Descida (nariz abaixo) | | `+` | sobe |

O rumo é **magnético**. No Paraná o norte magnético fica quase 20° a oeste do norte do mapa
(declinação magnética), então a bússola
e a direção do ícone no mapa (calculada pelo GPS) não batem exatamente. Isso é esperado.

### Gráficos

Feitos com **Chart.js 4.4.7**, carregado de um CDN com versão fixa e hash de integridade
(`integrity` no `index.html`): se o arquivo do CDN mudar, o navegador recusa.

| Gráfico | Séries |
|---|---|
| Altura sobre o solo (m) | `alt_solo` (0 = chão, onde o transmissor ligou) |
| Velocidade sobre o solo (m/s) | Velocidade do GPS |
| Roll e pitch (°) | Roll e pitch do GY-91 |
| Aceleração por eixo (g) | X (para a frente), Y (para a esquerda) e Z (para cima) |
| Carga (g) | Módulo da aceleração, com a linha de referência em 1 g (parado / voo nivelado) |
| Sinal recebido, RSSI (dBm) | RSSI, com a linha da sensibilidade do SF7 (−123 dBm) |
| Relação sinal/ruído, SNR (dB) | SNR, com a linha do limite de demodulação do SF7 (−7,5 dB) |

A versão 2 do pacote não manda mais a altitude GPS (acima do nível do mar), a altitude
barométrica pura nem a bateria (tensão e corrente): não há cartão, gráfico nem coluna no CSV
para elas.

- **Eixo x:** tempo desde o primeiro pacote do voo (`T+ m:ss`).
- **Mostrar:** voo inteiro ou só os últimos 5 min, 2 min ou 30 s. A escolha vale para todos
  os gráficos, e a página lembra dela.
- **Passar o mouse** mostra uma linha vertical e os valores de todas as séries naquele instante.
- **Ver tabela:** os últimos 20 pacotes com todos os valores, como alternativa aos gráficos
  (leitores de tela, ou para copiar números).
- Um campo sem dado (flag desligada) interrompe a linha em vez de cair para zero. Sem nenhum
  dado no voo (por exemplo, o GY-91 desligado), o gráfico mostra um aviso.

Decisões de visualização (seguindo um guia de gráficos):

- **Um gráfico por grandeza.** RSSI (dBm) e SNR (dB) ficam separados: dois eixos verticais
  no mesmo gráfico sugerem relações que não existem.
- **Cores fixas por série:** azul, laranja e verde, nessa ordem, com tons próprios no tema claro
  e no escuro (variáveis `--serie-1` a `--serie-3` em `estilo.css`). As três foram validadas
  contra o fundo dos cartões quanto a daltonismo. No tema claro o verde fica um pouco abaixo do
  contraste ideal (2,82:1), o que é compensado pelo nome no fim da linha e pela tabela.
- **Duas ou três séries:** legenda em cima e nome curto no fim de cada linha. Os textos usam as
  cores de texto da página, nunca a cor da série.

**Desempenho:** com um voo de 1 hora a 4,5 pacotes/s (16.200 pacotes), abrir o voo leva
~0,1 s e cada atualização ao vivo ~40 ms. Os pontos novos entram nos gráficos em bloco: um a um,
o Chart.js reorganizava a lista inteira a cada ponto, e abrir esse voo levava ~7 s.

### Enlace LoRa

Painel entre o mapa e os gráficos ([js/enlace.js](js/enlace.js)). Os limites vêm do README
do receptor (SF7, 125 kHz).

| Indicador | Como é calculado |
|---|---|
| **Qualidade do enlace** | Média de RSSI e SNR dos últimos 10 pacotes. **Bom:** RSSI acima de −100 dBm e SNR positivo. **No limite:** RSSI até −115 dBm ou SNR até −5 dB. **Atenção:** o resto. **Sem sinal:** nenhum pacote há mais de 5 s. Sempre com ícone e texto, não só cor. |
| **Margem de sinal** | RSSI médio menos a sensibilidade do SF7 (−123 dBm): quantos dB ainda sobram |
| **Perda de pacotes** | Pelo salto no contador, no último minuto e no voo inteiro |
| **Distância até a estação** | Distância (haversine) e direção do avião vistas da estação, e a máxima do voo |

**Posição da estação de solo.** Para saber a que distância o avião está da antena de terra, a
página precisa da posição dessa antena. Só o avião tem GPS, então ela vem de um destes dois
lugares:

| Opção | De onde vem a posição | Quando serve |
|---|---|---|
| **Ponto de partida** (padrão) | Primeira posição de GPS do avião no voo | Só se o avião ligar e decolar ao lado da estação. Se ele decolar a 300 m, todas as distâncias ficam erradas |
| **Marcar estação no mapa** | Um clique no mapa, no lugar real da antena | Sempre que a estação não estiver exatamente no ponto de partida |

- **Marcar estação no mapa:** clique no botão e depois no mapa, onde está a antena (Esc
  cancela). Aparece um ícone de antena no mapa e a posição fica salva **neste navegador**: vale
  para todos os voos, até ser apagada, mas cada computador ou celular precisa marcar a sua.
- **Usar ponto de partida:** aparece só depois de uma marcação. Apaga a marcação e volta ao
  padrão (a estação passa a ser a primeira posição de cada voo).

O que a posição da estação muda:

- **Distância até a estação**, a direção do avião vista da estação e a distância máxima do voo;
- o gráfico **Sinal × distância**, a linha de tendência e o **alcance estimado**. Com a estação no
  lugar errado o ajuste piora (no teste, o R² caiu de 0,93 para 0,53 e o alcance estimado caiu
  de ~13 km para ~1 km).

Não muda nada no mapa da trajetória, nos instrumentos, nos gráficos no tempo nem no que é
gravado na AWS: é só a referência dos cálculos de distância, feita no navegador.

**Sinal × distância.** Cada pacote é um ponto (RSSI pela distância, com a distância em escala
log). No espaço livre, o RSSI cai com o log da distância, então a página ajusta
`RSSI = a + b·log10(d)` por mínimos quadrados e mostra a linha de tendência. Extrapolando até
−123 dBm, estima o **alcance**. Regras do ajuste:

- usa só pacotes a mais de 20 m (perto da antena o receptor satura);
- precisa de pelo menos 30 pacotes, com a maior distância pelo menos 3× a menor;
- o sinal precisa cair com a distância.

O R² mostra o quanto os pontos seguem a curva. **É uma extrapolação:** obstáculos, a
orientação das antenas e a atitude do avião mudam o sinal, então o alcance real precisa ser
confirmado em campo. Com a estação marcada no lugar errado o ajuste piora (no teste, o R²
caiu de 0,93 para 0,53), então marque a estação antes de analisar.

### Rever um voo (replay)

O botão **Rever voo**, no topo, reproduz o voo escolhido desde o primeiro pacote. Toda a
página (cartões, mapa, instrumentos, gráficos e enlace) mostra o estado daquele instante,
como se o voo estivesse acontecendo de novo.

- A barra de replay fica presa no topo da tela, com **Reproduzir/Pausar**, a **velocidade**
  (1×, 2×, 5×, 10× ou 30×), a **barra de tempo** e **Voltar ao vivo**.
- Arrastar a barra de tempo salta para aquele instante quando ela é solta. Voltar no tempo
  redesenha tudo desde o começo do voo; com um voo de 1 hora isso leva cerca de 1 s.
- No fim do voo o replay pausa no último pacote. **Reproduzir** de novo recomeça do início.
- Dá para rever um voo que ainda está acontecendo: os pacotes novos aumentam a duração, mas
  só aparecem na tela depois de **Voltar ao vivo**.
- Iniciar o replay desmarca **Seguir o voo mais recente**, para um voo novo não interromper
  o replay. Trocar de voo na lista encerra o replay.

Como funciona: o replay monta uma "visão" do voo só com os pacotes até o instante reproduzido
e entrega essa visão às mesmas partes que mostram o voo ao vivo. Nenhuma delas tem código
especial para o replay. O "agora" da página (`relogio` em [js/dados.js](js/dados.js)) vira o
instante reproduzido, então "último pacote: agora" e "sem sinal" continuam corretos.

### Exportar CSV

O menu **Exportar CSV**, no topo, baixa **o voo inteiro** (mesmo durante o replay), em dois
formatos:

| Opção | Separador | Decimal | Para |
|---|---|---|---|
| **Para Excel** | `;` | vírgula | Abrir com dois cliques no Excel em português |
| **Padrão** | `,` | ponto | Python (`pandas.read_csv`), R, Google Sheets |

Colunas: `voo`, `seq`, `recebido_utc` (hora em que a AWS recebeu), `t_s` (segundos desde o
primeiro pacote), `data_gps` (horário de Brasília), `lat`, `lon`, `sats`, `alt_solo_m`
(altura sobre o solo), `vel_ms`, `roll_graus`, `pitch_graus`, `rumo_mag_graus`, `ax_g`, `ay_g`,
`az_g`, `carga_g` (módulo da aceleração), `rssi_dbm`, `snr_db`, `flags`.

**Um campo sem dado sai vazio, não zero** (por exemplo, `lat` e `lon` enquanto o GPS não tem
posição aprovada), para não entrar como um zero falso na análise. A coluna `flags` vai junto.
O arquivo é UTF-8 com BOM, para o Excel mostrar os acentos.

Exemplo em Python:

```python
import pandas as pd
voo = pd.read_csv("telemetria_sim-v2.csv")
print(voo[["t_s", "alt_solo_m", "vel_ms", "carga_g", "rssi_dbm"]].describe())
```

## Publicar online (AWS Amplify)

O dashboard está publicado no **AWS Amplify Hosting**, no mesmo projeto AWS do resto do
sistema (us-east-2):

| Item | Valor |
|---|---|
| Endereço | https://main.dw0xmioifo49q.amplifyapp.com |
| App | `epaer-dashboard` (id `dw0xmioifo49q`), branch `main` |
| Tipo | Publicação manual: um `.zip` com os arquivos da pasta `dashboard/` |
| Custo | Dentro do plano gratuito |

O Amplify só entrega os arquivos da página (HTML, CSS e JS) por HTTPS. Os dados continuam vindo
da Lambda `epaer-api`, direto do navegador de quem abre a página, como no computador.

### Atualizar a página publicada

Depois de alterar algo em `dashboard/`, na pasta raiz do repositório (PowerShell, com o login
da AWS CLI feito):

```powershell
.\nuvem\publicar_dashboard.ps1
```

Se o PowerShell recusar rodar scripts:

```powershell
powershell -ExecutionPolicy Bypass -File .\nuvem\publicar_dashboard.ps1
```

O script [nuvem/publicar_dashboard.ps1](../nuvem/publicar_dashboard.ps1):

1. Monta um `.zip` só com `index.html`, `estilo.css` e `js/`. O `README.md` e o `servir.py`
   não são publicados.
2. Reaplica os cabeçalhos de [nuvem/amplify-cabecalhos.yml](../nuvem/amplify-cabecalhos.yml).
3. Envia o `.zip` ao Amplify e espera terminar (leva uns 20 s). No fim, mostra o endereço.

Se der erro de credencial, o login expirou (vale 12 h): `aws login --profile utfpr-projeto`.

A publicação é manual de propósito: não depende do GitHub nem de permissão no repositório.
Se o grupo quiser publicar a cada `git push`, dá para conectar o Amplify ao repositório
depois (pasta base `dashboard`, sem comando de build).

### Cabeçalhos de cache

Por padrão, uma hospedagem guarda os arquivos em cache. Aí, depois de uma atualização, quem já
tinha aberto a página continuaria com os `.js` antigos, misturados com o HTML novo. O arquivo
[nuvem/amplify-cabecalhos.yml](../nuvem/amplify-cabecalhos.yml) faz o Amplify mandar, em
todos os arquivos:

- `Cache-Control: no-cache`: o navegador confere com o servidor antes de usar uma cópia
  guardada, então uma atualização aparece no próximo F5. No teste, o Amplify respondeu 200
  em vez de 304, ou seja, a página (~100 KB) é baixada de novo a cada carregamento, sem
  impacto prático.
- `X-Content-Type-Options: nosniff`: o navegador respeita o tipo de cada arquivo (um `.js` só
  roda se vier como JavaScript). É uma proteção básica.

### CORS: quem pode ler a API pelo navegador

O dashboard é uma página de um endereço (`...amplifyapp.com`) lendo dados de **outro**
endereço (`...lambda-url...on.aws`). Por segurança, o navegador só entrega a resposta para o
JavaScript da página se o servidor da API disser que aquele site pode lê-la, com o cabeçalho
`Access-Control-Allow-Origin`. Esse mecanismo é o **CORS** (*Cross-Origin Resource Sharing*).

- **Antes** a Lambda respondia `*` (qualquer site). Uma página de qualquer pessoa poderia usar
  a sua API para mostrar os seus voos, e cada acesso dela gastaria invocações da sua Lambda.
- **Agora** ela só autoriza as origens de
  [nuvem/lambda_api/cors.json](../nuvem/lambda_api/cors.json):

| Origem autorizada | Para quê |
|---|---|
| `https://main.dw0xmioifo49q.amplifyapp.com` | A página publicada |
| `http://localhost:8123` e `http://127.0.0.1:8123` | Desenvolvimento com o `servir.py` (o navegador trata os dois como endereços diferentes) |

Testado: as três origens recebem os dados. De `https://example.com`, o navegador **bloqueia**
a leitura ("Failed to fetch").

**O que o CORS não faz:** ele é uma regra que **o navegador** obedece. `curl`, Python ou
qualquer programa fora do navegador continuam lendo a URL normalmente, porque a API não tem
login. Os dados de voo continuam públicos para quem tiver a URL. O CORS só impede que
**outros sites** usem a API dentro do navegador dos visitantes deles. Se um dia for preciso
esconder os dados, o caminho é exigir autenticação na Lambda (por exemplo, com o Cognito).
Enquanto a API só lê telemetria de aeromodelo, isso não é necessário.

Para mudar as origens (outro endereço do Amplify, outra porta local), edite o `cors.json` e
aplique:

```powershell
aws lambda update-function-url-config --function-name epaer-api --cors file://nuvem/lambda_api/cors.json --profile utfpr-projeto --region us-east-2
```

A mudança leva de 1 a 2 minutos para valer. Antes disso, a API ainda pode responder com a
regra antiga.

### Tempo e memória da Lambda

A `epaer-api` roda com **512 MB e limite de 15 s**. Com o padrão da AWS (128 MB e 3 s), abrir
um voo inteiro de uma vez estourava o tempo: 2674 pontos levavam mais de 3 s, e a URL da
função respondia **502**, mostrado no dashboard como "a API respondeu 502". Na Lambda, a CPU
cresce junto com a memória; com 512 MB, o mesmo voo carrega em cerca de 2 s. Ao vivo o
problema não aparecia, porque cada pedido traz só os poucos pontos novos.

Se criar a função de novo, aplique a configuração:

```powershell
aws lambda update-function-configuration --function-name epaer-api --timeout 15 --memory-size 512 --profile utfpr-projeto --region us-east-2
```

O custo continua dentro do nível gratuito: cada pedido usa menos de 3 s.

## Partes

1. ~~Estrutura, dados e cartões com os valores atuais~~
2. ~~Mapa com a trajetória~~
3. ~~Atitude: horizonte artificial e bússola~~
4. ~~Gráficos no tempo (altitude, velocidade, atitude, sinal)~~
5. ~~Enlace LoRa (RSSI, SNR, perdas) e distância até a estação~~
6. ~~Replay de voos antigos e exportar CSV~~
7. ~~Publicar (Amplify Hosting), com cabeçalhos de cache e CORS restrito~~
