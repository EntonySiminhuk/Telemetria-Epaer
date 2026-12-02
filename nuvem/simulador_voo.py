# /// script
# requires-python = ">=3.10"
# dependencies = ["boto3[crt]"]  # crt: necessario para as credenciais do `aws login`
# ///
"""Simula um voo e publica a telemetria no AWS IoT Core, no JSON da versao 2 do pacote.

Serve para testar a regra do IoT, o DynamoDB, a Lambda e o dashboard sem o aviao.
Usa o perfil da AWS CLI (login pelo navegador com `aws login --profile utfpr-projeto`).
O formato segue DADOS_PARA_DASHBOARD.md (raiz do repositorio).

    uv run nuvem/simulador_voo.py                     # voo de 3 min, ~4,5 pacotes/s
    uv run nuvem/simulador_voo.py --duracao 60 --voo sim-curto

Perfil do voo: parado no chao, decolagem para leste, circuito em curva a esquerda a ~60 m,
descida, pouso e parada. Cerca de 3% dos pacotes "se perdem" (o contador pula), como no LoRa.

Aceleracao (g, X para a frente, Y para a esquerda, Z para cima), como um acelerometro mede:
- parado e nivelado: Z ~ 1 g;
- acelerando: X recebe a aceleracao para a frente;
- nariz para cima: parte da gravidade aparece em X;
- curva coordenada com inclinacao b: a carga sobe para 1/cos(b) (25 graus ~ 1,10 g);
- mais uma vibracao pequena do motor.
"""

import argparse
import json
import math
import random
import time
from datetime import datetime, timedelta, timezone

import boto3

ENDPOINT = "https://a3vobedqzw2mvb-ats.iot.us-east-2.amazonaws.com"
REGIAO = "us-east-2"
TOPICO = "epaer/telemetria"

# Ponto de partida (estacao de solo), em Pato Branco
BASE_LAT = -26.229174
BASE_LON = -52.672226

DT = 0.22  # ~4,5 pacotes por segundo, como o receptor real (um a cada 220 ms)
G = 9.81
FLAGS_TUDO = 191  # 1+2+4+8+16+32+128: tudo valido (o bit 64 nao e mais usado)
FUSO = timezone(timedelta(hours=-3))


def para_latlon(leste_m, norte_m):
    lat = BASE_LAT + norte_m / 111_320
    lon = BASE_LON + leste_m / (111_320 * math.cos(math.radians(BASE_LAT)))
    return lat, lon


