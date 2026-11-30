// Parte 2: mapa com a trajetoria do voo (Leaflet, carregado como global `L` no index.html).
//
// - A trajetoria e desenhada em trechos coloridos pela altitude barometrica. As faixas sao
//   fixas (em metros), entao um ponto novo nunca obriga a redesenhar o que ja esta no mapa.
// - So entram pontos com a flag POSICAO (posicao aprovada pelo filtro do GPS).
// - Se o GPS ficar sem posicao por mais de LACUNA_MS, a linha e interrompida em vez de
//   ligar dois pontos distantes com uma reta que o aviao nao fez.
// - O icone do aviao aponta para a direcao do deslocamento (calculada pelas posicoes).
//   O rumo do GY-91 e magnetico (quase 20° de diferenca do norte do mapa no Parana), entao
//   so e usado enquanto o aviao ainda nao se moveu.

import { FLAGS, temFlag } from "./dados.js";

// Limites superiores de cada faixa de altitude, em metros (8 faixas, 8 cores)
export const FAIXAS_ALT = [5, 15, 30, 50, 75, 100, 150];
export const CORES_ALT = ["#2b83ba", "#3fa7c9", "#5cc9b4", "#9be07f", "#e6ef6b", "#fdbf56", "#f5793a", "#d7191c"];

const LACUNA_MS = 3000;         // sem posicao por mais que isso: interrompe a linha
const MOVIMENTO_MIN_M = 3;      // deslocamento minimo para recalcular a direcao do icone
const CENTRO_PADRAO = [-26.229174, -52.672226];  // Pato Branco, antes de chegar posicao
const CHAVE_CAMADA = "epaer.mapa.camada";        // camada escolhida (salva no navegador)

const SVG_AVIAO = `
<svg viewBox="0 0 32 32" width="32" height="32" aria-hidden="true">
  <path d="M16 2 L18 12 L29 18 L29 20.5 L18 17.5 L17.5 25 L21 27.5 L21 29.5 L16 28 L11 29.5 L11 27.5
           L14.5 25 L14 17.5 L3 20.5 L3 18 L14 12 Z"
        fill="#ffd23f" stroke="#1b1b1b" stroke-width="1.3" stroke-linejoin="round"/>
</svg>`;

// Estacao de solo: antena (quadrado escuro com ondas), diferente do aviao e da partida
const SVG_ESTACAO = `
<svg viewBox="0 0 28 28" width="28" height="28" aria-hidden="true">
  <rect x="1" y="1" width="26" height="26" rx="6" fill="#1b1b1b" stroke="#ffffff" stroke-width="2"/>
  <path d="M14 13 L10 23 M14 13 L18 23 M11.5 19 L16.5 19" stroke="#ffffff" stroke-width="1.8"
        stroke-linecap="round" fill="none"/>
  <circle cx="14" cy="11" r="1.8" fill="#ffd23f"/>
  <path d="M10 8 A5.5 5.5 0 0 1 18 8 M7.5 5.5 A9 9 0 0 1 20.5 5.5" stroke="#ffd23f" stroke-width="1.6"
        stroke-linecap="round" fill="none"/>
</svg>`;

function faixaDaAltitude(alt) {
  let i = 0;
  while (i < FAIXAS_ALT.length && alt >= FAIXAS_ALT[i]) {
    i += 1;
  }
  return i;
}

// Distancia (m) e direcao (graus a partir do norte, sentido horario) entre dois pontos
// proximos. Aproximacao plana: o erro e desprezivel para os poucos km de um voo.
function deslocamento(de, para) {
  const norte = (para.lat - de.lat) * 111_320;
  const leste = (para.lon - de.lon) * 111_320 * Math.cos((de.lat * Math.PI) / 180);
  return {
    metros: Math.hypot(norte, leste),
    graus: ((Math.atan2(leste, norte) * 180) / Math.PI + 360) % 360,
  };
}

function lerPreferencia(chave) {
  try {
    return localStorage.getItem(chave);
  } catch {
    return null; // navegacao privada ou armazenamento bloqueado
  }
}

function salvarPreferencia(chave, valor) {
  try {
    localStorage.setItem(chave, valor);
  } catch {
    // sem armazenamento: so nao lembra a escolha
  }
}

