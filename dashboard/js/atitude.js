// Parte 3: instrumentos de atitude desenhados em SVG (sem biblioteca).
//
// Convencoes do GY-91 (README do receptor):
//   roll  positivo = asa direita desce (curva para a direita)
//   pitch positivo = nariz desce   (ATENCAO: o contrario do habitual na aviacao)
//   rumo  em graus magneticos, 0 = norte magnetico
//
// Horizonte artificial: o simbolo do aviao fica parado e o horizonte se move.
//   - Curva a direita: a imagem do mundo gira no sentido anti-horario -> rotate(-roll).
//   - Nariz para baixo: o horizonte sobe na tela -> translate(0, -pitch * PX_POR_GRAU)
//     (no SVG o eixo y cresce para baixo, entao "subir" e y negativo).
// Bussola: o cartao gira para o rumo atual ficar no topo -> rotate(-rumo).

import { FLAGS, temFlag } from "./dados.js";

const PX_POR_GRAU = 2.2;          // escala de pitch: +-40° visiveis no circulo de raio 88
const MARCAS_ROLL = [-60, -45, -30, -20, -10, 0, 10, 20, 30, 45, 60];
const PONTOS_CARDEAIS = ["N", "NE", "L", "SE", "S", "SO", "O", "NO"];

// O atributo `hidden` so vale para HTML; em elementos SVG e preciso usar o estilo
function mostrar(elemento, visivel) {
  elemento.style.display = visivel ? "" : "none";
}

// ---------------------------------------------------------------------------
// Desenho (feito uma vez; depois so mudam os transforms)
// ---------------------------------------------------------------------------

function ponto(angulo, raio) {
  const rad = (angulo * Math.PI) / 180;
  return [Math.sin(rad) * raio, -Math.cos(rad) * raio];
}

function svgHorizonte(id) {
  const escada = [];
  for (let graus = -80; graus <= 80; graus += 5) {
    if (graus === 0) {
      continue;
    }
    const y = -graus * PX_POR_GRAU; // linhas de nariz para cima ficam acima do horizonte
    const metade = graus % 10 === 0 ? 22 : 10;
    escada.push(`<line x1="${-metade}" y1="${y}" x2="${metade}" y2="${y}" />`);
    if (graus % 10 === 0) {
      const rotulo = Math.abs(graus);
      escada.push(`<text x="${metade + 4}" y="${y + 3}" text-anchor="start">${rotulo}</text>`);
      escada.push(`<text x="${-metade - 4}" y="${y + 3}" text-anchor="end">${rotulo}</text>`);
    }
  }

  const marcas = MARCAS_ROLL.map((graus) => {
    const longa = graus % 30 === 0;
    const [x1, y1] = ponto(graus, 88);
    const [x2, y2] = ponto(graus, longa ? 76 : 81);
    return `<line x1="${x1.toFixed(1)}" y1="${y1.toFixed(1)}" x2="${x2.toFixed(1)}" y2="${y2.toFixed(1)}" />`;
  }).join("");

  return `
<svg viewBox="-100 -100 200 200" role="img" aria-label="Horizonte artificial">
  <defs><clipPath id="${id}-recorte"><circle r="88" /></clipPath></defs>
  <circle r="98" class="moldura" />
  <g clip-path="url(#${id}-recorte)">
    <g class="h-rolagem">
      <g class="h-arfagem">
        <rect x="-400" y="-1000" width="800" height="1000" class="ceu" />
        <rect x="-400" y="0" width="800" height="1000" class="terra" />
        <line x1="-400" y1="0" x2="400" y2="0" class="linha-horizonte" />
        <g class="escada">${escada.join("")}</g>
      </g>
      <path d="M0,-75 L-6,-64 L6,-64 Z" class="ponteiro-roll" />
    </g>
  </g>
  <g class="marcas-roll">${marcas}</g>
  <path d="M0,-88 L-6,-97 L6,-97 Z" class="indice" />
  <path d="M-52,0 L-20,0 L-11,9 L0,0 L11,9 L20,0 L52,0" class="simbolo-aviao" />
  <circle r="2.5" class="simbolo-centro" />
  <g class="sem-dados">
    <circle r="88" />
    <text y="4" text-anchor="middle">Sem dados do GY-91</text>
  </g>
</svg>`;
}

