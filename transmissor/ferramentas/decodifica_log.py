#!/usr/bin/env python3
"""Converte o log em flash do transmissor (particao "flog") em arquivos CSV.

Uso:
    python decodifica_log.py log.bin [pasta_de_saida]

Gera, na pasta de saida (padrao: ao lado do .bin):
    sessoes.csv  uma linha por ligacao da placa
    imu.csv      100 Hz: aceleracao, giroscopio, magnetometro, roll, pitch, rumo
    baro.csv     25 Hz: pressao, temperatura, altitude relativa
    gps.csv      todas as epocas do GPS (5 Hz), com o motivo de rejeicao
    tx.csv       cada pacote LoRa enviado (seq) e o instante em que saiu

Todos tem t_ms (ms desde que a placa ligou, na sessao) e `sessao`. Quando a
sessao teve GPS com hora, `hora_utc` da a hora absoluta (precisao de ~0,1 s).

O formato esta em transmissor/main/flog_formato.h: mantenha os dois iguais.
"""
import csv
import statistics
import struct
import sys
from datetime import datetime, timezone
from pathlib import Path

FORMATO_VERSAO = 1
SETOR = 4096

TAG_IMU, TAG_BARO, TAG_GPS, TAG_TX, TAG_SESSAO = 0x01, 0x02, 0x03, 0x04, 0x10

# (formato struct little-endian, tamanho esperado)
FMT = {
    TAG_IMU:    struct.Struct("<BI11hHB"),
    TAG_BARO:   struct.Struct("<BIIhhB"),
    TAG_GPS:    struct.Struct("<BIIHiihHHBBBBBHB"),
    TAG_TX:     struct.Struct("<BIH"),
    TAG_SESSAO: struct.Struct("<BIBBB"),
}
TAMANHOS = {1: 30, 2: 14, 3: 33, 4: 7, 0x10: 8}
for _tag, _tam in TAMANHOS.items():
    assert FMT[_tag].size == _tam, f"formato da tag {_tag:#x} nao bate com flog_formato.h"

DESC16 = 0xFFFF
DESC8 = 0xFF

RESET = {0: "desconhecido", 1: "ligou", 2: "reset externo", 3: "software", 4: "panic",
         5: "watchdog (int)", 6: "watchdog (task)", 7: "watchdog", 8: "deep sleep",
         9: "BROWNOUT (queda de tensao)"}
MOTIVO_GPS = {0: "aprovada", 1: "sem fix", 2: "fix 2D", 3: "poucos sats", 4: "hdop alto",
              5: "erro alto", 6: "estabilizando"}


