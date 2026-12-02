# /// script
# requires-python = ">=3.10"
# dependencies = [
#   "boto3[crt]",  # crt: necessario para as credenciais do `aws login`
#   "pyserial",
# ]
# ///
"""Ponte do receptor para a AWS: le a serial (linhas TLM:/EXT:/ACC:) e publica no IoT Core.

Cada pacote do receptor chega em 3 linhas com o mesmo contador. A ponte junta as tres,
monta o JSON da versao 2 (DADOS_PARA_DASHBOARD.md) e publica no topico epaer/telemetria.
Dai a regra do IoT grava no DynamoDB e o dashboard mostra.

Ao vivo (receptor ligado no USB):
    uv run nuvem/ponte_serial.py --porta COM10
    uv run nuvem/ponte_serial.py --listar-portas          # qual COM e o receptor?

Reenviar uma captura da serial (arquivo .txt com as linhas TLM:/EXT:/ACC:):
    uv run nuvem/ponte_serial.py --arquivo captura.txt --voo teste-bancada

Conferir sem publicar nada (so mostra o JSON de cada pacote):
    uv run nuvem/ponte_serial.py --arquivo captura.txt --sem-publicar

Usa o perfil da AWS CLI (login pelo navegador: `aws login --profile utfpr-projeto`).
A porta serial nao pode estar aberta no monitor do ESP-IDF, no PuTTY etc. ao mesmo tempo.
"""

import argparse
import json
import queue
import sys
import threading
import time
from dataclasses import dataclass
from datetime import datetime

ENDPOINT = "https://a3vobedqzw2mvb-ats.iot.us-east-2.amazonaws.com"
REGIAO = "us-east-2"
TOPICO = "epaer/telemetria"
BAUD = 115200

BIT_GPS_VIVO = 1 << 1  # data/hora e satelites validos


# ---------------------------------------------------------------------------
# Leitura das linhas (mesmas regras do DADOS_PARA_DASHBOARD.md)
# ---------------------------------------------------------------------------

def ler_tlm(linha):
    """'TLM:...' -> dict com os campos do bloco GPS, IMU e sinal. None se a linha estiver errada."""
    blocos = linha[4:].strip().split(" - ")  # nunca split("-"): numeros negativos tem "-"
    if len(blocos) != 3:
        return None
    gps, imu, sinal = (b.split(",") for b in blocos)
    if len(gps) != 6 or len(imu) != 4 or len(sinal) != 2:
        return None
    try:
        return {
            "seq": int(gps[0]),
            "data": gps[1],
            "lat": float(gps[2]),
            "lon": float(gps[3]),
            # gps[4]: sem uso na versao 2 (sempre 0.0)
            "sats": int(gps[5]),
            "roll": float(imu[0]),
            "pitch": float(imu[1]),
            "rumo": float(imu[2]),
            "alt_solo": float(imu[3]),
            "rssi": int(sinal[0]),
            "snr": float(sinal[1]),
        }
    except ValueError:
        return None


def ler_ext(linha):
    """'EXT:seq,vel,-,-,flags' -> (seq, vel, flags) ou None."""
    c = linha[4:].strip().split(",")
    if len(c) != 5:
        return None
    try:
        return int(c[0]), float(c[1]), int(c[4])
    except ValueError:
        return None


def ler_acc(linha):
    """'ACC:seq,ax,ay,az' -> (seq, ax, ay, az) ou None."""
    c = linha[4:].strip().split(",")
    if len(c) != 4:
        return None
    try:
        return int(c[0]), float(c[1]), float(c[2]), float(c[3])
    except ValueError:
        return None


@dataclass
class Montador:
    """Junta TLM + EXT + ACC do mesmo contador num pacote so."""

    atual: dict | None = None
    descartadas: int = 0  # linhas TLM/EXT/ACC com formato errado ou fora de ordem

    def linha(self, texto):
        """Processa uma linha. Devolve a lista de pacotes que ficaram completos."""
        texto = texto.strip()
        prontos = []
        if texto.startswith("TLM:"):
            # Um TLM novo fecha o pacote anterior, se ele tinha ao menos o EXT
            # (firmware sem a linha ACC ainda funciona, so sem aceleracao)
            if self.atual and "flags" in self.atual:
                prontos.append(self.atual)
            novo = ler_tlm(texto)
            if novo is None:
                self.descartadas += 1
            self.atual = novo
        elif texto.startswith("EXT:"):
            ext = ler_ext(texto)
            if ext and self.atual and ext[0] == self.atual["seq"]:
                self.atual["vel"], self.atual["flags"] = ext[1], ext[2]
            else:
                self.descartadas += 1
        elif texto.startswith("ACC:"):
            acc = ler_acc(texto)
            if acc and self.atual and "flags" in self.atual and acc[0] == self.atual["seq"]:
                self.atual["ax"], self.atual["ay"], self.atual["az"] = acc[1], acc[2], acc[3]
                prontos.append(self.atual)
                self.atual = None
            else:
                self.descartadas += 1
        # outras linhas (logs do ESP32 "I (...)", linhas vazias) sao ignoradas
        return prontos

    def terminar(self):
        """Fim da entrada: entrega o ultimo pacote se ele tinha ao menos TLM + EXT."""
        resto = [self.atual] if self.atual and "flags" in self.atual else []
        self.atual = None
        return resto


