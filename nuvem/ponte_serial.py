# /// script
# requires-python = ">=3.10"
# dependencies = [
#   "boto3[crt]",  # HTTPS com o login da AWS CLI; o awscrt do [crt] faz tambem o MQTT
#                  # com certificado (sem awsiotsdk: ele exige outra versao exata do awscrt)
#   "pyserial",
# ]
# ///
"""Ponte do receptor para a AWS: le a serial (linhas TLM:/EXT:/ACC:) e publica no IoT Core.

Cada pacote do receptor chega em 3 linhas com o mesmo contador. A ponte junta as tres,
monta o JSON da versao 2 (DADOS_PARA_DASHBOARD.md) e publica no topico epaer/telemetria.
Dai a regra do IoT grava no DynamoDB e o dashboard mostra.

Ao vivo, achando o receptor sozinho (e o que o Iniciar_Ponte.bat roda):
    uv run nuvem/ponte_serial.py
Ao vivo numa porta fixa:
    uv run nuvem/ponte_serial.py --porta COM10
    uv run nuvem/ponte_serial.py --listar-portas          # qual COM e o receptor?

Reenviar uma captura da serial (arquivo .txt com as linhas TLM:/EXT:/ACC:):
    uv run nuvem/ponte_serial.py --arquivo captura.txt --voo teste-bancada

Conferir sem publicar nada (so mostra o JSON de cada pacote):
    uv run nuvem/ponte_serial.py --arquivo captura.txt --sem-publicar

Sem internet (ou com o login da AWS vencido), nada se perde: os pacotes vao para
dados_ponte/pendentes.jsonl e sao enviados, em ordem, quando a conexao voltar, inclusive
se a ponte for fechada e aberta de novo. Cada pacote leva o "ts" (hora em que chegou no PC),
que e a chave dele no DynamoDB junto com o voo: reenviar o mesmo pacote sobrescreve o mesmo
item, sem duplicar (precisa da regra do IoT ajustada: nuvem/ajustar_regra_iot.py).

Como envia:
- com os arquivos do certificado do AWS IoT na pasta certificados/ (na raiz do repositorio):
  MQTT na porta 443, QoS 1, sem login nenhum e sem prazo de validade;
- sem certificado (ou com --https): HTTPS com o perfil da AWS CLI
  (login pelo navegador: `aws login --profile utfpr-projeto`, vale 12 h).
A porta serial nao pode estar aberta no monitor do ESP-IDF, no PuTTY etc. ao mesmo tempo.
"""

import argparse
import json
import os
import queue
import re
import sys
import threading
import time
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path

HOST_IOT = "a3vobedqzw2mvb-ats.iot.us-east-2.amazonaws.com"
REGIAO = "us-east-2"
TOPICO = "epaer/telemetria"
BAUD = 115200

BIT_GPS_VIVO = 1 << 1  # data/hora e satelites validos

RAIZ = Path(__file__).resolve().parent.parent
PASTA_PADRAO = RAIZ / "dados_ponte"
PASTA_CERTIFICADOS = RAIZ / "certificados"
CLIENT_ID_PADRAO = "epaer-estacao-solo"  # o que a policy epaer-estacao-policy permite

# Conversores USB-serial comuns em placas ESP32 (a Heltec V3 usa o CP2102)
VIDS_CONHECIDOS = {0x10C4: "CP210x", 0x303A: "Espressif USB", 0x1A86: "CH340", 0x0403: "FTDI"}
SONDA_S = 4.0        # quanto tempo escuta uma porta para saber que placa e
PROCURA_S = 2.0      # intervalo entre buscas quando nenhum receptor esta ligado
RETOMAR_VOO_S = 15 * 60  # ponte reaberta ate 15 min depois continua o mesmo voo

RE_LOG_ESP = re.compile(r"^[IWEDV] \(\d+\) ([A-Za-z0-9_]+):")
TAGS_RECEPTOR = {"RX"}
TAGS_TRANSMISSOR = {"GPS", "IMU", "FLOG"}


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


def reiniciou(seq, anterior):
    """Contador andou para tras (transmissor reiniciado). A volta 65535 -> 0 nao conta."""
    return anterior is not None and ((seq - anterior) & 0xFFFF) >= 0x8000


