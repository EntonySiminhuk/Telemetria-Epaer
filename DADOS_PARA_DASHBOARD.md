# Dados da telemetria para o dashboard (pacote versão 2)

Este documento lista as informações que o receptor entrega a cada pacote e onde cada uma fica
na mensagem, para o dashboard ser atualizado.

## Informações enviadas

| # | Informação | Unidade | Observação |
|---|---|---|---|
| 1 | Contador | — | sobe 1 a cada pacote (0 a 65535); serve para detectar pacotes perdidos |
| 2 | Data e hora | DD/MM/AAAA HH:MM:SS | hora do GPS, já em horário de Brasília (UTC−3) |
| 3 | Latitude | graus | negativo = sul; `0` = sem posição |
| 4 | Longitude | graus | negativo = oeste; `0` = sem posição |
| 5 | Satélites | quantidade | satélites usados pelo GPS |
| 6 | Velocidade | m/s | velocidade sobre o solo, calculada pelo GPS (× 3,6 = km/h) |
| 7 | Roll | graus | inclinação lateral; positivo = asa direita para baixo |
| 8 | Pitch | graus | inclinação do nariz |
| 9 | Rumo (yaw) | graus, 0 a 360 | bússola: 0 = norte magnético, 90 = leste, 180 = sul, 270 = oeste |
| 10 | Altura sobre o solo | metros | **0 = chão** (lugar onde o transmissor foi ligado); fusão do barômetro com o GPS |
| 11 | Aceleração X | g | eixo para a frente |
| 12 | Aceleração Y | g | eixo para a esquerda |
| 13 | Aceleração Z | g | eixo para cima; parado e nivelado ≈ 1 g |
| 14 | Flags | número | diz quais dados são válidos (veja abaixo) |

Além disso, o receptor mede a qualidade do sinal de cada pacote:

| # | Informação | Unidade | Observação |
|---|---|---|---|
| 15 | RSSI | dBm | força do sinal; quanto mais perto de 0, melhor (limite ≈ −123) |
| 16 | SNR | dB | relação sinal/ruído; positivo = sinal limpo |

**Não são mais enviados:** altitude GPS em relação ao nível do mar, altitude barométrica pura,
tensão e corrente da bateria.

## Como chega do receptor (serial USB, 115200 baud)

O receptor imprime **3 linhas de texto por pacote**, sempre nesta ordem, cerca de 4,5 pacotes
por segundo. Os campos são separados por vírgula e o separador decimal é sempre o **ponto**.

```
TLM:2186,02/12/2026 16:01:47,-26.197828,-52.691675,0.0,7 - -11.7,25.0,20.0,-2.40 - -59,12.2
EXT:2186,1.25,0.00,0.00,191
ACC:2186,-0.133,-0.182,0.947
```

### Linha `TLM:`

Tire o prefixo `TLM:`, separe os **3 blocos por `" - "`** (espaço, hífen, espaço) e cada bloco
por vírgula.

| Posição | Bloco | Informação | Exemplo |
|---|---|---|---|
| 1 | 1 | Contador | `2186` |
| 2 | 1 | Data e hora | `02/12/2026 16:01:47` |
| 3 | 1 | Latitude | `-26.197828` |
| 4 | 1 | Longitude | `-52.691675` |
| 5 | 1 | *sem uso: sempre `0.0`* | `0.0` |
| 6 | 1 | Satélites | `7` |
| 7 | 2 | Roll | `-11.7` |
| 8 | 2 | Pitch | `25.0` |
| 9 | 2 | Rumo (yaw) | `20.0` |
| 10 | 2 | **Altura sobre o solo** | `-2.40` |
| 11 | 3 | RSSI | `-59` |
| 12 | 3 | SNR | `12.2` |

### Linha `EXT:`

Tire o prefixo `EXT:` e separe por vírgula.

| Posição | Informação | Exemplo |
|---|---|---|
| 1 | Contador (o mesmo da `TLM:`) | `2186` |
| 2 | Velocidade | `1.25` |
| 3 | *sem uso: sempre `0.00`* | `0.00` |
| 4 | *sem uso: sempre `0.00`* | `0.00` |
| 5 | Flags | `191` |

### Linha `ACC:` (nova)

Tire o prefixo `ACC:` e separe por vírgula.

| Posição | Informação | Exemplo |
|---|---|---|
| 1 | Contador (o mesmo da `TLM:`) | `2186` |
| 2 | Aceleração X | `-0.133` |
| 3 | Aceleração Y | `-0.182` |
| 4 | Aceleração Z | `0.947` |

### Flags

O número é a **soma** dos itens válidos naquele pacote. Um campo sem dado vai zerado, então use
o flag para saber se o zero é real ou "sem dado".

| Bit | Valor | Significa |
|---|---|---|
| 0 | 1 | latitude e longitude válidas |
| 1 | 2 | GPS mandando dados (data/hora e satélites válidos) |
| 2 | 4 | roll e pitch válidos |
| 3 | 8 | rumo válido |
| 4 | 16 | altura sobre o solo válida |
| 5 | 32 | velocidade válida |
| 6 | 64 | **sem uso** (era tensão/corrente na versão 1: não tratar mais) |
| 7 | 128 | aceleração válida |

Exemplos: `191` = tudo válido. `158` = tudo válido menos posição e velocidade (GPS sem fix).

## Regras para ler

1. **Junte as 3 linhas pelo contador.** A `TLM:`, a `EXT:` e a `ACC:` do mesmo pacote têm o
   mesmo contador.
2. **Na `TLM:`, separe os blocos por `" - "`, nunca só por `-`**: números negativos também têm
   `-` (`6 - -11.7`).