# ---------------------------------------------------------------------------
# Identificador do voo
# ---------------------------------------------------------------------------

def id_do_voo(pacote, prefixo):
    """'2026-12-02_16h01' a partir da hora do GPS (Brasilia); sem hora GPS, a hora do computador."""
    momento = None
    if pacote["flags"] & BIT_GPS_VIVO and not pacote["data"].startswith("00/"):
        try:
            momento = datetime.strptime(pacote["data"], "%d/%m/%Y %H:%M:%S")
        except ValueError:
            momento = None
    momento = momento or datetime.now()
    nome = momento.strftime("%Y-%m-%d_%Hh%M")
    return f"{prefixo}{nome}" if prefixo else nome


class Voos:
    """Escolhe o id do voo de cada pacote. Um transmissor reiniciado (contador volta para tras,
    como em conta_perdidos do receptor) comeca um voo novo, porque o zero da altura mudou."""

    def __init__(self, fixo, prefixo, separar_reinicios):
        self.fixo = fixo
        self.prefixo = prefixo
        self.separar = separar_reinicios
        self.atual = None
        self.ultimo_seq = None
        self.reinicios = 0

    def para(self, pacote):
        seq = pacote["seq"]
        reiniciou = self.ultimo_seq is not None and ((seq - self.ultimo_seq) & 0xFFFF) >= 0x8000
        self.ultimo_seq = seq
        if self.atual is None:
            self.atual = self.fixo or id_do_voo(pacote, self.prefixo)
        elif reiniciou:
            self.reinicios += 1
            if self.separar:
                anterior = self.atual
                novo = id_do_voo(pacote, self.prefixo) if not self.fixo else self.fixo
                # mesmo nome do anterior (--voo fixo, ou reinicio no mesmo minuto): numera
                self.atual = f"{novo}_r{self.reinicios}" if novo == anterior.split("_r")[0] or self.fixo else novo
                print(f"\n[!] Contador voltou para #{seq}: transmissor reiniciado. Voo novo: {self.atual}",
                      flush=True)
        return self.atual


# ---------------------------------------------------------------------------
# Publicacao (fila + thread: a leitura da serial nunca espera a internet)
# ---------------------------------------------------------------------------

class Publicador:
    def __init__(self, perfil, sem_publicar):
        self.sem_publicar = sem_publicar
        self.fila = queue.Queue()
        self.publicados = 0
        self.falhas = 0
        self.ultimo_erro = ""
        if not sem_publicar:
            import boto3  # so precisa da AWS quando vai publicar

            self.cliente = boto3.Session(profile_name=perfil).client(
                "iot-data", region_name=REGIAO, endpoint_url=ENDPOINT
            )
            # Uma thread so, em ordem: o dashboard ordena pela hora de chegada na AWS
            self.thread = threading.Thread(target=self._enviar, daemon=True)
            self.thread.start()

    def publicar(self, mensagem):
        if self.sem_publicar:
            print(json.dumps(mensagem, ensure_ascii=False), flush=True)
            self.publicados += 1
        else:
            self.fila.put(mensagem)

    def _enviar(self):
        while True:
            mensagem = self.fila.get()
            for tentativa in range(3):
                try:
                    self.cliente.publish(topic=TOPICO, qos=0, payload=json.dumps(mensagem))
                    self.publicados += 1
                    break
                except Exception as erro:  # rede caiu, credencial expirou...
                    self.ultimo_erro = str(erro).splitlines()[0][:160]
                    time.sleep(0.5 * (tentativa + 1))
            else:
                self.falhas += 1
            self.fila.task_done()

    def esperar(self, limite_s=30):
        """Espera a fila esvaziar (fim do arquivo ou Ctrl+C), por no maximo limite_s."""
        if self.sem_publicar:
            return
        fim = time.monotonic() + limite_s
        while self.fila.unfinished_tasks and time.monotonic() < fim:
            time.sleep(0.2)


# ---------------------------------------------------------------------------
# Entradas: porta serial ou arquivo
# ---------------------------------------------------------------------------