class Voos:
    """Escolhe o id do voo de cada pacote. Um transmissor reiniciado (contador volta para tras,
    como em conta_perdidos do receptor) comeca um voo novo, porque o zero da altura mudou."""

    def __init__(self, fixo, prefixo, separar_reinicios, retomar=None):
        self.fixo = fixo
        self.prefixo = prefixo
        self.separar = separar_reinicios
        self.atual = None
        self.ultimo_seq = None
        self.reinicios = 0
        # Ponte reaberta no meio do voo: continua o voo salvo, se o contador seguiu em frente
        self.retomar = retomar

    def para(self, pacote):
        seq = pacote["seq"]
        if self.atual is None and self.retomar and not self.fixo:
            if not reiniciou(seq, self.retomar["seq"]):
                self.atual, self.ultimo_seq = self.retomar["voo"], self.retomar["seq"]
                print(f"Continuando o voo {self.atual} (ponte reaberta, contador seguiu em frente)",
                      flush=True)
            self.retomar = None
        voltou = reiniciou(seq, self.ultimo_seq)
        self.ultimo_seq = seq
        if self.atual is None:
            self.atual = self.fixo or id_do_voo(pacote, self.prefixo)
        elif voltou:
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
# Fila de envio: memoria quando ha internet, disco (JSONL) quando nao ha
# ---------------------------------------------------------------------------

class Pendentes:
    """Arquivo pendentes.jsonl (um pacote JSON por linha) + pendentes.pos (byte do proximo a enviar).

    So a thread de envio mexe nestes arquivos. A ordem de chegada e mantida: tudo que esta
    no disco e mais antigo do que o que esta na memoria, e o disco e enviado primeiro.
    """

    def __init__(self, pasta):
        self.caminho = pasta / "pendentes.jsonl"
        self.caminho_pos = pasta / "pendentes.pos"
        self.pos = 0
        self.quantidade = 0  # pacotes ainda nao enviados no disco
        self.corrompidas = 0
        self._recuperar()

    def _recuperar(self):
        """Ao abrir: le a posicao salva e conta o que falta. Uma ultima linha cortada (PC
        desligado no meio da gravacao) e removida."""
        if not self.caminho.exists():
            self.caminho_pos.unlink(missing_ok=True)
            return
        try:
            self.pos = int(self.caminho_pos.read_text().strip() or 0)
        except (OSError, ValueError):
            self.pos = 0
        with open(self.caminho, "rb+") as arquivo:
            dados = arquivo.read()
            if dados and not dados.endswith(b"\n"):
                corte = dados.rfind(b"\n") + 1
                arquivo.truncate(corte)
                dados = dados[:corte]
        self.pos = min(self.pos, len(dados))
        self.quantidade = dados[self.pos:].count(b"\n")
        if self.quantidade == 0:
            self._limpar()

    def vazio(self):
        return self.quantidade == 0

    def acrescentar(self, mensagens):
        if not mensagens:
            return
        texto = "".join(json.dumps(m, ensure_ascii=False) + "\n" for m in mensagens)
        with open(self.caminho, "a", encoding="utf-8", newline="\n") as arquivo:
            arquivo.write(texto)
            arquivo.flush()
            os.fsync(arquivo.fileno())
        self.quantidade += len(mensagens)

    def proximos(self, maximo=200):
        """Ate `maximo` pacotes a partir da posicao salva: lista de (mensagem, posicao_depois).
        Uma linha estragada vem como (None, posicao_depois): e pulada, sem travar a fila."""
        saida = []
        with open(self.caminho, "rb") as arquivo:
            arquivo.seek(self.pos)
            while len(saida) < maximo:
                linha = arquivo.readline()
                if not linha.endswith(b"\n"):
                    break
                depois = arquivo.tell()
                try:
                    saida.append((json.loads(linha), depois))
                except ValueError:
                    self.corrompidas += 1
                    saida.append((None, depois))
        return saida

    def confirmar(self, posicao):
        """Pacote enviado: avanca a posicao. Com tudo enviado, apaga os arquivos."""
        self.pos = posicao
        self.quantidade = max(0, self.quantidade - 1)
        if self.quantidade == 0:
            self._limpar()
            return
        temporario = self.caminho_pos.with_suffix(".pos.tmp")
        temporario.write_text(str(posicao))
        os.replace(temporario, self.caminho_pos)

    def _limpar(self):
        self.caminho.unlink(missing_ok=True)
        self.caminho_pos.unlink(missing_ok=True)
        self.pos = 0
        self.quantidade = 0