def le_registros(dados):
    """Percorre o fluxo e devolve (tag, campos) na ordem gravada."""
    fim_dados = len(dados.rstrip(b"\xff"))
    pos = 0
    n = len(dados)
    while pos < fim_dados:
        tag = dados[pos]
        if tag == 0xFF:
            # preenchimento no fim da sessao: a proxima comeca no proximo setor
            pos = (pos // SETOR + 1) * SETOR
            continue
        tam = TAMANHOS.get(tag)
        if tam is None:
            print(f"aviso: tag invalida {tag:#04x} no offset {pos}; pulando para o proximo setor",
                  file=sys.stderr)
            pos = (pos // SETOR + 1) * SETOR
            continue
        if pos + tam > n:
            print(f"aviso: ultimo registro truncado no offset {pos}", file=sys.stderr)
            break
        yield tag, FMT[tag].unpack_from(dados, pos)
        pos += tam


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    arq = Path(sys.argv[1])
    saida = Path(sys.argv[2]) if len(sys.argv) > 2 else arq.parent
    saida.mkdir(parents=True, exist_ok=True)
    dados = arq.read_bytes()

    sessoes = []   # dicts
    imu, baro, gps, tx = [], [], [], []
    atual = -1

    for tag, c in le_registros(dados):
        if tag == TAG_SESSAO:
            _, t_ms, versao, reset, imu_hz = c
            if versao != FORMATO_VERSAO:
                print(f"aviso: sessao com formato v{versao}, este script le v{FORMATO_VERSAO}",
                      file=sys.stderr)
            atual += 1
            sessoes.append({"sessao": atual, "t_ms_inicio": t_ms, "formato": versao,
                            "motivo_reset": RESET.get(reset, str(reset)), "imu_hz": imu_hz})
            continue
        if atual < 0:
            continue   # dados sem sessao (log truncado no comeco)
        if tag == TAG_IMU:
            (_, t, ax, ay, az, gx, gy, gz, mx, my, mz, roll, pitch, rumo, fl) = c
            imu.append({"sessao": atual, "t_ms": t,
                        "ax_g": ax / 1000, "ay_g": ay / 1000, "az_g": az / 1000,
                        "gx_dps": gx / 10, "gy_dps": gy / 10, "gz_dps": gz / 10,
                        "mx_uT": mx / 10, "my_uT": my / 10, "mz_uT": mz / 10,
                        "roll_graus": roll / 100, "pitch_graus": pitch / 100,
                        "rumo_graus": rumo / 100 if fl & 1 else "", "mag_valido": fl & 1})
        elif tag == TAG_BARO:
            (_, t, p, temp, alt, fl) = c
            baro.append({"sessao": atual, "t_ms": t, "pressao_pa": p, "temp_c": temp / 100,
                         "alt_rel_m": alt / 100 if fl & 1 else ""})
        elif tag == TAG_GPS:
            (_, t, unix_s, ms, lat, lon, alt, vel, curso, hdop, sats, fix, qual, motivo,
             erro, fl) = c
            gps.append({"sessao": atual, "t_ms": t, "unix_s": unix_s, "ms_gps": ms,
                        "lat": lat / 1e7, "lon": lon / 1e7, "alt_m": alt / 10,
                        "vel_ms": "" if vel == DESC16 else vel / 100,
                        "curso_graus": "" if curso == DESC16 else curso / 100,
                        "hdop": "" if hdop == DESC8 else hdop / 10,
                        "sats": sats, "fix": fix, "qualidade": qual,
                        "motivo": MOTIVO_GPS.get(motivo, str(motivo)),
                        "aprovada": int(motivo == 0),
                        "erro_h_m": "" if erro == DESC16 else erro / 10,
                        "rmc_ativo": fl & 1})
        elif tag == TAG_TX:
            (_, t, seq) = c
            tx.append({"sessao": atual, "t_ms": t, "seq": seq})

    # Hora absoluta por sessao: mediana de (hora GPS - t_ms) nas epocas com hora
    offset = {}
    for s in range(len(sessoes)):
        amostras = [g["unix_s"] * 1000 + g["ms_gps"] - g["t_ms"]
                    for g in gps if g["sessao"] == s and g["unix_s"] > 0]
        if amostras:
            offset[s] = statistics.median(amostras)
    for tabela in (imu, baro, gps, tx):
        for r in tabela:
            o = offset.get(r["sessao"])
            r["hora_utc"] = (datetime.fromtimestamp((o + r["t_ms"]) / 1000, timezone.utc)
                             .strftime("%Y-%m-%d %H:%M:%S.%f")[:-3] if o is not None else "")

    for s in sessoes:
        s["hora_utc_inicio"] = (datetime.fromtimestamp((offset[s["sessao"]] + s["t_ms_inicio"]) / 1000,
                                timezone.utc).strftime("%Y-%m-%d %H:%M:%S")
                                if s["sessao"] in offset else "")

    def grava(nome, linhas):
        if not linhas:
            return
        with open(saida / nome, "w", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=list(linhas[0].keys()))
            w.writeheader()
            w.writerows(linhas)

    grava("sessoes.csv", sessoes)
    grava("imu.csv", imu)
    grava("baro.csv", baro)
    grava("gps.csv", gps)
    grava("tx.csv", tx)

    print(f"{len(sessoes)} sessao(oes): {len(imu)} IMU, {len(baro)} baro, {len(gps)} GPS, "
          f"{len(tx)} TX -> {saida}")
    for s in sessoes:
        n = sum(1 for r in imu if r["sessao"] == s["sessao"])
        t = [r["t_ms"] for r in imu if r["sessao"] == s["sessao"]]
        dur = (t[-1] - t[0]) / 1000 if len(t) > 1 else 0
        print(f"  sessao {s['sessao']}: reset={s['motivo_reset']}, {dur:.1f} s de IMU ({n} amostras)"
              + (f", inicio {s['hora_utc_inicio']} UTC" if s["hora_utc_inicio"] else ""))


if __name__ == "__main__":
    main()
