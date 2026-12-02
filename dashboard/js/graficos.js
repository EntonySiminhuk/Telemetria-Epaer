// Parte 4: graficos no tempo (Chart.js, carregado como global `Chart` no index.html).
//
// Regras seguidas (guia de visualizacao de dados):
// - Um grafico por grandeza. Nunca dois eixos verticais no mesmo grafico: RSSI (dBm) e
//   SNR (dB) ficam em graficos separados.
// - Cores por serie em ordem fixa (serie 1 azul, serie 2 laranja), validadas para
//   daltonismo nos dois temas. A cor segue a serie, nunca a posicao.
// - Com duas series: legenda + nome curto no fim de cada linha. Textos usam as cores de
//   texto da pagina, nunca a cor da serie.
// - Passar o mouse mostra uma linha vertical e todos os valores daquele instante.
// - A tabela "ultimos pacotes" e a alternativa acessivel aos graficos.
// - Eixo x = tempo desde o primeiro pacote do voo ("T+ mm:ss").

import { aceleracao, altSolo, FLAGS, temFlag } from "./dados.js";

const LINHAS_TABELA = 20;
const CHAVE_JANELA = "epaer.graficos.janela";

// valor(p, ctx) devolve o numero ou null (sem dado: a linha fica interrompida)
const GRAFICOS = [
  {
    id: "altura",
    titulo: "Altura sobre o solo",
    unidade: "m",
    casas: 1,
    series: [{ nome: "Altura (0 = chão)", curto: "Alt.", valor: (p) => altSolo(p) }],
  },
  {
    id: "velocidade",
    titulo: "Velocidade sobre o solo",
    unidade: "m/s",
    casas: 1,
    series: [{ nome: "Velocidade (GPS)", curto: "Vel.", valor: (p) => (temFlag(p, FLAGS.VEL) ? p.vel : null) }],
  },
  {
    id: "atitude",
    titulo: "Roll e pitch",
    unidade: "°",
    casas: 0,
    series: [
      { nome: "Roll (+ = asa direita desce)", curto: "Roll", valor: (p) => (temFlag(p, FLAGS.IMU) ? p.roll : null) },
      { nome: "Pitch (+ = nariz desce)", curto: "Pitch", valor: (p) => (temFlag(p, FLAGS.IMU) ? p.pitch : null) },
    ],
  },
  {
    id: "aceleracao",
    titulo: "Aceleração por eixo",
    unidade: "g",
    casas: 2,
    semDados: "Sem dados de aceleração neste voo",
    series: [
      { nome: "X (para a frente)", curto: "X", valor: (p) => aceleracao(p)?.ax ?? null },
      { nome: "Y (para a esquerda)", curto: "Y", valor: (p) => aceleracao(p)?.ay ?? null },
      { nome: "Z (para cima)", curto: "Z", valor: (p) => aceleracao(p)?.az ?? null },
    ],
  },
  {
    id: "carga",
    titulo: "Carga (módulo da aceleração)",
    unidade: "g",
    casas: 2,
    semDados: "Sem dados de aceleração neste voo",
    // 1 g = parado ou voo reto e nivelado: a linha mostra o quanto as manobras se afastam disso
    limites: [{ y: 1, rotulo: "1 g (parado / voo nivelado)" }],
    series: [{ nome: "Carga", curto: "g", valor: (p) => aceleracao(p)?.carga ?? null }],
  },
  {
    id: "rssi",
    titulo: "Sinal recebido (RSSI)",
    unidade: "dBm",
    casas: 0,
    // inclui a sensibilidade no eixo, para a margem ate o limite ficar visivel
    yMinimo: -128,
    limites: [{ y: -123, rotulo: "Sensibilidade SF7 (−123 dBm)" }],
    series: [{ nome: "RSSI", curto: "RSSI", valor: (p) => (Number.isFinite(p.rssi) ? p.rssi : null) }],
  },
  {
    id: "snr",
    titulo: "Relação sinal/ruído (SNR)",
    unidade: "dB",
    casas: 1,
    yMinimo: -10,
    limites: [{ y: -7.5, rotulo: "Limite de demodulação SF7 (−7,5 dB)" }],
    series: [{ nome: "SNR", curto: "SNR", valor: (p) => (Number.isFinite(p.snr) ? p.snr : null) }],
  },
];