def achar_certificados(pasta):
    """Arquivos do certificado do AWS IoT em `pasta`, como o console baixa:
    ...-certificate.pem.crt, ...-private.pem.key e AmazonRootCA1.pem (opcional).
    Devolve (certificado, chave, ca ou None), None se a pasta nao existe ou esta vazia.
    Levanta ValueError se faltar ou sobrar arquivo."""
    pasta = Path(pasta)
    if not pasta.is_dir():
        return None
    arquivos = [p for p in pasta.iterdir() if p.is_file()]
    nome = {p: p.name.lower() for p in arquivos}
    chaves = [p for p in arquivos if "private" in nome[p] and nome[p].endswith((".key", ".pem"))]
    cas = sorted(p for p in arquivos if nome[p].startswith("amazonrootca"))
    certificados = [p for p in arquivos if p not in chaves and p not in cas and "public" not in nome[p]
                    and (nome[p].endswith(".crt") or "certificate" in nome[p])]
    if not chaves and not certificados:
        return None
    if len(certificados) != 1 or len(chaves) != 1:
        raise ValueError(f"Em {pasta} precisa haver 1 certificado (...-certificate.pem.crt) e 1 chave "
                         f"privada (...-private.pem.key). Achei {len(certificados)} certificado(s) e "
                         f"{len(chaves)} chave(s).")
    # AmazonRootCA1 (RSA) e o do endpoint -ats; sem ele, usa as raizes do Windows
    ca = next((p for p in cas if nome[p].startswith("amazonrootca1")), cas[0] if cas else None)
    return certificados[0], chaves[0], ca


class EnvioHttps:
    """Publica por HTTPS (iot-data.publish), com o login da AWS CLI. Um pacote por pedido."""

    def __init__(self, perfil):
        self.perfil = perfil
        self.descricao = f"HTTPS com o login da AWS CLI (perfil {perfil})"
        self.dica = f"Se for credencial: aws login --profile {perfil}"
        self._cliente = None

    def enviar_lote(self, mensagens):
        """Envia em ordem. Devolve (quantos foram confirmados, erro ou None)."""
        for i, mensagem in enumerate(mensagens):
            try:
                if self._cliente is None:
                    import boto3
                    from botocore.config import Config

                    config = Config(connect_timeout=5, read_timeout=10,
                                    retries={"mode": "standard", "total_max_attempts": 2})
                    self._cliente = boto3.Session(profile_name=self.perfil).client(
                        "iot-data", region_name=REGIAO, endpoint_url=f"https://{HOST_IOT}", config=config
                    )
                self._cliente.publish(topic=TOPICO, qos=0, payload=json.dumps(mensagem))
            except Exception as erro:  # sem rede, login vencido, perfil inexistente...
                self._cliente = None  # recria na proxima: pega um `aws login` feito nesse meio tempo
                return i, erro
        return len(mensagens), None

    def fechar(self):
        pass


