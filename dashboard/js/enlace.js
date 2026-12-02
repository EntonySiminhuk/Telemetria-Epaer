// Parte 5: qualidade do enlace LoRa e distancia ate a estacao de solo.
//
// Limites do README do receptor (SF7, 125 kHz):
//   RSSI: bom acima de -100 dBm; sensibilidade perto de -123 dBm
//   SNR:  bom positivo; limite de demodulacao perto de -7,5 dB
//
// A estacao de solo nao tem GPS. A posicao dela vem de uma marcacao no mapa (salva no
// navegador) ou, sem marcacao, do ponto de partida do voo (primeira posicao do aviao).
//
// "Sinal x distancia": no espaco livre o RSSI cai com o log da distancia
// (RSSI = a + b*log10(d)). Um ajuste por minimos quadrados da a tendencia e, extrapolando
// ate -123 dBm, uma estimativa do alcance. E so uma estimativa: obstaculos, a antena e a
// orientacao do aviao mudam tudo, entao o alcance real precisa ser confirmado em campo.

import { FLAGS, relogio, temFlag } from "./dados.js";
import { cardeal, direcaoGraus, distanciaM, formatarDistancia } from "./geo.js";
import { formatarTempo, lerCores, pluginLimites } from "./graficos.js";

export const RSSI_BOM = -100;
export const RSSI_LIMITE = -123;
export const SNR_LIMITE = -7.5;

const AMOSTRAS_QUALIDADE = 10;     // media dos ultimos pacotes para a qualidade atual
const JANELA_PERDA_MS = 60_000;    // perda "recente" = ultimo minuto
const SEM_SINAL_MS = 5_000;        // sem pacote por mais que isso = sem sinal
const DIST_MIN_AJUSTE_M = 20;      // perto da estacao o RSSI satura: fica fora do ajuste
const PONTOS_MIN_AJUSTE = 30;

function num(valor, casas) {
  const fator = 10 ** casas;
  const arredondado = Math.round(valor * fator) / fator || 0;
  return arredondado.toLocaleString("pt-BR", { minimumFractionDigits: casas, maximumFractionDigits: casas });
}

// Ajuste RSSI = a + b*log10(d). Devolve null se os dados nao permitem um ajuste confiavel.
export function ajustarLog(amostras) {
  const usados = amostras.filter((s) => s.dist >= DIST_MIN_AJUSTE_M);
  if (usados.length < PONTOS_MIN_AJUSTE) {
    return null;
  }
  const xs = usados.map((s) => Math.log10(s.dist));
  const ys = usados.map((s) => s.rssi);
  const n = xs.length;
  const mx = xs.reduce((a, b) => a + b, 0) / n;
  const my = ys.reduce((a, b) => a + b, 0) / n;
  let sxx = 0;
  let sxy = 0;
  let syy = 0;
  for (let i = 0; i < n; i += 1) {
    sxx += (xs[i] - mx) ** 2;
    sxy += (xs[i] - mx) * (ys[i] - my);
    syy += (ys[i] - my) ** 2;
  }
  // precisa de distancias variadas (fator 3 ou mais) para a inclinacao fazer sentido
  if (Math.max(...xs) - Math.min(...xs) < 0.5 || sxx === 0) {
    return null;
  }
  const b = sxy / sxx;
  const a = my - b * mx;
  const r2 = syy > 0 ? (sxy * sxy) / (sxx * syy) : 0;
  if (b >= -1) {
    return null; // sinal nao cai com a distancia: nao da para extrapolar
  }
  const alcance = 10 ** ((RSSI_LIMITE - a) / b);
  return { a, b, r2, n, alcance, dMin: 10 ** Math.min(...xs), dMax: 10 ** Math.max(...xs) };
}

// Perda de pacotes nos pontos dados, pelo salto do contador (mesma conta do receptor)
export function perdaPorSeq(pontos) {
  let esperados = 0;
  let recebidos = 0;
  let anterior = null;
  for (const p of pontos) {
    if (!Number.isInteger(p.seq)) {
      continue;
    }
    recebidos += 1;
    if (anterior === null) {
      esperados += 1;
    } else {
      const salto = (p.seq - anterior) & 0xffff;
      esperados += salto >= 1 && salto < 0x8000 ? salto : 1; // reinicio do transmissor conta 1
    }
    anterior = p.seq;
  }
  return esperados ? { esperados, recebidos, pct: (100 * (esperados - recebidos)) / esperados } : null;
}