3. **Ignore as outras linhas da serial**: as que começam com `I (`, `W (` ou `E (` são logs do
   ESP32 (por exemplo, o `RESUMO` a cada ~26 s).
4. **Pacotes perdidos**: salto no contador (de 41 para 44 = 2 perdidos). Se o contador cair
   muito (por exemplo de 2500 para 0), o transmissor reiniciou e o zero da altura mudou.
5. **Data e hora** tem resolução de 1 s e chegam ~4,5 pacotes por segundo: vários pacotes têm
   a mesma data. Para ordenar, use o contador.

## Mapeamento para o JSON do dashboard (tópico `epaer/telemetria`)

Hoje o dashboard lê, da AWS, um JSON com os campos
`voo, seq, data, lat, lon, alt, sats, roll, pitch, rumo, alt_bar, vel, tensao, corrente, flags, rssi, snr`.
Mapeamento da versão 2:

| Campo JSON | Vem de | Situação na versão 2 |
|---|---|---|
| `voo` | gerado por quem publica | igual |
| `seq` | `TLM:` posição 1 | igual |
| `data` | `TLM:` posição 2 | igual |
| `lat` | `TLM:` posição 3 | igual |
| `lon` | `TLM:` posição 4 | igual |
| `alt` | — | **removido**: não existe mais (vem sempre 0) |
| `sats` | `TLM:` posição 6 | igual |
| `roll` | `TLM:` posição 7 | igual |
| `pitch` | `TLM:` posição 8 | igual |
| `rumo` | `TLM:` posição 9 | igual |
| `alt_bar` | `TLM:` posição 10 | **agora é a altura sobre o solo** (0 = chão). Sugestão: renomear para `alt_solo` |
| `vel` | `EXT:` posição 2 | igual |
| `tensao` | — | **removido** (vem sempre 0) |
| `corrente` | — | **removido** (vem sempre 0) |
| `flags` | `EXT:` posição 5 | bit 4 agora é "altura sobre o solo"; bit 6 sem uso; **bit 7 novo** (aceleração) |
| `rssi` | `TLM:` posição 11 | igual |
| `snr` | `TLM:` posição 12 | igual |
| `ax` (novo) | `ACC:` posição 2 | **adicionar** |
| `ay` (novo) | `ACC:` posição 3 | **adicionar** |
| `az` (novo) | `ACC:` posição 4 | **adicionar** |

Exemplo de JSON da versão 2:

```json
{
  "voo": "2026-12-02_16h01", "seq": 2186, "data": "02/12/2026 16:01:47",
  "lat": -26.197828, "lon": -52.691675, "sats": 7, "vel": 1.25,
  "roll": -11.7, "pitch": 25.0, "rumo": 20.0, "alt_solo": -2.40,
  "ax": -0.133, "ay": -0.182, "az": 0.947,
  "flags": 191, "rssi": -59, "snr": 12.2
}
```

## O que muda no dashboard

- **Altura:** usar a altura sobre o solo (`alt_bar` / `alt_solo`) como a altitude do voo. O
  gráfico e o CSV de altitude GPS (`alt_gps_m`) deixam de fazer sentido.
- **Bateria:** remover ou esconder tensão, corrente e carga (o sensor não está sendo usado).
- **Aceleração (novo):** mostrar X, Y e Z. Uma métrica útil é a **carga em g**:
  `g = √(ax² + ay² + az²)` (parado ≈ 1,0; em curvas e manobras aumenta).
- **Flags:** parar de ler o bit 6 (64) como "bateria válida" e passar a ler o bit 7 (128) para
  a aceleração.
- **Ritmo:** o receptor real manda ~4,5 pacotes por segundo (um a cada 220 ms), e não 2.
- **Simulador** (`nuvem/simulador_voo.py`): atualizar para publicar o JSON da versão 2.

## Exemplo de leitura em Python

Lê a serial do receptor, junta as 3 linhas pelo contador e monta o JSON acima.

```python
import json
import serial  # pip install pyserial

def ler_pacotes(porta):
    """Gera um dicionario por pacote completo (TLM + EXT + ACC)."""
    atual = None
    for bruta in porta:
        linha = bruta.decode("ascii", errors="ignore").strip()
        if linha.startswith("TLM:"):
            blocos = linha[4:].split(" - ")          # nunca split("-")
            if len(blocos) != 3:
                continue
            gps, imu, sinal = (b.split(",") for b in blocos)
            if len(gps) != 6 or len(imu) != 4 or len(sinal) != 2:
                continue
            atual = {
                "seq": int(gps[0]), "data": gps[1],
                "lat": float(gps[2]), "lon": float(gps[3]), "sats": int(gps[5]),
                "roll": float(imu[0]), "pitch": float(imu[1]), "rumo": float(imu[2]),
                "alt_solo": float(imu[3]),
                "rssi": int(sinal[0]), "snr": float(sinal[1]),
            }
        elif linha.startswith("EXT:") and atual:
            c = linha[4:].split(",")
            if len(c) == 5 and int(c[0]) == atual["seq"]:
                atual["vel"] = float(c[1])
                atual["flags"] = int(c[4])
        elif linha.startswith("ACC:") and atual:
            c = linha[4:].split(",")
            if len(c) == 4 and int(c[0]) == atual["seq"] and "flags" in atual:
                atual["ax"], atual["ay"], atual["az"] = float(c[1]), float(c[2]), float(c[3])
                yield atual
                atual = None
        # outras linhas (logs do ESP32) sao ignoradas

with serial.Serial("COM10", 115200, timeout=1) as porta:   # troque pela porta do receptor
    for pacote in ler_pacotes(porta):
        print(json.dumps(pacote))
```