class EnvioMqtt:
    """Publica por MQTT com o certificado do AWS IoT (porta 443 com ALPN, passa pela maioria
    dos firewalls). QoS 1: o IoT Core confirma cada pacote (PUBACK). O lote inteiro sai de uma
    vez e as confirmacoes sao esperadas em ordem, entao a fila do disco esvazia rapido."""

    ESPERA_S = 10

    def __init__(self, certificado, chave, ca, client_id):
        self.certificado, self.chave, self.ca, self.client_id = certificado, chave, ca, client_id
        self.descricao = f"MQTT com certificado ({certificado.name}, client id {client_id})"
        self.dica = ("Se a conexao nao abre: confira se o certificado esta ATIVO no IoT Core e se a "
                     f"policy dele permite iot:Connect no client '{client_id}' e iot:Publish no "
                     f"topico '{TOPICO}' (veja dashboard/README.md).")
        self._conexao = None

    def _conectar(self):
        from awscrt import io, mqtt

        tls = io.TlsContextOptions.create_client_with_mtls_from_path(str(self.certificado), str(self.chave))
        if self.ca:
            tls.override_default_trust_store_from_path(None, str(self.ca))
        tls.alpn_list = ["x-amzn-mqtt-ca"]  # MQTT na porta 443 (o IoT Core escolhe pelo ALPN)
        cliente = mqtt.Client(io.ClientBootstrap.get_or_create_static_default(), io.ClientTlsContext(tls))
        conexao = mqtt.Connection(
            client=cliente,
            host_name=HOST_IOT,
            port=443,
            client_id=self.client_id,
            clean_session=True,
            keep_alive_secs=30,
        )
        try:
            conexao.connect().result(timeout=self.ESPERA_S)
        except BaseException:
            self._desconectar(conexao)
            raise
        self._conexao = conexao

    @staticmethod
    def _desconectar(conexao):
        try:
            conexao.disconnect()  # nao espera: sem rede, isso demoraria
        except Exception:
            pass

    def enviar_lote(self, mensagens):
        from awscrt import mqtt

        try:
            if self._conexao is None:
                self._conectar()
            futuros = [self._conexao.publish(topic=TOPICO, payload=json.dumps(m),
                                             qos=mqtt.QoS.AT_LEAST_ONCE)[0] for m in mensagens]
        except Exception as erro:
            self.fechar()
            return 0, erro
        for i, futuro in enumerate(futuros):
            try:
                futuro.result(timeout=self.ESPERA_S)
            except Exception as erro:
                # Descarta a conexao: o que ela ainda guardava para reenviar fica so no disco,
                # e a proxima tentativa abre uma conexao nova.
                self.fechar()
                return i, erro if str(erro) else TimeoutError("sem confirmacao do IoT Core")
        return len(mensagens), None

    def fechar(self):
        conexao, self._conexao = self._conexao, None
        if conexao is not None:
            self._desconectar(conexao)


class EnvioFuncao:
    """Para testes: envia chamando uma funcao(mensagem) que levanta erro se falhar."""

    descricao = "funcao de teste"
    dica = ""

    def __init__(self, funcao):
        self.funcao = funcao

    def enviar_lote(self, mensagens):
        for i, mensagem in enumerate(mensagens):
            try:
                self.funcao(mensagem)
            except Exception as erro:
                return i, erro
        return len(mensagens), None

    def fechar(self):
        pass