def simular(duracao):
    """Gera um dicionario de telemetria a cada DT segundos."""
    leste = norte = alt = 0.0
    rumo = 90.0
    vel = vel_anterior = 0.0
    passos = int(duracao / DT)
    for i in range(passos):
        t = i * DT
        restante = duracao - t
        giro = 0.0  # graus/s, negativo = curva a esquerda
        subida = 0.0  # m/s

        # Cada fase define uma velocidade-alvo e a aceleracao maxima (m/s^2) para chegar nela:
        # a velocidade muda de forma continua, sem saltos que virariam picos falsos em X.
        if t < 8:  # parado no chao
            alvo, taxa = 0.0, 3.0
        elif t < 20:  # corrida e decolagem
            alvo, taxa = 15.0, 1.25
            subida = 2.5 if vel > 8 else 0.0
        elif restante > 25:  # circuito
            alvo, taxa = 15 + 0.6 * math.sin(t / 3), 1.0
            giro = -7.2  # volta completa em 50 s, raio ~120 m
            subida = max(-3.0, min(3.0, (60 - alt) * 0.3))
        elif alt > 0.05:  # descida
            alvo, taxa = 13.0, 1.0
            giro = -7.2
            subida = -3.5
        else:  # pouso e frenagem
            alvo, taxa = 0.0, 3.0
        vel += max(-taxa * DT, min(taxa * DT, alvo - vel))

        alt = max(0.0, alt + subida * DT)
        rumo = (rumo + giro * DT) % 360
        leste += vel * DT * math.sin(math.radians(rumo))
        norte += vel * DT * math.cos(math.radians(rumo))

        roll = (giro * 25 / 7.2 if vel > 5 else 0.0) + random.uniform(-1.5, 1.5)
        pitch = -subida * 2 + random.uniform(-1.0, 1.0)  # positivo = frente desce

        # Acelerometro: aceleracao para a frente + gravidade no eixo X quando o nariz sobe;
        # na curva coordenada a carga (Z) sobe para 1/cos(inclinacao)
        acel_frente = (vel - vel_anterior) / DT / G
        vel_anterior = vel
        nariz_acima = math.radians(-pitch)
        carga_curva = 1 / math.cos(math.radians(abs(roll))) if vel > 5 else 1.0
        vibra = 0.03 if vel > 1 else 0.005
        ax = acel_frente + math.sin(nariz_acima) + random.uniform(-vibra, vibra)
        ay = random.uniform(-vibra, vibra)
        az = carga_curva * math.cos(nariz_acima) + random.uniform(-vibra, vibra)

        distancia = math.hypot(leste, norte)
        rssi = -40 - 20 * math.log10(max(distancia, 1.0)) + random.uniform(-3, 3)
        snr = 12 - max(0.0, -rssi - 90) * 0.5 + random.uniform(-1, 1)

        lat, lon = para_latlon(leste, norte)
        yield {
            "lat": round(lat, 6),
            "lon": round(lon, 6),
            "sats": random.choice([7, 8, 8, 9]),
            "vel": round(vel, 2),
            "roll": round(roll, 1),
            "pitch": round(pitch, 1),
            "rumo": round(rumo, 1),
            "alt_solo": round(alt + random.uniform(-0.05, 0.05), 2),
            "ax": round(ax, 3),
            "ay": round(ay, 3),
            "az": round(az, 3),
            "flags": FLAGS_TUDO,
            "rssi": round(rssi),
            "snr": round(snr, 1),
        }


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--duracao", type=float, default=180, help="segundos de voo (padrao 180)")
    parser.add_argument("--voo", help="id do voo (padrao: sim-<data e hora>)")
    parser.add_argument("--perfil", default="utfpr-projeto", help="perfil da AWS CLI")
    parser.add_argument("--perda", type=float, default=0.03, help="fracao de pacotes perdidos (padrao 0.03)")
    args = parser.parse_args()

    voo = args.voo or datetime.now(FUSO).strftime("sim-%Y-%m-%d_%Hh%Mm%S")
    cliente = boto3.Session(profile_name=args.perfil).client("iot-data", region_name=REGIAO, endpoint_url=ENDPOINT)

    print(f"Voo '{voo}': {args.duracao:.0f} s, publicando em {TOPICO}. Ctrl+C para parar.")
    inicio = time.monotonic()
    enviados = perdidos = 0
    for seq, dados in enumerate(simular(args.duracao)):
        # mantem o ritmo de ~4,5 pacotes/s mesmo com a latencia do publish
        espera = inicio + seq * DT - time.monotonic()
        if espera > 0:
            time.sleep(espera)
        if random.random() < args.perda:
            perdidos += 1
            continue
        agora = datetime.now(FUSO)
        mensagem = {"voo": voo, "seq": seq % 65536, "data": agora.strftime("%d/%m/%Y %H:%M:%S"), **dados}
        cliente.publish(topic=TOPICO, qos=0, payload=json.dumps(mensagem))
        enviados += 1
        if enviados % 45 == 0:
            carga = math.hypot(dados["ax"], dados["ay"], dados["az"])
            print(f"  #{seq}  alt {dados['alt_solo']:6.1f} m  vel {dados['vel']:5.1f} m/s  "
                  f"carga {carga:4.2f} g  rssi {dados['rssi']} dBm  ({perdidos} perdidos)", flush=True)
    print(f"Fim: {enviados} enviados, {perdidos} perdidos de proposito.")


if __name__ == "__main__":
    main()
