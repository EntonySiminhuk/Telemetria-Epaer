// Camada de dados: conversa com a API (Lambda epaer-api) e guarda os pontos de um voo.
// Nao mexe no DOM: as partes visuais recebem um DadosVoo e desenham a partir dele.

import { API_URL, INTERVALO_MS, MAX_POR_PEDIDO, TIMEOUT_MS } from "./config.js";

// Bits de `flags` do pacote versao 2 (DADOS_PARA_DASHBOARD.md, na raiz do repositorio).
// O bit 6 (64) era tensao/corrente na versao 1 e nao e mais usado.
export const FLAGS = {
  POSICAO: 1 << 0,   // latitude e longitude validas
  GPS_VIVO: 1 << 1,  // GPS mandando dados (data/hora e satelites validos)
  IMU: 1 << 2,       // roll e pitch validos
  RUMO: 1 << 3,      // rumo valido
  ALT_SOLO: 1 << 4,  // altura sobre o solo valida (na versao 1: altitude barometrica)
  VEL: 1 << 5,       // velocidade valida
  ACC: 1 << 7,       // aceleracao (ax, ay, az) valida
};

// Altura sobre o solo em metros (0 = onde o transmissor ligou), ou null sem dado.
// Versao 2 manda `alt_solo`; voos antigos (versao 1) mandavam o mesmo dado como `alt_bar`.
export function altSolo(p) {
  if (!temFlag(p, FLAGS.ALT_SOLO)) {
    return null;
  }
  const valor = p.alt_solo ?? p.alt_bar;
  return Number.isFinite(valor) ? valor : null;
}

// Aceleracao em g nos tres eixos e a carga (modulo do vetor), ou null sem dado.
// X = para a frente, Y = para a esquerda, Z = para cima. Parado e nivelado: carga ~ 1 g.
export function aceleracao(p) {
  if (!temFlag(p, FLAGS.ACC) || ![p.ax, p.ay, p.az].every(Number.isFinite)) {
    return null;
  }
  return { ax: p.ax, ay: p.ay, az: p.az, carga: Math.hypot(p.ax, p.ay, p.az) };
}

// "Agora" da pagina. Ao vivo e o relogio do computador; no replay, o replay troca
// `agora` pelo instante que esta sendo reproduzido (assim "ha 2 s" e "sem sinal" continuam
// fazendo sentido ao rever um voo antigo).
export const relogio = {
  agora: () => Date.now(),
};

export function temFlag(ponto, flag) {
  return ((ponto?.flags ?? 0) & flag) !== 0;
}

async function pedir(params = {}, sinalExterno) {
  const url = new URL(API_URL);
  for (const [chave, valor] of Object.entries(params)) {
    url.searchParams.set(chave, String(valor));
  }
  const tempo = AbortSignal.timeout(TIMEOUT_MS);
  const sinal = sinalExterno && AbortSignal.any ? AbortSignal.any([sinalExterno, tempo]) : tempo;

  const resposta = await fetch(url, { cache: "no-store", signal: sinal });
  let corpo = null;
  try {
    corpo = await resposta.json();
  } catch {
    // corpo vazio ou que nao e JSON: tratado abaixo
  }
  if (!resposta.ok) {
    throw new Error(corpo?.erro ?? `a API respondeu ${resposta.status}`);
  }
  if (!corpo) {
    throw new Error("resposta vazia da API");
  }
  return corpo;
}

// Lista de voos, do mais recente para o mais antigo: [{voo, pontos, inicio, fim}]
export async function listarVoos() {
  const corpo = await pedir();
  return corpo.voos ?? [];
}

// Pontos de um voo, em ordem de chegada, e as contas sobre eles
export class DadosVoo {
  constructor(id) {
    this.id = id;
    this.pontos = [];
    this.ultimoTs = 0;     // ts (ms) do ultimo ponto: a proxima consulta pede so os mais novos
    this.ultimoSeq = null;
    this.perdidos = 0;     // saltos no contador do pacote
    this.reinicios = 0;    // contador voltou para tras: transmissor reiniciado
    this.altMax = null;    // maior altura sobre o solo do voo (m)
    this.cargaMax = null;  // maior carga do voo (g)
  }

