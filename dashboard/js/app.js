// Liga a camada de dados (dados.js) aos elementos da pagina.

import { AO_VIVO_S, LISTA_VOOS_MS, PARADO_S } from "./config.js";
import { aceleracao, altSolo, FLAGS, listarVoos, Monitor, relogio, temFlag } from "./dados.js";
import { Replay } from "./replay.js";
import { baixarCsv } from "./exportar.js";
import { MapaVoo } from "./mapa.js";
import { InstrumentosAtitude } from "./atitude.js";
import { GraficosVoo } from "./graficos.js";
import { PainelEnlace } from "./enlace.js";

const CHAVE_ESTACAO = "epaer.estacao";

const $ = (id) => document.getElementById(id);

const selVoo = $("sel-voo");
const chkSeguir = $("chk-seguir");

let erroApi = null; // mensagem do ultimo erro de consulta (null = tudo certo)

// ---------------------------------------------------------------------------
// Formatacao
// ---------------------------------------------------------------------------

function num(valor, casas = 1) {
  if (!Number.isFinite(valor)) {
    return "—";
  }
  // Arredonda antes de formatar para nao mostrar "-0,0" (ruido negativo perto de zero)
  const fator = 10 ** casas;
  const arredondado = Math.round(valor * fator) / fator || 0;
  return arredondado.toLocaleString("pt-BR", { minimumFractionDigits: casas, maximumFractionDigits: casas });
}

function comSinal(valor, casas = 1) {
  if (!Number.isFinite(valor)) {
    return "—";
  }
  const texto = num(Math.abs(valor), casas);
  return Math.abs(valor) < 0.5 * 10 ** -casas ? texto : `${valor < 0 ? "−" : "+"}${texto}`;
}

function hora(ts) {
  return new Date(ts).toLocaleTimeString("pt-BR");
}

function dataHora(ts) {
  return new Date(ts).toLocaleString("pt-BR", { day: "2-digit", month: "2-digit", hour: "2-digit", minute: "2-digit" });
}

// Tempo curto para caber no cartao: "12 s", "4 min", "2 h"
function idadeCurta(segundos) {
  if (segundos < 60) {
    return `${Math.floor(segundos)} s`;
  }
  if (segundos < 3600) {
    return `${Math.floor(segundos / 60)} min`;
  }
  return `${Math.floor(segundos / 3600)} h`;
}

function texto(id, valor) {
  $(id).textContent = valor;
}

// ---------------------------------------------------------------------------
// Cartoes com os valores do ultimo pacote
// ---------------------------------------------------------------------------