// ---------------------------------------------------------------------------
// Formatacao
// ---------------------------------------------------------------------------

function num(valor, casas) {
  if (!Number.isFinite(valor)) {
    return "—";
  }
  const fator = 10 ** casas;
  const arredondado = Math.round(valor * fator) / fator || 0;
  return arredondado.toLocaleString("pt-BR", { minimumFractionDigits: casas, maximumFractionDigits: casas });
}

export function formatarTempo(segundos) {
  const s = Math.max(0, Math.floor(segundos));
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const ss = String(s % 60).padStart(2, "0");
  return h ? `${h}:${String(m).padStart(2, "0")}:${ss}` : `${m}:${ss}`;
}

export function lerCores() {
  const estilo = getComputedStyle(document.documentElement);
  const ler = (nome) => estilo.getPropertyValue(nome).trim();
  return {
    series: [ler("--serie-1"), ler("--serie-2"), ler("--serie-3")],
    grade: ler("--grade"),
    eixo: ler("--eixo"),
    textoEixo: ler("--texto-eixo"),
    texto: ler("--texto"),
    textoSuave: ler("--texto-suave"),
    superficie: ler("--superficie"),
    borda: ler("--borda"),
  };
}

function lerPreferencia(chave) {
  try {
    return localStorage.getItem(chave);
  } catch {
    return null;
  }
}

function salvarPreferencia(chave, valor) {
  try {
    localStorage.setItem(chave, valor);
  } catch {
    // sem armazenamento: so nao lembra a escolha
  }
}

// ---------------------------------------------------------------------------
// Plugins do Chart.js
// ---------------------------------------------------------------------------

// Linha vertical no instante sob o mouse
const pluginCruz = {
  id: "epaerCruz",
  afterDatasetsDraw(chart, _args, opcoes) {
    const ativos = chart.tooltip?.getActiveElements?.() ?? [];
    if (!ativos.length) {
      return;
    }
    const x = ativos[0].element.x;
    const { top, bottom } = chart.chartArea;
    const ctx = chart.ctx;
    ctx.save();
    ctx.strokeStyle = opcoes.cor;
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(x, top);
    ctx.lineTo(x, bottom);
    ctx.stroke();
    ctx.restore();
  },
};

// Linhas horizontais de limite (ex.: sensibilidade do radio), tracejadas: um limite, nao
// uma grade. Opcoes: { linhas: [{y, rotulo}], cor, corTexto }
export const pluginLimites = {
  id: "epaerLimites",
  afterDatasetsDraw(chart, _args, opcoes) {
    const linhas = opcoes.linhas ?? [];
    if (!linhas.length) {
      return;
    }
    const { left, right, top, bottom } = chart.chartArea;
    const escala = chart.scales.y;
    const ctx = chart.ctx;
    ctx.save();
    for (const linha of linhas) {
      const y = escala.getPixelForValue(linha.y);
      if (y < top - 0.5 || y > bottom + 0.5) {
        continue; // fora da area visivel
      }
      ctx.strokeStyle = opcoes.cor;
      ctx.lineWidth = 1;
      ctx.setLineDash([5, 4]);
      ctx.beginPath();
      ctx.moveTo(left, y);
      ctx.lineTo(right, y);
      ctx.stroke();
      ctx.setLineDash([]);
      ctx.font = `600 12px ${Chart.defaults.font.family}`;
      ctx.fillStyle = opcoes.corTexto;
      ctx.textAlign = "left";
      ctx.textBaseline = "bottom";
      ctx.fillText(linha.rotulo, left + 4, y - 3);
    }
    ctx.restore();
  },
};