  // Acrescenta os pontos novos e devolve quantos entraram de fato
  adicionar(novos) {
    const ordenados = [...novos].sort((a, b) => a.ts - b.ts);
    let entraram = 0;
    for (const ponto of ordenados) {
      if (!(ponto.ts > this.ultimoTs)) {
        continue; // repetido ou fora de ordem
      }
      if (Number.isInteger(ponto.seq)) {
        if (this.ultimoSeq !== null) {
          // Mesma conta do receptor (conta_perdidos): diferenca em 16 bits,
          // salto "para tras" (>= 32768) e transmissor reiniciado, nao perda.
          const salto = (ponto.seq - this.ultimoSeq - 1) & 0xffff;
          if (salto < 0x8000) {
            this.perdidos += salto;
          } else {
            this.reinicios += 1;
          }
        }
        this.ultimoSeq = ponto.seq;
      }
      this.ultimoTs = ponto.ts;
      const alt = altSolo(ponto);
      if (alt !== null && (this.altMax === null || alt > this.altMax)) {
        this.altMax = alt;
      }
      const acc = aceleracao(ponto);
      if (acc && (this.cargaMax === null || acc.carga > this.cargaMax)) {
        this.cargaMax = acc.carga;
      }
      this.pontos.push(ponto);
      entraram += 1;
    }
    return entraram;
  }

  get ultimo() {
    return this.pontos.at(-1) ?? null;
  }

  get recebidos() {
    return this.pontos.length;
  }

  // Pacotes recebidos por segundo nos ultimos 10 s do voo (o receptor real manda ~4,5/s)
  get taxa() {
    const ultimo = this.ultimo;
    if (!ultimo) {
      return null;
    }
    let n = 0;
    let primeiroTs = ultimo.ts;
    for (let i = this.pontos.length - 1; i >= 0 && this.pontos[i].ts >= ultimo.ts - 10_000; i -= 1) {
      n += 1;
      primeiroTs = this.pontos[i].ts;
    }
    const segundos = (ultimo.ts - primeiroTs) / 1000;
    return n >= 2 && segundos > 0 ? (n - 1) / segundos : null;
  }

  get perdaPct() {
    const esperados = this.recebidos + this.perdidos;
    return esperados ? (100 * this.perdidos) / esperados : 0;
  }
}

// Consulta a API em ciclo e avisa quando chegam pontos novos.
// Um contador de "geracao" descarta respostas que chegam depois de trocar de voo.
export class Monitor {
  constructor({ aoAtualizar, aoErro }) {
    this.aoAtualizar = aoAtualizar;
    this.aoErro = aoErro;
    this.voo = null;
    this.geracao = 0;
    this.falhas = 0;
    this.timer = null;
    this.controle = null;
  }

  iniciar(id) {
    this.parar();
    this.voo = new DadosVoo(id);
    this.falhas = 0;
    const geracao = this.geracao;
    this.aoAtualizar(this.voo, 0);
    this.#ciclo(geracao);
    return this.voo;
  }

  parar() {
    this.geracao += 1;
    clearTimeout(this.timer);
    this.controle?.abort();
  }

  async #ciclo(geracao) {
    let atraso = INTERVALO_MS;
    try {
      this.controle = new AbortController();
      const corpo = await pedir({ voo: this.voo.id, desde: this.voo.ultimoTs }, this.controle.signal);
      if (geracao !== this.geracao) {
        return; // trocou de voo enquanto esperava
      }
      const pontos = corpo.pontos ?? [];
      const entraram = this.voo.adicionar(pontos);
      this.falhas = 0;
      this.aoAtualizar(this.voo, entraram);
      if (pontos.length >= MAX_POR_PEDIDO) {
        atraso = 0; // voo longo abrindo agora: ainda ha pontos para baixar
      }
    } catch (erro) {
      if (geracao !== this.geracao) {
        return; // cancelado por parar()
      }
      this.falhas += 1;
      // espera cada vez mais entre tentativas, ate 15 s
      atraso = Math.min(INTERVALO_MS * 2 ** this.falhas, 15000);
      this.aoErro(erro.name === "TimeoutError" ? new Error("a API demorou demais para responder") : erro);
    }
    if (geracao === this.geracao) {
      this.timer = setTimeout(() => this.#ciclo(geracao), atraso);
    }
  }
}