function renderizarCartoes(voo) {
  const p = voo?.ultimo;
  if (!p) {
    for (const id of ["v-alt", "v-vel", "v-roll", "v-pitch", "v-rumo", "v-sats", "v-carga", "v-rssi",
      "d-vel", "d-atitude", "d-gps", "d-sinal", "d-pacotes", "d-ultimo"]) {
      texto(id, "—");
    }
    texto("d-alt", "0 = onde o transmissor ligou");
    texto("d-carga", "Parado e nivelado ≈ 1 g");
    texto("v-recebidos", voo ? "0" : "—");
    return;
  }

  const posicao = temFlag(p, FLAGS.POSICAO);
  const gpsVivo = temFlag(p, FLAGS.GPS_VIVO);

  const alt = altSolo(p);
  texto("v-alt", alt !== null ? num(alt, 1) : "—");
  texto("d-alt", voo.altMax !== null ? `Máx. no voo: ${num(voo.altMax, 1)} m` : "Sem dado de altura");

  const temVel = temFlag(p, FLAGS.VEL);
  texto("v-vel", temVel ? num(p.vel, 1) : "—");
  texto("d-vel", temVel ? `${num(p.vel * 3.6, 0)} km/h sobre o solo` : "Sem dado de velocidade");

  const temImu = temFlag(p, FLAGS.IMU);
  texto("v-roll", temImu ? `${comSinal(p.roll, 0)}°` : "—");
  texto("v-pitch", temImu ? `${comSinal(p.pitch, 0)}°` : "—");
  texto("v-rumo", temFlag(p, FLAGS.RUMO) ? `${num(p.rumo, 0)}°` : "—");
  texto("d-atitude", temImu ? "Roll +: asa direita desce\nPitch +: nariz desce" : "GY-91 sem dados");

  texto("v-sats", gpsVivo ? String(p.sats) : "—");
  if (posicao) {
    texto("d-gps", `${p.lat.toFixed(6)}, ${p.lon.toFixed(6)}`);
  } else {
    texto("d-gps", gpsVivo ? "Sem posição aprovada" : "GPS sem dados");
  }

  // Carga em g = modulo da aceleracao (parado ~1 g; curvas e manobras aumentam)
  const acc = aceleracao(p);
  texto("v-carga", acc ? num(acc.carga, 2) : "—");
  texto("d-carga", acc
    ? `X ${comSinal(acc.ax, 2)} · Y ${comSinal(acc.ay, 2)} · Z ${comSinal(acc.az, 2)} g`
      + `\nMáx. no voo: ${num(voo.cargaMax, 2)} g`
    : "Sem dado de aceleração");

  texto("v-rssi", Number.isFinite(p.rssi) ? String(p.rssi) : "—");
  texto("d-sinal", Number.isFinite(p.snr) ? `SNR ${num(p.snr, 1)} dB` : "—");

  texto("v-recebidos", voo.recebidos.toLocaleString("pt-BR"));
  let pacotes = `${voo.perdidos.toLocaleString("pt-BR")} perdidos (${num(voo.perdaPct, 1)}%)`;
  if (voo.reinicios) {
    pacotes += ` · TX reiniciou ${voo.reinicios}×`;
  }
  const taxa = voo.taxa;
  if (taxa !== null) {
    pacotes += `\n${num(taxa, 1)} pacotes/s (últimos 10 s)`;
  }
  texto("d-pacotes", pacotes);

  // p.data vem como "DD/MM/AAAA HH:MM:SS"; no cartao basta "DD/MM HH:MM:SS"
  const seq = Number.isInteger(p.seq) ? `Pacote #${p.seq}` : "Pacote sem contador";
  const comHoraGps = typeof p.data === "string" && p.data.length >= 19 && !p.data.startsWith("00/");
  const quando = comHoraGps ? `GPS: ${p.data.slice(0, 5)} ${p.data.slice(11)}` : `Recebido: ${hora(p.ts)}`;
  // Tempo de voo: do primeiro pacote do voo ate este ("2:25", ou "1:02:05" acima de 1 h)
  const duracao = Math.max(0, Math.floor((p.ts - voo.pontos[0].ts) / 1000));
  const h = Math.floor(duracao / 3600);
  const m = Math.floor((duracao % 3600) / 60);
  const s = String(duracao % 60).padStart(2, "0");
  const tempoVoo = h ? `${h}:${String(m).padStart(2, "0")}:${s}` : `${m}:${s}`;
  texto("d-ultimo", `${seq} · ${quando}\nTempo de voo: ${tempoVoo}`);
}

// ---------------------------------------------------------------------------
// Estado da conexao (atualizado a cada 0,5 s, mesmo sem pacote novo)
// ---------------------------------------------------------------------------

function renderizarEstado() {
  const caixa = $("estado");
  const ultimoAoVivo = monitor.voo?.ultimo;
  let classe;
  let mensagem;
  let idade = "—";
  let unidadeIdade = "";

  // No replay, o "ultimo pacote" e o da visao reproduzida, e o relogio e o do replay
  const emReplay = replay.ativo;
  const ultimo = emReplay ? replay.visao?.ultimo : ultimoAoVivo;

  if (ultimo) {
    const segundos = Math.max(0, (relogio.agora() - ultimo.ts) / 1000);
    if (segundos < 1) {
      idade = "agora";
    } else {
      idade = idadeCurta(segundos);
      unidadeIdade = "atrás";
    }
    if (emReplay) {
      classe = "replay";
      mensagem = replay.rotulo;
    } else if (erroApi) {
      classe = "erro";
      mensagem = `Sem conexão com a API: ${erroApi}`;
    } else if (segundos < AO_VIVO_S) {
      classe = "vivo";
      mensagem = "Ao vivo";
    } else if (segundos < PARADO_S) {
      classe = "atrasado";
      mensagem = `Sem dados novos há ${Math.floor(segundos)} s`;
    } else {
      classe = "parado";
      mensagem = `Sem dados desde ${hora(ultimo.ts)}`;
    }
  } else if (erroApi) {
    classe = "erro";
    mensagem = `Sem conexão com a API: ${erroApi}`;
  } else if (monitor.voo) {
    classe = "carregando";
    mensagem = "Aguardando dados…";
  } else {
    classe = "carregando";
    mensagem = "Nenhum voo selecionado";
  }

  caixa.className = `estado estado--${classe}`;
  texto("estado-texto", mensagem);
  texto("v-idade", idade);
  texto("u-idade", unidadeIdade);
}