export function classificar(rssi, snr) {
  if (rssi <= -115 || snr <= -5) {
    return { nivel: "critico", rotulo: "No limite", icone: "✕" };
  }
  if (rssi > RSSI_BOM && snr > 0) {
    return { nivel: "bom", rotulo: "Bom", icone: "✓" };
  }
  return { nivel: "atencao", rotulo: "Atenção", icone: "!" };
}

export class PainelEnlace {
  // el: { qualidade, qualidadeDetalhe, margem, margemDetalhe, perda, perdaDetalhe,
  //       distancia, distanciaDetalhe, estacaoTexto, dispersao, dispersaoAviso, alcance, legenda }
  constructor(el) {
    this.el = el;
    this.estacaoManual = null;
    this.cores = typeof Chart !== "undefined" ? lerCores() : null;
    if (this.cores) {
      this.#criarDispersao();
      window.matchMedia?.("(prefers-color-scheme: dark)").addEventListener?.("change", () => {
        this.cores = lerCores();
        this.#aplicarCores();
        this.grafico.update("none");
      });
    } else {
      el.dispersaoAviso.textContent = "Não foi possível carregar a biblioteca de gráficos.";
      el.dispersaoAviso.hidden = false;
    }
    this.#reiniciar(null);
  }

  // estacao = {lat, lon} marcada no mapa, ou null para usar o ponto de partida
  definirEstacao(estacao) {
    this.estacaoManual = estacao;
    this.#recalcularDistancias();
    this.#desenhar();
  }

  get referencia() {
    return this.estacaoManual ?? this.partida;
  }

  atualizar(voo) {
    if (voo !== this.voo) {
      this.#reiniciar(voo);
    }
    if (!voo) {
      this.#desenhar();
      return;
    }
    const novos = voo.pontos.slice(this.indice);
    this.indice = voo.pontos.length;
    let recalcular = false;
    for (const p of novos) {
      const posicao = temFlag(p, FLAGS.POSICAO) && Number.isFinite(p.lat) && Number.isFinite(p.lon);
      if (posicao && !this.partida) {
        this.partida = { lat: p.lat, lon: p.lon };
        recalcular = !this.estacaoManual; // a referencia acabou de surgir
      }
      if (posicao && Number.isFinite(p.rssi)) {
        this.amostras.push({ lat: p.lat, lon: p.lon, rssi: p.rssi, ts: p.ts, dist: NaN });
      }
    }
    if (recalcular) {
      this.#recalcularDistancias();
    } else {
      for (let i = this.amostras.length - 1; i >= 0 && Number.isNaN(this.amostras[i].dist); i -= 1) {
        this.#medir(this.amostras[i]);
      }
    }
    this.#desenhar();
  }