// Nome curto no fim de cada linha (so com 2+ series), afastando rotulos que se sobrepoem
const pluginRotulos = {
  id: "epaerRotulos",
  afterDatasetsDraw(chart, _args, opcoes) {
    if (chart.data.datasets.length < 2) {
      return;
    }
    const rotulos = [];
    chart.data.datasets.forEach((dataset, i) => {
      const meta = chart.getDatasetMeta(i);
      if (meta.hidden) {
        return;
      }
      for (let j = meta.data.length - 1; j >= 0; j -= 1) {
        const ponto = meta.data[j];
        if (!ponto.skip && Number.isFinite(ponto.y)) {
          rotulos.push({ texto: dataset.curto, x: ponto.x, y: ponto.y });
          break;
        }
      }
    });
    rotulos.sort((a, b) => a.y - b.y);
    for (let i = 1; i < rotulos.length; i += 1) {
      rotulos[i].y = Math.max(rotulos[i].y, rotulos[i - 1].y + 15);
    }
    const ctx = chart.ctx;
    ctx.save();
    ctx.font = `600 13px ${opcoes.fonte}`;
    ctx.fillStyle = opcoes.cor;
    ctx.textBaseline = "middle";
    for (const r of rotulos) {
      ctx.fillText(r.texto, r.x + 6, r.y);
    }
    ctx.restore();
  },
};

// ---------------------------------------------------------------------------

export class GraficosVoo {
  // elementos: { grade, janela (select), botaoTabela, tabela, aviso }
  constructor(elementos) {
    this.el = elementos;
    this.ok = typeof Chart !== "undefined";
    if (!this.ok) {
      elementos.aviso.textContent =
        "Não foi possível carregar a biblioteca de gráficos (Chart.js). Confira a conexão com a internet.";
      elementos.aviso.hidden = false;
      return;
    }

    this.fonte = getComputedStyle(document.body).fontFamily;
    Chart.defaults.font.family = this.fonte;
    Chart.defaults.font.size = 13; // eixos, dicas e titulos dos graficos (o padrao, 12 px, fica miudo)
    this.cores = lerCores();

    const salva = lerPreferencia(CHAVE_JANELA);
    if (salva && [...elementos.janela.options].some((o) => o.value === salva)) {
      elementos.janela.value = salva;
    }
    elementos.janela.addEventListener("change", () => {
      salvarPreferencia(CHAVE_JANELA, elementos.janela.value);
      this.#aplicarJanela();
      this.#redesenhar();
    });

    elementos.botaoTabela.addEventListener("click", () => {
      const abrir = elementos.tabela.hidden;
      elementos.tabela.hidden = !abrir;
      elementos.botaoTabela.setAttribute("aria-expanded", String(abrir));
      elementos.botaoTabela.textContent = abrir ? "Esconder tabela" : "Ver tabela";
      if (abrir) {
        this.#desenharTabela();
      }
    });

    // Cabecalho da tabela, na mesma ordem das colunas de #desenharTabela
    const cabecalho = document.createElement("tr");
    for (const nome of GraficosVoo.colunas()) {
      const th = document.createElement("th");
      th.scope = "col";
      th.textContent = nome;
      cabecalho.append(th);
    }
    elementos.tabela.querySelector("thead").replaceChildren(cabecalho);

    this.graficos = GRAFICOS.map((def) => this.#criarGrafico(def));

    // O tema do sistema mudou (claro/escuro): rele as cores e redesenha
    window.matchMedia?.("(prefers-color-scheme: dark)").addEventListener?.("change", () => {
      this.cores = lerCores();
      for (const g of this.graficos) {
        this.#aplicarCores(g);
      }
      this.#redesenhar();
    });

    this.#reiniciar(null);
  }

  atualizar(voo) {
    if (!this.ok) {
      return;
    }
    if (voo !== this.voo) {
      this.#reiniciar(voo);
    }
    if (!voo) {
      return;
    }

    const novos = voo.pontos.slice(this.indice);
    this.indice = voo.pontos.length;
    if (!novos.length && !this.sujo) {
      return;
    }
    this.sujo = false;

    // Monta os pontos novos de cada serie fora do Chart.js e entrega de uma vez.
    // O Chart.js "vigia" o array de dados: cada push reorganiza a lista interna inteira,
    // entao abrir um voo de 1 h (16 mil pacotes) ponto a ponto levava ~7 s; em bloco, ~0,3 s.
    const blocos = this.graficos.map((g) => g.def.series.map(() => []));
    for (const p of novos) {
      if (this.t0 === null) {
        this.t0 = p.ts;
      }
      const x = (p.ts - this.t0) / 1000;
      this.ultimoX = x;
      this.graficos.forEach((g, ig) => {
        g.def.series.forEach((serie, i) => {
          const y = serie.valor(p, this.ctx);
          const valido = Number.isFinite(y);
          blocos[ig][i].push({ x, y: valido ? y : null });
          if (valido) {
            g.temDados = true;
          }
        });
      });
      this.ultimos.push({ x, p });
    }
    this.graficos.forEach((g, ig) => {
      g.grafico.data.datasets.forEach((dataset, i) => {
        const bloco = blocos[ig][i];
        if (bloco.length > 50) {
          dataset.data = dataset.data.concat(bloco); // array novo: o Chart.js reindexa uma vez so
        } else if (bloco.length) {
          dataset.data.push(...bloco); // poucos pontos (ao vivo): push e mais barato
        }
      });
    });
    if (this.ultimos.length > LINHAS_TABELA) {
      this.ultimos.splice(0, this.ultimos.length - LINHAS_TABELA);
    }

    this.#aplicarJanela();
    this.#redesenhar();
    if (!this.el.tabela.hidden) {
      this.#desenharTabela();
    }
  }

  #reiniciar(voo) {
    this.voo = voo;
    this.indice = 0;
    this.t0 = null;
    this.ultimoX = 0;
    this.ctx = {}; // estado extra que alguma serie precise guardar ao longo do voo
    this.ultimos = [];
    this.sujo = true; // forca um redesenho mesmo sem pontos (limpa o voo anterior)
    for (const g of this.graficos) {
      g.temDados = false;
      for (const dataset of g.grafico.data.datasets) {
        dataset.data = [];
      }
    }
    this.#redesenhar();
    this.#desenharTabela();
  }