export class MapaVoo {
  // elementos: { mapa, aviso, legenda, seguir (checkbox), vooInteiro (botao) }
  constructor(elementos) {
    this.el = elementos;
    this.ok = typeof L !== "undefined";
    if (!this.ok) {
      this.#aviso("Não foi possível carregar o mapa (biblioteca Leaflet). Confira a conexão com a internet.");
      return;
    }

    this.mapa = L.map(elementos.mapa, { preferCanvas: true }).setView(CENTRO_PADRAO, 15);

    const camadas = {
      "Satélite": L.tileLayer(
        "https://server.arcgisonline.com/ArcGIS/rest/services/World_Imagery/MapServer/tile/{z}/{y}/{x}",
        {
          maxZoom: 19,
          attribution: "Imagens &copy; Esri, Maxar, Earthstar Geographics",
        },
      ),
      "Mapa": L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", {
        maxZoom: 19,
        attribution: '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>',
      }),
    };
    const escolhida = camadas[lerPreferencia(CHAVE_CAMADA)] ?? camadas["Satélite"];
    escolhida.addTo(this.mapa);
    L.control.layers(camadas, null, { position: "topright" }).addTo(this.mapa);
    L.control.scale({ imperial: false }).addTo(this.mapa);
    this.mapa.on("baselayerchange", (e) => salvarPreferencia(CHAVE_CAMADA, e.name));

    this.camada = L.layerGroup().addTo(this.mapa);

    // O Leaflet so mede a caixa do mapa ao ser criado. Se ela mudar de tamanho depois
    // (aba aberta em segundo plano, janela redimensionada, celular girado), os blocos
    // ficam cortados e o enquadramento erra. Remede sempre que a caixa mudar.
    if (typeof ResizeObserver !== "undefined") {
      new ResizeObserver(() => this.mapa.invalidateSize({ pan: false })).observe(elementos.mapa);
    }

    // Arrastar o mapa desliga o "seguir", senao ele voltaria para o aviao no proximo pacote
    this.mapa.on("dragstart", () => {
      elementos.seguir.checked = false;
    });
    elementos.seguir.addEventListener("change", () => {
      if (elementos.seguir.checked && this.ultimo) {
        this.mapa.panTo([this.ultimo.lat, this.ultimo.lon]);
      }
    });
    elementos.vooInteiro.addEventListener("click", () => {
      elementos.seguir.checked = false;
      this.#enquadrarVoo();
    });

    // A estacao fica numa camada propria: nao some ao trocar de voo
    this.camadaEstacao = L.layerGroup().addTo(this.mapa);
    this.marcando = null;

    this.#montarLegenda();
    this.#reiniciar(null);
  }

  // estacao = {lat, lon} ou null (sem marcador)
  definirEstacao(estacao) {
    if (!this.ok) {
      return;
    }
    this.camadaEstacao.clearLayers();
    if (estacao) {
      L.marker([estacao.lat, estacao.lon], {
        icon: L.divIcon({ className: "icone-estacao", html: SVG_ESTACAO, iconSize: [28, 28], iconAnchor: [14, 14] }),
        keyboard: false,
        zIndexOffset: 500,
      })
        .bindTooltip("Estação de solo (receptor)")
        .addTo(this.camadaEstacao);
    }
  }

  // Proximo clique no mapa define a estacao. Esc (ou chamar de novo) cancela.
  iniciarMarcacao(aoMarcar) {
    if (!this.ok) {
      return;
    }
    this.#cancelarMarcacao();
    const container = this.mapa.getContainer();
    container.classList.add("marcando");
    this.#aviso("Clique no mapa onde está a estação de solo. Esc cancela.");

    const aoClicar = (e) => {
      this.#cancelarMarcacao();
      aoMarcar({ lat: e.latlng.lat, lon: e.latlng.lng });
    };
    const aoTeclar = (e) => {
      if (e.key === "Escape") {
        this.#cancelarMarcacao();
      }
    };
    this.mapa.once("click", aoClicar);
    document.addEventListener("keydown", aoTeclar);
    this.marcando = { aoClicar, aoTeclar };
    container.scrollIntoView({ behavior: "smooth", block: "center" });
  }

  #cancelarMarcacao() {
    if (!this.marcando) {
      return;
    }
    this.mapa.off("click", this.marcando.aoClicar);
    document.removeEventListener("keydown", this.marcando.aoTeclar);
    this.mapa.getContainer().classList.remove("marcando");
    this.marcando = null;
    this.#aviso(this.voo?.pontos.length && !this.ultimo ? "Ainda sem posição de GPS neste voo." : "");
  }

  // Chamado a cada consulta: desenha so os pontos que ainda nao estao no mapa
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
    let moveu = false;
    for (const ponto of novos) {
      moveu = this.#adicionar(ponto) || moveu;
    }

    if (this.marcando) {
      // nao apaga a instrucao "clique no mapa..." enquanto o usuario marca a estacao
    } else if (!this.ultimo) {
      this.#aviso(voo.pontos.length ? "Ainda sem posição de GPS neste voo." : "");
      return;
    } else {
      this.#aviso("");
    }
    if (!this.ultimo) {
      return;
    }

    if (moveu) {
      this.#atualizarAviao();
      if (this.precisaEnquadrar) {
        // primeira vez que o voo aparece: mostra a trajetoria inteira
        this.precisaEnquadrar = false;
        this.#enquadrarVoo();
      } else if (this.el.seguir.checked) {
        this.mapa.panTo([this.ultimo.lat, this.ultimo.lon], { animate: true, duration: 0.5 });
      }
    }
  }

  #reiniciar(voo) {
    this.voo = voo;
    this.indice = 0;
    this.camada.clearLayers();
    this.trecho = null;        // polyline sendo estendida
    this.faixaTrecho = null;
    this.ultimo = null;        // ultimo ponto com posicao
    this.referencia = null;    // ponto de onde a direcao atual foi calculada
    this.direcao = null;       // graus, para o icone do aviao
    this.anguloTela = null;    // angulo acumulado aplicado no icone (ver #atualizarAviao)
    this.limites = L.latLngBounds([]);
    this.partida = null;
    this.aviao = null;
    this.precisaEnquadrar = true;
    this.#aviso("");
  }

  // Devolve true se o ponto tinha posicao e entrou no mapa
  #adicionar(p) {
    if (!temFlag(p, FLAGS.POSICAO) || !Number.isFinite(p.lat) || !Number.isFinite(p.lon)) {
      return false;
    }
    const posicao = [p.lat, p.lon];
    const alt = temFlag(p, FLAGS.ALT_BAR) ? p.alt_bar : 0;
    const faixa = faixaDaAltitude(alt);
    const anterior = this.ultimo;
    const lacuna = anterior !== null && p.ts - anterior.ts > LACUNA_MS;

    if (!this.trecho || lacuna || faixa !== this.faixaTrecho) {
      // Trecho novo comeca no ponto anterior (sem lacuna) para a linha nao ficar com buraco
      const inicio = anterior && !lacuna ? [[anterior.lat, anterior.lon], posicao] : [posicao];
      this.trecho = L.polyline(inicio, {
        color: CORES_ALT[faixa],
        weight: 4,
        opacity: 0.95,
        interactive: false,
      }).addTo(this.camada);
      this.faixaTrecho = faixa;
    } else {
      this.trecho.addLatLng(posicao);
    }

    if (!this.partida) {
      this.partida = L.circleMarker(posicao, {
        radius: 7,
        color: "#ffffff",
        weight: 2,
        fillColor: "#1b1b1b",
        fillOpacity: 1,
      })
        .bindTooltip("Partida (primeira posição do voo)")
        .addTo(this.camada);
    }

    // Direcao do deslocamento: so recalcula depois de andar alguns metros (ruido do GPS)
    if (!this.referencia) {
      this.referencia = p;
    } else {
      const d = deslocamento(this.referencia, p);
      if (d.metros >= MOVIMENTO_MIN_M) {
        this.direcao = d.graus;
        this.referencia = p;
      }
    }
    if (this.direcao === null && temFlag(p, FLAGS.RUMO)) {
      this.direcao = p.rumo;
    }

    this.limites.extend(posicao);
    this.ultimo = p;
    return true;
  }

  #atualizarAviao() {
    const posicao = [this.ultimo.lat, this.ultimo.lon];
    if (!this.aviao) {
      this.aviao = L.marker(posicao, {
        icon: L.divIcon({
          className: "icone-aviao",
          html: `<div class="aviao">${SVG_AVIAO}</div>`,
          iconSize: [32, 32],
          iconAnchor: [16, 16],
        }),
        keyboard: false,
        zIndexOffset: 1000,
      })
        .bindTooltip("Posição atual")
        .addTo(this.camada);
    } else {
      this.aviao.setLatLng(posicao);
    }
    // Gira pelo menor caminho: de 350° para 10° sao +20°, nao -340° (a animacao do CSS
    // daria quase uma volta inteira). Por isso o angulo na tela e acumulado.
    const alvo = this.direcao ?? 0;
    if (this.anguloTela === null) {
      this.anguloTela = alvo;
    } else {
      const atual = ((this.anguloTela % 360) + 360) % 360;
      this.anguloTela += ((alvo - atual + 540) % 360) - 180;
    }
    const desenho = this.aviao.getElement()?.querySelector(".aviao");
    if (desenho) {
      desenho.style.transform = `rotate(${this.anguloTela}deg)`;
    }
  }

  #enquadrarVoo() {
    if (!this.limites.isValid()) {
      return;
    }
    this.mapa.fitBounds(this.limites, { padding: [40, 40], maxZoom: 17 });
  }

  #montarLegenda() {
    const itens = CORES_ALT.map((cor, i) => {
      const de = i === 0 ? null : FAIXAS_ALT[i - 1];
      const ate = FAIXAS_ALT[i] ?? null;
      let texto;
      if (de === null) {
        texto = `< ${ate} m`;
      } else if (ate === null) {
        texto = `≥ ${de} m`;
      } else {
        texto = `${de}–${ate} m`;
      }
      const item = document.createElement("li");
      const amostra = document.createElement("span");
      amostra.className = "amostra";
      amostra.style.background = cor;
      item.append(amostra, texto);
      return item;
    });
    const titulo = document.createElement("span");
    titulo.className = "legenda-titulo";
    titulo.textContent = "Altitude (barométrica):";
    const lista = document.createElement("ul");
    lista.append(...itens);
    this.el.legenda.replaceChildren(titulo, lista);
  }

  #aviso(texto) {
    this.el.aviso.textContent = texto;
    this.el.aviso.hidden = !texto;
  }
}