// ---------------------------------------------------------------------------
// Lista de voos
// ---------------------------------------------------------------------------

function mostrarAviso(mensagem) {
  const aviso = $("aviso");
  aviso.textContent = mensagem;
  aviso.hidden = !mensagem;
}

function preencherSelect(voos, selecionado) {
  // Primeira opcao fixa: nenhum voo carregado ate o usuario escolher um
  const nenhum = document.createElement("option");
  nenhum.value = "";
  nenhum.disabled = true;
  nenhum.textContent = voos.length ? "Selecione um voo" : "Nenhum voo gravado";
  selVoo.replaceChildren(
    nenhum,
    ...voos.map((v) => {
      const opcao = document.createElement("option");
      opcao.value = v.voo;
      opcao.textContent = `${v.voo} · ${dataHora(v.fim)} · ${v.pontos.toLocaleString("pt-BR")} pontos`;
      return opcao;
    }),
  );
  selVoo.disabled = voos.length === 0;
  selVoo.value = selecionado ?? "";
}

function trocarVoo(id) {
  if (!id) {
    return;
  }
  erroApi = null;
  replay.sair({ avisar: false }); // o monitor ja vai redesenhar com o voo novo
  monitor.iniciar(id);
  renderizarEstado();
}

async function carregarVoos({ maisRecente }) {
  let voos;
  try {
    voos = await listarVoos();
  } catch (erro) {
    mostrarAviso(`Não foi possível carregar a lista de voos: ${erro.message}`);
    return;
  }

  if (voos.length === 0) {
    preencherSelect([], null);
    mostrarAviso("Nenhum voo gravado ainda. Ligue o receptor ou rode o simulador (uv run nuvem/simulador_voo.py).");
    return;
  }
  mostrarAviso("");

  // Sem "seguir o mais recente", nada e carregado sozinho: fica o voo que o usuario
  // escolheu, ou "Selecione um voo" se ele ainda nao escolheu nenhum.
  const atual = monitor.voo?.id ?? null;
  const alvo = maisRecente ? voos[0].voo : atual;
  preencherSelect(voos, alvo);
  if (alvo && alvo !== atual) {
    trocarVoo(alvo);
  }
}

// ---------------------------------------------------------------------------
// Inicio
// ---------------------------------------------------------------------------

// Um erro numa parte visual nao pode derrubar as outras nem parar as consultas
function protegido(nome, funcao) {
  try {
    return funcao();
  } catch (erro) {
    console.error(`Falha ao desenhar ${nome}:`, erro);
    return undefined;
  }
}

const mapa = protegido("o mapa", () => new MapaVoo({
  mapa: $("mapa"),
  aviso: $("mapa-aviso"),
  legenda: $("legenda-mapa"),
  seguir: $("chk-seguir-aviao"),
  vooInteiro: $("btn-voo-inteiro"),
})) ?? { atualizar() {} };

const atitude = protegido("os instrumentos", () => new InstrumentosAtitude({
  horizonte: $("horizonte"),
  bussola: $("bussola"),
  textoRoll: $("t-roll"),
  textoPitch: $("t-pitch"),
  textoRumo: $("t-rumo"),
})) ?? { atualizar() {} };

const graficos = protegido("os gráficos", () => new GraficosVoo({
  grade: $("graficos"),
  janela: $("sel-janela"),
  botaoTabela: $("btn-tabela"),
  tabela: $("tabela-dados"),
  aviso: $("graficos-aviso"),
})) ?? { atualizar() {} };

const enlace = protegido("o enlace", () => new PainelEnlace({
  qualidade: $("e-qualidade"),
  qualidadeDetalhe: $("e-qualidade-detalhe"),
  margem: $("e-margem"),
  margemDetalhe: $("e-margem-detalhe"),
  perda: $("e-perda"),
  perdaDetalhe: $("e-perda-detalhe"),
  distancia: $("e-distancia"),
  distanciaDetalhe: $("e-distancia-detalhe"),
  estacaoTexto: $("estacao-texto"),
  dispersao: $("e-dispersao"),
  dispersaoAviso: $("e-dispersao-aviso"),
  alcance: $("e-alcance"),
  legenda: $("e-legenda"),
})) ?? { atualizar() {}, definirEstacao() {} };

// ---------------------------------------------------------------------------
// Estacao de solo: marcada no mapa (salva neste navegador) ou ponto de partida
// ---------------------------------------------------------------------------