class Publicador:
    """Uma thread so, em ordem, em lotes de ate LOTE pacotes. Com internet, envia direto da
    memoria. Na primeira falha, passa a gravar tudo em pendentes.jsonl e tenta de novo, esperando
    cada vez mais (ate 15 s); quando um envio volta a funcionar, esvazia o disco antes de pegar
    os pacotes novos."""

    ESPERAS_S = (2, 4, 8, 15)
    LOTE = 50

    def __init__(self, envio, sem_publicar, pasta, enviar=None):
        self.sem_publicar = sem_publicar
        self.envio = EnvioFuncao(enviar) if enviar else envio
        self.memoria = queue.Queue()
        self.publicados = 0
        self.falhas = 0           # tentativas de envio que falharam (o pacote nao se perde)
        self.ultimo_erro = ""
        self.online = True
        self._parar = threading.Event()
        if sem_publicar:
            return
        self.pendentes = Pendentes(pasta)
        if not self.pendentes.vazio():
            print(f"{self.pendentes.quantidade} pacotes pendentes de uma sessao anterior: "
                  "serao enviados antes dos novos.", flush=True)
        self.thread = threading.Thread(target=self._laco, daemon=True)
        self.thread.start()

    # -- lado da leitura -------------------------------------------------------

    def publicar(self, mensagem):
        if self.sem_publicar:
            print(json.dumps(mensagem, ensure_ascii=False), flush=True)
            self.publicados += 1
        else:
            self.memoria.put(mensagem)

    def na_fila(self):
        return 0 if self.sem_publicar else self.memoria.qsize() + self.pendentes.quantidade

    def no_disco(self):
        return 0 if self.sem_publicar else self.pendentes.quantidade

    def encerrar(self, limite_s=10):
        """Tenta enviar o que esta na memoria por ate limite_s; o que sobrar vai para o disco."""
        if self.sem_publicar:
            return 0
        fim = time.monotonic() + limite_s
        while self.memoria.qsize() and self.online and time.monotonic() < fim:
            time.sleep(0.2)
        self._parar.set()
        self.thread.join(timeout=15)
        self._memoria_para_disco()  # a thread ja parou: so esta thread mexe no disco agora
        self.envio.fechar()
        return self.pendentes.quantidade

    # -- lado do envio (thread) ----------------------------------------------

    def _tentar(self, mensagens):
        """Envia um lote em ordem. Devolve quantos, do inicio, foram confirmados."""
        enviados, erro = self.envio.enviar_lote(mensagens)
        self.publicados += enviados
        if enviados and not self.online:
            self.online = True
            print(f"\n[ok] Conexao com a AWS de volta. Enviando {self.pendentes.quantidade} "
                  "pacotes pendentes.", flush=True)
        if erro is not None:
            self.falhas += 1
            self.ultimo_erro = (str(erro).splitlines() or [""])[0][:160] or type(erro).__name__
            if self.online:
                self.online = False
                print(f"\n[!] Sem conexao com a AWS ({self.ultimo_erro}). "
                      "Guardando os pacotes no disco.", flush=True)
                if self.falhas == 1 and self.envio.dica:
                    print(f"    {self.envio.dica}", flush=True)
        return enviados

    def _memoria_para_disco(self, primeiros=()):
        lote = list(primeiros)
        while True:
            try:
                lote.append(self.memoria.get_nowait())
            except queue.Empty:
                break
        self.pendentes.acrescentar(lote)

    def _esperar_para_tentar(self, tentativa):
        espera = self.ESPERAS_S[min(tentativa, len(self.ESPERAS_S) - 1)]
        fim = time.monotonic() + espera
        while time.monotonic() < fim and not self._parar.is_set():
            # enquanto espera, o que chega vai para o disco (sobrevive a fechar a ponte)
            self._memoria_para_disco()
            time.sleep(0.2)

    def _esvaziar_disco(self):
        """Envia o que esta no disco, em lotes. Devolve False se um envio falhou."""
        self._memoria_para_disco()
        itens = self.pendentes.proximos()
        i = 0
        while i < len(itens) and not self._parar.is_set():
            if itens[i][0] is None:  # linha estragada no disco: pula
                self.pendentes.confirmar(itens[i][1])
                i += 1
                continue
            bloco = []
            while i + len(bloco) < len(itens) and len(bloco) < self.LOTE and itens[i + len(bloco)][0] is not None:
                bloco.append(itens[i + len(bloco)])
            enviados = self._tentar([m for m, _ in bloco])
            for _, depois in bloco[:enviados]:
                self.pendentes.confirmar(depois)
            if enviados < len(bloco):
                return False
            i += len(bloco)
            if self.memoria.qsize() > 20:
                self._memoria_para_disco()
        return True

    def _laco(self):
        tentativa = 0
        while not self._parar.is_set():
            if not self.pendentes.vazio():
                ok = self._esvaziar_disco()
            else:
                try:
                    lote = [self.memoria.get(timeout=0.5)]
                except queue.Empty:
                    continue
                while len(lote) < self.LOTE:
                    try:
                        lote.append(self.memoria.get_nowait())
                    except queue.Empty:
                        break
                enviados = self._tentar(lote)
                ok = enviados == len(lote)
                if not ok:
                    self._memoria_para_disco(primeiros=lote[enviados:])
            if ok:
                tentativa = 0
            elif not self._parar.is_set():
                self._esperar_para_tentar(tentativa)
                tentativa += 1


# ---------------------------------------------------------------------------
# Entradas: porta serial (achada sozinha ou fixa) ou arquivo
# ---------------------------------------------------------------------------

class ReceptorDesconectado(Exception):
    pass


def classificar_linha(texto):
    """'receptor', 'transmissor' ou None (nao da para saber por esta linha)."""
    texto = texto.strip()
    if texto.startswith(("TLM:", "EXT:", "ACC:")):
        return "receptor"
    if texto.startswith("CSV,"):
        return "transmissor"
    log = RE_LOG_ESP.match(texto)
    if log:
        if log.group(1) in TAGS_RECEPTOR:
            return "receptor"
        if log.group(1) in TAGS_TRANSMISSOR:
            return "transmissor"
    return None


def abrir_porta(dispositivo):
    import serial

    return serial.Serial(dispositivo, BAUD, timeout=0.5)


def sondar(conexao, segundos):
    """Escuta a porta por ate `segundos`. Devolve (veredito, linhas lidas)."""
    linhas = []
    fim = time.monotonic() + segundos
    while time.monotonic() < fim:
        bruta = conexao.readline()
        if not bruta:
            continue
        texto = bruta.decode("ascii", errors="ignore")
        linhas.append(texto)
        tipo = classificar_linha(texto)
        if tipo:
            return tipo, linhas
    return ("silencio" if not linhas else "desconhecido"), linhas