  #criarGrafico(def) {
    const figura = document.createElement("figure");
    figura.className = "grafico";

    const cabecalho = document.createElement("figcaption");
    const titulo = document.createElement("h3");
    titulo.textContent = `${def.titulo} (${def.unidade})`;
    cabecalho.append(titulo);
    const legenda = document.createElement("ul");
    legenda.className = "grafico-legenda";
    cabecalho.append(legenda);

    const area = document.createElement("div");
    area.className = "grafico-area";
    const canvas = document.createElement("canvas");
    canvas.setAttribute("role", "img");
    canvas.setAttribute("aria-label", `Gráfico: ${def.titulo} ao longo do voo. Valores na tabela abaixo.`);
    const vazio = document.createElement("p");
    vazio.className = "grafico-vazio";
    area.append(canvas, vazio);

    figura.append(cabecalho, area);
    this.el.grade.append(figura);

    const duasSeries = def.series.length > 1;
    const grafico = new Chart(canvas, {
      type: "line",
      data: {
        datasets: def.series.map((serie) => ({
          label: serie.nome,
          curto: serie.curto,
          data: [],
          borderWidth: 2,
          pointRadius: 0,
          pointHoverRadius: 4,
          pointHitRadius: 12,
          pointStyle: "line",
          tension: 0,
          spanGaps: false,
        })),
      },
      options: {
        parsing: false,
        normalized: true,
        animation: false,
        responsive: true,
        maintainAspectRatio: false,
        interaction: { mode: "index", intersect: false, axis: "x" },
        layout: { padding: { top: 4, right: duasSeries ? 50 : 8 } },
        scales: {
          x: {
            type: "linear",
            min: 0,
            ticks: { maxTicksLimit: 7, callback: (v) => formatarTempo(v) },
            grid: { drawTicks: false },
          },
          y: {
            grace: "8%",
            suggestedMin: def.yMinimo,
            ticks: { maxTicksLimit: 6, callback: (v) => Number(v).toLocaleString("pt-BR", { maximumFractionDigits: 2 }) },
            grid: { drawTicks: false },
          },
        },
        plugins: {
          legend: { display: false }, // legenda propria em HTML (cores de texto + traco da serie)
          tooltip: {
            usePointStyle: true,
            boxPadding: 4,
            callbacks: {
              title: (itens) => (itens.length ? `T+ ${formatarTempo(itens[0].parsed.x)}` : ""),
              label: (item) => `${num(item.parsed.y, def.casas)} ${def.unidade}  ${item.dataset.label}`,
              labelPointStyle: () => ({ pointStyle: "line", rotation: 0 }),
            },
            filter: (item) => Number.isFinite(item.parsed.y),
          },
          epaerCruz: {},
          epaerRotulos: {},
          epaerLimites: { linhas: def.limites ?? [] },
        },
      },
      plugins: [pluginCruz, pluginRotulos, pluginLimites],
    });