def linhas_da_serial(porta, salvar):
    import serial  # pyserial

    try:
        conexao = serial.Serial(porta, BAUD, timeout=1)
    except serial.SerialException as erro:
        sys.exit(f"Nao foi possivel abrir {porta}: {erro}\n"
                 "Confira a porta (--listar-portas) e feche o monitor do ESP-IDF, PuTTY etc.")
    print(f"Lendo {porta} a {BAUD} baud. Ctrl+C para parar.", flush=True)
    arquivo = open(salvar, "a", encoding="utf-8") if salvar else None
    try:
        with conexao:
            while True:
                bruta = conexao.readline()
                if not bruta:
                    continue  # timeout de 1 s sem dados: segue esperando
                texto = bruta.decode("ascii", errors="ignore")
                if arquivo:
                    arquivo.write(texto if texto.endswith("\n") else texto + "\n")
                    arquivo.flush()
                yield texto
    finally:
        if arquivo:
            arquivo.close()


def linhas_do_arquivo(caminho):
    with open(caminho, encoding="utf-8", errors="ignore") as arquivo:
        yield from arquivo


def listar_portas():
    from serial.tools import list_ports

    portas = list(list_ports.comports())
    if not portas:
        print("Nenhuma porta serial encontrada. O receptor esta ligado no USB?")
    for p in portas:
        print(f"{p.device:8} {p.description}")


# ---------------------------------------------------------------------------

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    entrada = parser.add_mutually_exclusive_group()
    entrada.add_argument("--porta", help="porta serial do receptor (ex.: COM10 ou /dev/ttyUSB0)")
    entrada.add_argument("--arquivo", help="captura da serial para reenviar (TLM:/EXT:/ACC:)")
    entrada.add_argument("--listar-portas", action="store_true", help="mostra as portas seriais e sai")
    parser.add_argument("--voo", help="id do voo (padrao: data e hora do GPS, ex.: 2026-12-02_16h01)")
    parser.add_argument("--prefixo", default="", help="prefixo do id automatico (ex.: 'bancada-')")
    parser.add_argument("--manter-voo", action="store_true",
                        help="nao abrir voo novo quando o transmissor reiniciar")
    parser.add_argument("--ritmo", type=float, default=4.5,
                        help="so com --arquivo: pacotes por segundo ao reenviar (padrao 4.5, como o receptor)")
    parser.add_argument("--salvar", help="so com --porta: grava as linhas recebidas neste arquivo (captura)")
    parser.add_argument("--sem-publicar", action="store_true", help="so mostra o JSON, nao envia nada")
    parser.add_argument("--perfil", default="utfpr-projeto", help="perfil da AWS CLI")
    args = parser.parse_args()

    if args.listar_portas:
        listar_portas()
        return
    if not args.porta and not args.arquivo:
        parser.error("informe --porta (ao vivo) ou --arquivo (captura)")

    montador = Montador()
    voos = Voos(args.voo, args.prefixo, not args.manter_voo)
    publicador = Publicador(args.perfil, args.sem_publicar)
    linhas = linhas_da_serial(args.porta, args.salvar) if args.porta else linhas_do_arquivo(args.arquivo)
    intervalo = 1 / args.ritmo if args.arquivo and args.ritmo > 0 else 0

    lidos = 0
    perdidos = 0
    ultimo_seq = None
    inicio = time.monotonic()
    ultimo_aviso = inicio

    def enviar(pacote):
        nonlocal lidos, perdidos, ultimo_seq
        if ultimo_seq is not None:
            salto = (pacote["seq"] - ultimo_seq - 1) & 0xFFFF
            if salto < 0x8000:
                perdidos += salto
        ultimo_seq = pacote["seq"]
        mensagem = {"voo": voos.para(pacote), **pacote}
        if intervalo:  # arquivo: mantem o ritmo do receptor
            espera = inicio + lidos * intervalo - time.monotonic()
            if espera > 0:
                time.sleep(espera)
        publicador.publicar(mensagem)
        lidos += 1

    try:
        for texto in linhas:
            for pacote in montador.linha(texto):
                enviar(pacote)
            agora = time.monotonic()
            if not args.sem_publicar and agora - ultimo_aviso >= 5:
                ultimo_aviso = agora
                erro = f" | ultimo erro: {publicador.ultimo_erro}" if publicador.falhas else ""
                print(f"  voo {voos.atual}: {lidos} pacotes, {publicador.publicados} publicados, "
                      f"fila {publicador.fila.qsize()}, perdidos {perdidos}, falhas {publicador.falhas}{erro}",
                      flush=True)
        for pacote in montador.terminar():
            enviar(pacote)
    except KeyboardInterrupt:
        print("\nParando...", flush=True)

    publicador.esperar()
    print(f"Fim: {lidos} pacotes lidos, {publicador.publicados} publicados, {perdidos} perdidos "
          f"(pelo contador), {montador.descartadas} linhas descartadas, {publicador.falhas} falhas de envio.")
    if voos.atual:
        print(f"Voo: {voos.atual}" + (f" (+{voos.reinicios} reinicio(s) do transmissor)" if voos.reinicios else ""))
    if publicador.falhas:
        print(f"Ultimo erro de envio: {publicador.ultimo_erro}\n"
              f"Se for credencial: aws login --profile {args.perfil}")


if __name__ == "__main__":
    main()