def portas_usb():
    from serial.tools import list_ports

    # So portas USB (vid conhecido pelo Windows): portas Bluetooth podem travar ao abrir
    return [p for p in list_ports.comports() if p.vid is not None]


def esperar_receptor(porta_fixa, parar):
    """Bloqueia ate achar o receptor. Devolve (conexao aberta, linhas ja lidas, nome da porta)."""
    import serial

    avisou = False
    avisos = set()  # cada aviso de porta aparece uma vez so (nao repete a cada busca)
    rejeitadas = {}  # dispositivo -> hwid do transmissor (nao sonda de novo ate trocar a placa)

    def avisar(texto):
        if texto not in avisos:
            avisos.add(texto)
            print(texto, flush=True)

    while not parar.is_set():
        if porta_fixa:
            candidatas, vids = [porta_fixa], {}
        else:
            usb = portas_usb()
            presentes = {p.device: p.hwid for p in usb}
            vids = {p.device: p.vid for p in usb}
            for dispositivo in list(rejeitadas):
                if presentes.get(dispositivo) != rejeitadas[dispositivo]:
                    del rejeitadas[dispositivo]  # desligou ou trocou de placa: sonda de novo
            # Conversores conhecidos primeiro
            usb.sort(key=lambda p: p.vid not in VIDS_CONHECIDOS)
            candidatas = [p.device for p in usb if p.device not in rejeitadas]
        silenciosas = []
        for dispositivo in candidatas:
            try:
                conexao = abrir_porta(dispositivo)
            except (serial.SerialException, OSError) as erro:
                motivo = (str(erro).splitlines() or [""])[0][:90]
                avisar(f"  {dispositivo}: nao abriu ({motivo}). "
                       "Esta aberta no monitor do ESP-IDF, PuTTY ou na IDE?")
                continue
            try:
                veredito, linhas = sondar(conexao, SONDA_S)
            except (serial.SerialException, OSError):
                conexao.close()
                continue
            if veredito == "receptor" or (porta_fixa and veredito != "transmissor"):
                return conexao, linhas, dispositivo
            if veredito == "silencio":
                silenciosas.append((conexao, linhas, dispositivo))
                continue
            conexao.close()
            if veredito == "transmissor":
                avisar(f"  {dispositivo}: e o transmissor, nao o receptor. Ignorando.")
                if not porta_fixa:
                    rejeitadas[dispositivo] = presentes.get(dispositivo)
        # Receptor ligado mas sem receber pacotes (transmissor desligado) nao imprime nada.
        # Se so ha uma placa USB, com conversor de ESP32, e ela esta calada, e ele.
        if len(silenciosas) == 1 and len(candidatas) == 1 and vids.get(silenciosas[0][2]) in VIDS_CONHECIDOS:
            return silenciosas[0]
        for conexao, _, _ in silenciosas:
            conexao.close()
        if not avisou:
            print("Aguardando o receptor no USB..." if not porta_fixa
                  else f"Aguardando o receptor em {porta_fixa}...", flush=True)
            avisou = True
        parar.wait(PROCURA_S)
    raise KeyboardInterrupt


def linhas_da_conexao(conexao, iniciais, salvar):
    import serial

    arquivo = open(salvar, "a", encoding="utf-8") if salvar else None
    try:
        for texto in iniciais:
            if arquivo:
                arquivo.write(texto if texto.endswith("\n") else texto + "\n")
            yield texto
        conferido = time.monotonic()
        while True:
            try:
                bruta = conexao.readline()
            except (serial.SerialException, OSError) as erro:
                raise ReceptorDesconectado((str(erro).splitlines() or [""])[0][:120]) from None
            if not bruta:
                # Sem dados: alguns drivers nao dao erro quando o cabo sai, so param de mandar.
                # A cada 5 s confere se a porta ainda existe.
                if time.monotonic() - conferido >= 5:
                    conferido = time.monotonic()
                    if conexao.port not in {p.device for p in portas_usb()}:
                        raise ReceptorDesconectado("a porta sumiu")
                continue
            texto = bruta.decode("ascii", errors="ignore")
            if arquivo:
                arquivo.write(texto if texto.endswith("\n") else texto + "\n")
                arquivo.flush()
            yield texto
    finally:
        if arquivo:
            arquivo.close()
        conexao.close()