function svgBussola() {
  const partes = [];
  for (let graus = 0; graus < 360; graus += 5) {
    const tamanho = graus % 30 === 0 ? 12 : graus % 10 === 0 ? 8 : 4;
    const [x1, y1] = ponto(graus, 86);
    const [x2, y2] = ponto(graus, 86 - tamanho);
    partes.push(`<line x1="${x1.toFixed(1)}" y1="${y1.toFixed(1)}" x2="${x2.toFixed(1)}" y2="${y2.toFixed(1)}" />`);
  }
  for (let graus = 0; graus < 360; graus += 30) {
    const cardeal = graus % 90 === 0 ? PONTOS_CARDEAIS[graus / 45] : null;
    const rotulo = cardeal ?? String(graus);
    const classe = cardeal ? "cardeal" : "numero";
    partes.push(
      `<text transform="rotate(${graus}) translate(0 -58)" text-anchor="middle" dominant-baseline="middle" class="${classe}">${rotulo}</text>`,
    );
  }

  return `
<svg viewBox="-100 -100 200 200" role="img" aria-label="Bússola">
  <circle r="98" class="moldura" />
  <circle r="88" class="mostrador" />
  <g class="b-cartao">${partes.join("")}</g>
  <path d="M0,-74 L-7,-92 L7,-92 Z" class="indice" />
  <path d="M0,-24 L3,-8 L18,2 L18,6 L3,2 L2.5,14 L7,18 L7,20 L0,18 L-7,20 L-7,18 L-2.5,14 L-3,2 L-18,6 L-18,2 L-3,-8 Z"
        class="simbolo-aviao-bussola" />
  <g class="sem-dados">
    <circle r="88" />
    <text y="4" text-anchor="middle">Sem magnetômetro</text>
  </g>
</svg>`;
}

// ---------------------------------------------------------------------------
// Textos
// ---------------------------------------------------------------------------

function inteiro(valor) {
  return Math.round(Math.abs(valor));
}

export function descreverRoll(roll) {
  if (Math.abs(roll) < 1) {
    return "Asas niveladas";
  }
  return `Inclinado ${inteiro(roll)}° à ${roll > 0 ? "direita" : "esquerda"}`;
}

export function descreverPitch(pitch) {
  if (Math.abs(pitch) < 1) {
    return "Nariz nivelado";
  }
  // pitch positivo = nariz desce
  return `Nariz ${inteiro(pitch)}° ${pitch > 0 ? "abaixo" : "acima"} do horizonte`;
}

export function pontoCardeal(rumo) {
  return PONTOS_CARDEAIS[Math.round((((rumo % 360) + 360) % 360) / 45) % 8];
}

// Angulo acumulado para a animacao girar sempre pelo menor caminho (350° -> 10° = +20°)
function acumular(anterior, alvo) {
  if (anterior === null) {
    return alvo;
  }
  const atual = ((anterior % 360) + 360) % 360;
  return anterior + ((((alvo - atual) % 360) + 540) % 360) - 180;
}

// ---------------------------------------------------------------------------

export class InstrumentosAtitude {
  // elementos: { horizonte, bussola, textoRoll, textoPitch, textoRumo }
  constructor(elementos) {
    this.el = elementos;
    elementos.horizonte.innerHTML = svgHorizonte("horizonte");
    elementos.bussola.innerHTML = svgBussola();

    const h = elementos.horizonte;
    const b = elementos.bussola;
    this.rolagem = h.querySelector(".h-rolagem");
    this.arfagem = h.querySelector(".h-arfagem");
    this.semImu = h.querySelector(".sem-dados");
    this.cartao = b.querySelector(".b-cartao");
    this.semRumo = b.querySelector(".sem-dados");
    this.textoSemImu = this.semImu.querySelector("text");
    this.textoSemRumo = this.semRumo.querySelector("text");

    this.anguloRoll = null;
    this.anguloCartao = null;
    this.atualizar(null);
  }

  atualizar(voo) {
    const p = voo?.ultimo ?? null;
    // Sem voo escolhido o aviso nao pode sugerir defeito no sensor
    this.textoSemImu.textContent = voo ? "Sem dados do GY-91" : "Nenhum voo";
    this.textoSemRumo.textContent = voo ? "Sem magnetômetro" : "Nenhum voo";

    const temImu = p !== null && temFlag(p, FLAGS.IMU) && Number.isFinite(p.roll) && Number.isFinite(p.pitch);
    mostrar(this.semImu, !temImu);
    if (temImu) {
      this.anguloRoll = acumular(this.anguloRoll, -p.roll);
      this.rolagem.style.transform = `rotate(${this.anguloRoll}deg)`;
      // limita o deslocamento: com |pitch| > 80 a escada acabaria
      const pitch = Math.max(-80, Math.min(80, p.pitch));
      this.arfagem.style.transform = `translate(0px, ${-pitch * PX_POR_GRAU}px)`;
      this.el.textoRoll.textContent = descreverRoll(p.roll);
      this.el.textoPitch.textContent = descreverPitch(p.pitch);
    } else {
      this.el.textoRoll.textContent = "—";
      this.el.textoPitch.textContent = p ? "GY-91 sem dados" : voo ? "Aguardando dados" : "Selecione um voo";
    }

    const temRumo = p !== null && temFlag(p, FLAGS.RUMO) && Number.isFinite(p.rumo);
    mostrar(this.semRumo, !temRumo);
    if (temRumo) {
      this.anguloCartao = acumular(this.anguloCartao, -p.rumo);
      this.cartao.style.transform = `rotate(${this.anguloCartao}deg)`;
      this.el.textoRumo.textContent = `${Math.round(p.rumo) % 360}° · ${pontoCardeal(p.rumo)}`;
    } else {
      this.el.textoRumo.textContent = "—";
    }
  }
}