    const g = { def, grafico, legenda, vazio, temDados: false };
    this.#aplicarCores(g);
    return g;
  }

  #aplicarCores(g) {
    const c = this.cores;
    const { grafico, def } = g;
    grafico.data.datasets.forEach((dataset, i) => {
      dataset.borderColor = c.series[i];
      dataset.backgroundColor = c.series[i];
    });
    for (const eixo of ["x", "y"]) {
      const escala = grafico.options.scales[eixo];
      escala.grid.color = c.grade;
      escala.border = { color: c.eixo };
      escala.ticks.color = c.textoEixo;
    }
    const tooltip = grafico.options.plugins.tooltip;
    tooltip.backgroundColor = c.superficie;
    tooltip.borderColor = c.borda;
    tooltip.borderWidth = 1;
    tooltip.titleColor = c.textoSuave;
    tooltip.bodyColor = c.texto;
    grafico.options.plugins.epaerCruz.cor = c.eixo;
    grafico.options.plugins.epaerRotulos.cor = c.textoSuave;
    grafico.options.plugins.epaerRotulos.fonte = this.fonte;
    grafico.options.plugins.epaerLimites.cor = c.textoEixo;
    grafico.options.plugins.epaerLimites.corTexto = c.textoSuave;

    // Legenda: traco na cor da serie + nome nas cores de texto (so com 2+ series;
    // com uma serie o titulo ja diz o que e)
    g.legenda.replaceChildren(
      ...(def.series.length > 1
        ? def.series.map((serie, i) => {
          const item = document.createElement("li");
          const traco = document.createElement("span");
          traco.className = "traco";
          traco.style.background = c.series[i];
          item.append(traco, serie.nome);
          return item;
        })
        : []),
    );
  }

  #aplicarJanela() {
    const janela = Number(this.el.janela.value) || 0;
    const min = janela > 0 ? Math.max(0, this.ultimoX - janela) : 0;
    // O fim do eixo e o ultimo pacote: sem isso o Chart.js arredonda para cima (0:55 -> 1:00)
    // e sobra um espaco vazio a direita da linha.
    const max = this.ultimoX > min ? this.ultimoX : undefined;
    for (const g of this.graficos) {
      g.grafico.options.scales.x.min = min;
      g.grafico.options.scales.x.max = max;
    }
  }

  #redesenhar() {
    const temPontos = this.indice > 0;
    for (const g of this.graficos) {
      let aviso = "";
      if (!this.voo) {
        aviso = "Selecione um voo";
      } else if (!temPontos) {
        aviso = "Aguardando dados";
      } else if (!g.temDados) {
        aviso = g.def.semDados ?? "Sem dados deste sensor no voo";
      }
      g.vazio.textContent = aviso;
      g.vazio.hidden = !aviso;
      g.grafico.update("none");
    }
  }

  #desenharTabela() {
    const corpo = this.el.tabela.querySelector("tbody");
    if (!corpo) {
      return;
    }
    const celula = (texto) => {
      const td = document.createElement("td");
      td.textContent = texto;
      return td;
    };
    const linhas = [...this.ultimos].reverse().map(({ x, p }) => {
      const tr = document.createElement("tr");
      tr.append(celula(`T+ ${formatarTempo(x)}`), celula(Number.isInteger(p.seq) ? `#${p.seq}` : "—"));
      for (const g of this.graficos) {
        for (const serie of g.def.series) {
          const y = serie.valor(p, this.ctx);
          tr.append(celula(Number.isFinite(y) ? num(y, g.def.casas) : "—"));
        }
      }
      return tr;
    });
    corpo.replaceChildren(...linhas);
  }

  static colunas() {
    const colunas = ["Tempo", "Pacote"];
    for (const def of GRAFICOS) {
      for (const serie of def.series) {
        colunas.push(`${serie.nome} (${def.unidade})`);
      }
    }
    return colunas;
  }
}