def linhas_do_arquivo(caminho):
    with open(caminho, encoding="utf-8", errors="ignore") as arquivo:
        yield from arquivo


def listar_portas():
    from serial.tools import list_ports

    portas = list(list_ports.comports())
    if not portas:
        print("Nenhuma porta serial encontrada. O receptor esta ligado no USB?")
    for p in portas:
        conversor = VIDS_CONHECIDOS.get(p.vid, "")
        print(f"{p.device:8} {p.description}" + (f"  [{conversor}]" if conversor else ""))


# ---------------------------------------------------------------------------
# Trava (uma ponte por vez) e estado do voo
# ---------------------------------------------------------------------------

def travar(pasta):
    """Impede duas pontes ao mesmo tempo (elas brigariam pela porta e pelo pendentes.jsonl)."""
    arquivo = open(pasta / "ponte.lock", "a+")
    try:
        if os.name == "nt":
            import msvcrt

            arquivo.seek(0)
            msvcrt.locking(arquivo.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl

            fcntl.flock(arquivo.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        sys.exit("Outra ponte ja esta rodando neste computador (feche a outra janela).")
    return arquivo  # manter aberto ate o fim


def ler_estado(pasta):
    try:
        estado = json.loads((pasta / "estado.json").read_text(encoding="utf-8"))
        if time.time() - estado["quando"] <= RETOMAR_VOO_S:
            return estado
    except (OSError, ValueError, KeyError):
        pass
    return None


def salvar_estado(pasta, voo, seq):
    temporario = pasta / "estado.json.tmp"
    temporario.write_text(json.dumps({"voo": voo, "seq": seq, "quando": time.time()}), encoding="utf-8")
    os.replace(temporario, pasta / "estado.json")


# ---------------------------------------------------------------------------

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    entrada = parser.add_mutually_exclusive_group()
    entrada.add_argument("--porta", help="porta serial fixa do receptor (ex.: COM10). Sem ela, acha sozinha")
    entrada.add_argument("--arquivo", help="captura da serial para reenviar (TLM:/EXT:/ACC:)")
    entrada.add_argument("--listar-portas", action="store_true", help="mostra as portas seriais e sai")
    parser.add_argument("--voo", help="id do voo (padrao: data e hora do GPS, ex.: 2026-12-02_16h01)")
    parser.add_argument("--prefixo", default="", help="prefixo do id automatico (ex.: 'bancada-')")
    parser.add_argument("--manter-voo", action="store_true",
                        help="nao abrir voo novo quando o transmissor reiniciar")
    parser.add_argument("--ritmo", type=float, default=4.5,
                        help="so com --arquivo: pacotes por segundo ao reenviar (padrao 4.5, como o receptor)")
    parser.add_argument("--salvar", help="ao vivo: grava tambem as linhas recebidas neste arquivo (captura)")
    parser.add_argument("--sem-publicar", action="store_true", help="so mostra o JSON, nao envia nada")
    parser.add_argument("--certificados", default=str(PASTA_CERTIFICADOS),
                        help="pasta com o certificado do AWS IoT (padrao: certificados/ na raiz do repositorio)")
    parser.add_argument("--client-id", default=CLIENT_ID_PADRAO,
                        help=f"client id do MQTT, o que a policy do certificado permite (padrao {CLIENT_ID_PADRAO})")
    parser.add_argument("--https", action="store_true",
                        help="envia por HTTPS com o login da AWS CLI mesmo havendo certificado")
    parser.add_argument("--perfil", default="utfpr-projeto", help="perfil da AWS CLI (envio por HTTPS)")
    parser.add_argument("--pasta", default=str(PASTA_PADRAO),
                        help="onde ficam os pacotes pendentes (padrao: dados_ponte/ na raiz do repositorio)")
    args = parser.parse_args()

    if args.listar_portas:
        listar_portas()
        return
    ao_vivo = not args.arquivo

    envio = None
    if not args.sem_publicar:
        try:
            arquivos = None if args.https else achar_certificados(args.certificados)
        except ValueError as erro:
            sys.exit(str(erro))
        envio = EnvioMqtt(*arquivos, args.client_id) if arquivos else EnvioHttps(args.perfil)
        print(f"Envio: {envio.descricao}", flush=True)

    pasta = Path(args.pasta)
    trava = None
    if not args.sem_publicar:
        pasta.mkdir(parents=True, exist_ok=True)
        trava = travar(pasta)

    retomar = ler_estado(pasta) if ao_vivo and not args.sem_publicar else None
    voos = Voos(args.voo, args.prefixo, not args.manter_voo, retomar)
    publicador = Publicador(envio, args.sem_publicar, pasta)
    intervalo = 1 / args.ritmo if args.arquivo and args.ritmo > 0 else 0
    parar = threading.Event()

    lidos = 0
    perdidos = 0
    descartadas = 0
    ultimo_seq = None
    ultimo_ts = 0
    inicio = time.monotonic()
    ultimo_aviso = inicio
    ultimo_estado = 0.0

    def enviar(pacote):
        nonlocal lidos, perdidos, ultimo_seq, ultimo_ts, ultimo_estado
        if ultimo_seq is not None:
            salto = (pacote["seq"] - ultimo_seq - 1) & 0xFFFF
            if salto < 0x8000:
                perdidos += salto
        ultimo_seq = pacote["seq"]
        # ts: hora em que o pacote chegou no PC, em ms, sempre crescente. Com o voo, e a chave
        # do pacote no DynamoDB: o mesmo pacote reenviado cai no mesmo item.
        ultimo_ts = max(int(time.time() * 1000), ultimo_ts + 1)
        mensagem = {"voo": voos.para(pacote), **pacote, "ts": ultimo_ts}
        if intervalo:  # arquivo: mantem o ritmo do receptor
            espera = inicio + lidos * intervalo - time.monotonic()
            if espera > 0:
                time.sleep(espera)
        publicador.publicar(mensagem)
        lidos += 1
        if ao_vivo and not args.sem_publicar and time.monotonic() - ultimo_estado >= 2:
            ultimo_estado = time.monotonic()
            salvar_estado(pasta, voos.atual, pacote["seq"])

    def aviso_periodico():
        nonlocal ultimo_aviso
        agora = time.monotonic()
        if args.sem_publicar or agora - ultimo_aviso < 5:
            return
        ultimo_aviso = agora
        situacao = "online" if publicador.online else "SEM INTERNET"
        print(f"  [{situacao}] voo {voos.atual}: {lidos} pacotes, {publicador.publicados} publicados, "
              f"{publicador.no_disco()} pendentes no disco, perdidos no radio {perdidos}", flush=True)

    def consumir(linhas):
        nonlocal descartadas
        montador = Montador()
        try:
            for texto in linhas:
                for pacote in montador.linha(texto):
                    enviar(pacote)
                aviso_periodico()
            for pacote in montador.terminar():
                enviar(pacote)
        finally:
            descartadas += montador.descartadas

    print(f"Ponte do receptor -> AWS IoT ({TOPICO}). Ctrl+C para parar.", flush=True)
    try:
        if args.arquivo:
            consumir(linhas_do_arquivo(args.arquivo))
        else:
            while True:
                conexao, iniciais, dispositivo = esperar_receptor(args.porta, parar)
                print(f"Receptor em {dispositivo} ({BAUD} baud). Lendo...", flush=True)
                try:
                    consumir(linhas_da_conexao(conexao, iniciais, args.salvar))
                except ReceptorDesconectado as erro:
                    print(f"\n[!] Receptor desconectado de {dispositivo} ({erro}). "
                          "Ligue de novo: a ponte volta sozinha.", flush=True)
    except KeyboardInterrupt:
        print("\nParando...", flush=True)
        parar.set()

    if ao_vivo and voos.atual and ultimo_seq is not None and not args.sem_publicar:
        salvar_estado(pasta, voos.atual, ultimo_seq)
    sobrou = publicador.encerrar()
    print(f"Fim: {lidos} pacotes lidos, {publicador.publicados} publicados, {perdidos} perdidos no radio "
          f"(pelo contador), {descartadas} linhas descartadas.")
    if voos.atual:
        print(f"Voo: {voos.atual}" + (f" (+{voos.reinicios} reinicio(s) do transmissor)" if voos.reinicios else ""))
    if sobrou:
        print(f"{sobrou} pacotes ficaram em {publicador.pendentes.caminho} e serao enviados na proxima "
              f"vez que a ponte abrir com internet.\nUltimo erro de envio: {publicador.ultimo_erro}\n"
              f"{envio.dica}")
    if trava:
        trava.close()


if __name__ == "__main__":
    main()