function lerEstacao() {
  try {
    const salva = JSON.parse(localStorage.getItem(CHAVE_ESTACAO));
    return Number.isFinite(salva?.lat) && Number.isFinite(salva?.lon) ? { lat: salva.lat, lon: salva.lon } : null;
  } catch {
    return null;
  }
}

function aplicarEstacao(estacao) {
  try {
    if (estacao) {
      localStorage.setItem(CHAVE_ESTACAO, JSON.stringify(estacao));
    } else {
      localStorage.removeItem(CHAVE_ESTACAO);
    }
  } catch {
    // sem armazenamento: vale so ate recarregar a pagina
  }
  $("btn-limpar-estacao").hidden = !estacao;
  protegido("a estação no mapa", () => mapa.definirEstacao?.(estacao));
  protegido("o enlace", () => enlace.definirEstacao(estacao));
}

$("btn-marcar-estacao").addEventListener("click", () => {
  mapa.iniciarMarcacao?.((estacao) => aplicarEstacao(estacao));
});
$("btn-limpar-estacao").addEventListener("click", () => aplicarEstacao(null));
aplicarEstacao(lerEstacao());

// Desenha um voo (o ao vivo ou a visao do replay) em todas as partes da pagina
function renderizarTudo(voo) {
  protegido("os cartões", () => renderizarCartoes(voo));
  protegido("o mapa", () => mapa.atualizar(voo));
  protegido("os instrumentos", () => atitude.atualizar(voo));
  protegido("os gráficos", () => graficos.atualizar(voo));
  protegido("o enlace", () => enlace.atualizar(voo));
}

// ---------------------------------------------------------------------------
// Replay e exportacao (parte 6)
// ---------------------------------------------------------------------------

const replay = new Replay(
  {
    barra: $("barra-replay"),
    botaoTocar: $("btn-replay-tocar"),
    velocidade: $("sel-replay-velocidade"),
    cursor: $("replay-cursor"),
    tempo: $("replay-tempo"),
    botaoSair: $("btn-replay-sair"),
  },
  {
    aoRenderizar(visao) {
      renderizarTudo(visao);
      renderizarEstado();
    },
    aoSair() {
      renderizarTudo(monitor.voo);
      renderizarEstado();
    },
  },
);

$("btn-replay").addEventListener("click", () => {
  if (replay.iniciar(monitor.voo)) {
    // rever um voo e escolher um voo: o "seguir o mais recente" nao pode trocar de voo no meio
    chkSeguir.checked = false;
  }
});

for (const botao of document.querySelectorAll("[data-csv]")) {
  botao.addEventListener("click", () => {
    if (monitor.voo?.pontos.length) {
      baixarCsv(monitor.voo, botao.dataset.csv); // sempre o voo inteiro, mesmo no replay
    }
    botao.closest("details")?.removeAttribute("open");
  });
}

function atualizarBotoesVoo(voo) {
  const pontos = voo?.pontos.length ?? 0;
  $("btn-replay").disabled = pontos < 2;
  $("btn-exportar").classList.toggle("desativado", pontos === 0);
  for (const botao of document.querySelectorAll("[data-csv]")) {
    botao.disabled = pontos === 0;
  }
}

const monitor = new Monitor({
  aoAtualizar(voo) {
    erroApi = null;
    atualizarBotoesVoo(voo);
    if (replay.ativo) {
      replay.atualizarCompleto(voo); // durante o replay, o ao vivo so atualiza a duracao
    } else {
      renderizarTudo(voo);
    }
    renderizarEstado();
  },
  aoErro(erro) {
    erroApi = erro.message;
    renderizarEstado();
  },
});

selVoo.addEventListener("change", () => {
  if (!selVoo.value) {
    return; // "Selecione um voo" nao e um voo
  }
  // Escolher um voo na mao desliga o "seguir", senao a pagina pularia de volta
  chkSeguir.checked = false;
  trocarVoo(selVoo.value);
});

chkSeguir.addEventListener("change", () => {
  if (chkSeguir.checked) {
    carregarVoos({ maisRecente: true });
  }
});

$("btn-atualizar").addEventListener("click", () => carregarVoos({ maisRecente: chkSeguir.checked }));

// Ao abrir: so a lista de voos. Nenhum voo e carregado ate o usuario escolher um
// (ou marcar "Seguir o voo mais recente").
renderizarTudo(null);
carregarVoos({ maisRecente: chkSeguir.checked });
setInterval(() => carregarVoos({ maisRecente: chkSeguir.checked }), LISTA_VOOS_MS);
setInterval(renderizarEstado, 500);