  #reiniciar(voo) {
    this.voo = voo;
    this.indice = 0;
    this.partida = null;
    this.amostras = [];
    this.distMax = 0;
  }

  #medir(amostra) {
    const ref = this.referencia;
    amostra.dist = ref ? distanciaM(ref, amostra) : NaN;
    if (amostra.dist > this.distMax) {
      this.distMax = amostra.dist;
    }
  }

  #recalcularDistancias() {
    this.distMax = 0;
    for (const amostra of this.amostras) {
      this.#medir(amostra);
    }
  }

  #desenhar() {
    const voo = this.voo;
    const ultimo = voo?.ultimo ?? null;
    const el = this.el;

    // --- Qualidade (media dos ultimos pacotes) e margem ate a sensibilidade
    const recentes = (voo?.pontos ?? []).slice(-AMOSTRAS_QUALIDADE).filter((p) => Number.isFinite(p.rssi));
    const semSinal = !ultimo || relogio.agora() - ultimo.ts > SEM_SINAL_MS;
    if (!recentes.length) {
      this.#qualidade(null, voo ? "Aguardando pacotes" : "Nenhum voo selecionado");
      el.margem.textContent = "—";
      el.margemDetalhe.textContent = `Sensibilidade do SF7: ${num(RSSI_LIMITE, 0)} dBm`;
    } else {
      const rssi = recentes.reduce((s, p) => s + p.rssi, 0) / recentes.length;
      const snr = recentes.reduce((s, p) => s + (Number.isFinite(p.snr) ? p.snr : 0), 0) / recentes.length;
      const detalhe = `Média dos últimos ${recentes.length}: ${num(rssi, 0)} dBm · SNR ${num(snr, 1)} dB`;
      if (semSinal) {
        this.#qualidade({ nivel: "critico", rotulo: "Sem sinal", icone: "✕" },
          `Nenhum pacote há mais de ${SEM_SINAL_MS / 1000} s. Último: ${num(ultimo.rssi, 0)} dBm`);
      } else {
        this.#qualidade(classificar(rssi, snr), detalhe);
      }
      el.margem.textContent = `${num(rssi - RSSI_LIMITE, 0)} dB`;
      el.margemDetalhe.textContent = `Até a sensibilidade do SF7 (${num(RSSI_LIMITE, 0)} dBm)`;
    }

    // --- Perda de pacotes: ultimo minuto e voo inteiro
    if (voo && ultimo) {
      const minuto = perdaPorSeq(voo.pontos.filter((p) => p.ts >= ultimo.ts - JANELA_PERDA_MS));
      el.perda.textContent = minuto ? `${num(minuto.pct, 1)}%` : "—";
      el.perdaDetalhe.textContent =
        `Último minuto: ${minuto ? minuto.esperados - minuto.recebidos : 0} de ${minuto?.esperados ?? 0}`
        + ` · voo inteiro: ${num(voo.perdaPct, 1)}%`;
    } else {
      el.perda.textContent = "—";
      el.perdaDetalhe.textContent = "Pelo salto no contador de pacotes";
    }

    // --- Distancia ate a estacao
    const ref = this.referencia;
    el.estacaoTexto.textContent = this.estacaoManual
      ? "Estação marcada no mapa"
      : "Estação = ponto de partida (aproximação). Marque a posição real no mapa.";
    const ultimaAmostra = this.amostras.at(-1);
    if (ref && ultimaAmostra && Number.isFinite(ultimaAmostra.dist)) {
      el.distancia.textContent = formatarDistancia(ultimaAmostra.dist);
      const direcao = direcaoGraus(ref, ultimaAmostra);
      el.distanciaDetalhe.textContent = ultimaAmostra.dist < 5
        ? `Junto à estação · máx. no voo: ${formatarDistancia(this.distMax)}`
        : `Avião a ${cardeal(direcao)} (${Math.round(direcao)}°) da estação · máx.: ${formatarDistancia(this.distMax)}`;
    } else {
      el.distancia.textContent = "—";
      el.distanciaDetalhe.textContent = ref ? "Sem posição do avião ainda" : "Sem posição de referência ainda";
    }

    this.#desenharDispersao();
  }

  #qualidade(estado, detalhe) {
    const el = this.el;
    el.qualidade.className = `status status--${estado?.nivel ?? "neutro"}`;
    const icone = document.createElement("span");
    icone.className = "status-icone";
    icone.setAttribute("aria-hidden", "true");
    icone.textContent = estado?.icone ?? "…";
    el.qualidade.replaceChildren(icone, estado?.rotulo ?? "—");
    el.qualidadeDetalhe.textContent = detalhe;
  }

  // ------------------------------------------------------------ dispersao

  #criarDispersao() {
    const canvas = document.createElement("canvas");
    canvas.setAttribute("role", "img");
    canvas.setAttribute("aria-label", "Gráfico de dispersão: RSSI de cada pacote pela distância até a estação");
    this.el.dispersao.prepend(canvas);

    this.grafico = new Chart(canvas, {
      type: "scatter",
      data: {
        datasets: [
          { label: "Pacotes", data: [], pointRadius: 2.5, pointHoverRadius: 5, pointHitRadius: 8 },
          {
            label: "Tendência (ajuste log)", type: "line", data: [], borderWidth: 2, pointRadius: 0,
            pointHitRadius: 0, tension: 0,
          },
        ],
      },
      options: {
        parsing: false,
        animation: false,
        responsive: true,
        maintainAspectRatio: false,
        interaction: { mode: "nearest", intersect: false, axis: "xy" },
        scales: {
          x: {
            type: "logarithmic",
            min: 1,
            title: { display: true, text: "Distância até a estação (escala log)" },
            ticks: {
              autoSkip: false,
              maxRotation: 0,
              // so as potencias de 10 (1 m, 10 m, 100 m, 1 km...): o resto fica sem rotulo
              callback: (v) => (Math.abs(Math.log10(v) - Math.round(Math.log10(v))) < 1e-9 ? formatarDistancia(v) : ""),
            },
            grid: { drawTicks: false },
          },
          y: {
            suggestedMin: RSSI_LIMITE - 5,
            suggestedMax: -30,
            title: { display: true, text: "RSSI (dBm)" },
            ticks: { maxTicksLimit: 6 },
            grid: { drawTicks: false },
          },
        },
        plugins: {
          legend: { display: false },
          tooltip: {
            filter: (item) => item.datasetIndex === 0,
            callbacks: {
              title: () => "",
              label: (item) => {
                const a = item.raw;
                return `${num(a.y, 0)} dBm  a ${formatarDistancia(a.x)} · T+ ${formatarTempo(a.t)}`;
              },
            },
          },
          epaerLimites: {
            linhas: [{ y: RSSI_LIMITE, rotulo: `Sensibilidade SF7 (${num(RSSI_LIMITE, 0)} dBm)` }],
          },
        },
      },
      plugins: [pluginLimites],
    });
    this.#aplicarCores();
  }

  #aplicarCores() {
    const c = this.cores;
    const [pontos, tendencia] = this.grafico.data.datasets;
    pontos.backgroundColor = `${c.series[0]}99`; // semitransparente: pontos sobrepostos ficam visiveis
    pontos.borderColor = "transparent";
    tendencia.borderColor = c.series[1];
    tendencia.backgroundColor = c.series[1];
    for (const eixo of ["x", "y"]) {
      const escala = this.grafico.options.scales[eixo];
      escala.grid.color = c.grade;
      escala.border = { color: c.eixo };
      escala.ticks.color = c.textoEixo;
      escala.title.color = c.textoSuave;
    }
    const tooltip = this.grafico.options.plugins.tooltip;
    Object.assign(tooltip, {
      backgroundColor: c.superficie, borderColor: c.borda, borderWidth: 1, titleColor: c.textoSuave, bodyColor: c.texto,
    });
    Object.assign(this.grafico.options.plugins.epaerLimites, { cor: c.textoEixo, corTexto: c.textoSuave });

    // Legenda (pontos = circulo, tendencia = traco), nas cores de texto
    const item = (classe, cor, texto) => {
      const li = document.createElement("li");
      const chave = document.createElement("span");
      chave.className = classe;
      chave.style.background = cor;
      li.append(chave, texto);
      return li;
    };
    this.el.legenda.replaceChildren(
      item("bolinha", c.series[0], "Pacote recebido"),
      item("traco", c.series[1], "Tendência (ajuste logarítmico)"),
    );
  }

  #desenharDispersao() {
    if (!this.grafico) {
      return;
    }
    const t0 = this.voo?.pontos[0]?.ts ?? 0;
    const validas = this.amostras.filter((s) => Number.isFinite(s.dist));
    const [pontos, tendencia] = this.grafico.data.datasets;
    pontos.data = validas.map((s) => ({ x: Math.max(1, s.dist), y: s.rssi, t: (s.ts - t0) / 1000 }));

    const ajuste = ajustarLog(validas);
    if (ajuste) {
      const curva = [];
      for (let i = 0; i <= 20; i += 1) {
        const d = ajuste.dMin * (ajuste.dMax / ajuste.dMin) ** (i / 20);
        curva.push({ x: d, y: ajuste.a + ajuste.b * Math.log10(d) });
      }
      tendencia.data = curva;
      this.el.alcance.textContent =
        `Alcance estimado até ${num(RSSI_LIMITE, 0)} dBm: ~${formatarDistancia(ajuste.alcance)}`
        + ` (ajuste com ${ajuste.n} pacotes, R² ${num(ajuste.r2, 2)}).`
        + " É uma extrapolação: confirme em campo.";
    } else {
      tendencia.data = [];
      this.el.alcance.textContent = validas.length
        ? `Alcance estimado: precisa de pelo menos ${PONTOS_MIN_AJUSTE} pacotes a distâncias variadas`
          + ` (acima de ${DIST_MIN_AJUSTE_M} m, com a maior pelo menos 3× a menor).`
        : "";
    }

    const aviso = !this.voo
      ? "Selecione um voo"
      : !this.voo.pontos.length
        ? "Aguardando dados"
      : !validas.length ? "Sem pacotes com posição de GPS e RSSI ainda" : "";
    this.el.dispersaoAviso.textContent = aviso;
    this.el.dispersaoAviso.hidden = !aviso;
    this.grafico.update("none");
  }
}
