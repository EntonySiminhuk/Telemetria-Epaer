// Parte 6: replay de um voo.
//
// O replay monta uma "visao" do voo (um DadosVoo so com os pacotes ate o instante
// reproduzido) e entrega essa visao para as mesmas partes da pagina que mostram o voo ao vivo
// (cartoes, mapa, instrumentos, graficos, enlace). Nenhuma delas precisa saber que e replay.
//
// - Andar para frente so acrescenta pacotes na visao (barato).
// - Voltar no tempo cria uma visao nova e as partes redesenham do zero. Por isso a barra de
//   tempo so salta quando e solta (evento "change"), nao a cada pixel arrastado.
// - Enquanto o replay esta ativo, `relogio.agora` vira o instante reproduzido.

import { DadosVoo, relogio } from "./dados.js";
import { formatarTempo } from "./graficos.js";

const TICK_MS = 100;
const RELOGIO_REAL = relogio.agora;

export class Replay {
  // el: { barra, botaoTocar, velocidade (select), cursor (input range), tempo, botaoSair }
  // aoRenderizar(visao): desenha a visao; aoSair(): volta para o voo ao vivo
  constructor(el, { aoRenderizar, aoSair }) {
    this.el = el;
    this.aoRenderizar = aoRenderizar;
    this.aoSair = aoSair;
    this.ativo = false;
    this.tocando = false;
    this.timer = null;

    el.botaoTocar.addEventListener("click", () => (this.tocando ? this.pausar() : this.tocar()));
    el.botaoSair.addEventListener("click", () => this.sair());
    // arrastando: so mostra o tempo; ao soltar: salta para la
    el.cursor.addEventListener("input", () => {
      this.arrastando = true;
      this.#mostrarTempo(Number(el.cursor.value));
    });
    el.cursor.addEventListener("change", () => {
      this.arrastando = false;
      this.#irPara(Number(el.cursor.value));
    });
    el.velocidade.addEventListener("change", () => this.#marcarTick());
  }

  get duracaoMs() {
    const pontos = this.completo?.pontos ?? [];
    return pontos.length ? pontos.at(-1).ts - this.t0 : 0;
  }

  // Texto para o indicador de estado do topo
  get rotulo() {
    const estado = this.tocando ? "Reproduzindo" : "Replay pausado";
    return `${estado} · T+ ${formatarTempo(this.posicaoMs / 1000)} de ${formatarTempo(this.duracaoMs / 1000)}`
      + ` · ${this.el.velocidade.value}×`;
  }

  // Comeca o replay do voo dado, do inicio. Devolve false se o voo for curto demais.
  iniciar(voo) {
    if (!voo || voo.pontos.length < 2) {
      return false;
    }
    this.completo = voo;
    this.t0 = voo.pontos[0].ts;
    this.ativo = true;
    this.visao = null;
    this.posicaoMs = 0;
    relogio.agora = () => this.t0 + this.posicaoMs;
    this.el.barra.hidden = false;
    this.#irPara(0);
    this.tocar();
    return true;
  }

  // O voo completo cresceu (voo ao vivo) ou foi trocado
  atualizarCompleto(voo) {
    if (!this.ativo) {
      return;
    }
    if (voo !== this.completo) {
      this.sair();
      return;
    }
    this.el.cursor.max = String(this.duracaoMs);
    if (!this.arrastando) {
      this.#mostrarTempo(this.posicaoMs);
    }
  }

  tocar() {
    if (!this.ativo) {
      return;
    }
    if (this.posicaoMs >= this.duracaoMs) {
      this.#irPara(0); // no fim: recomeca
    }
    this.tocando = true;
    this.el.botaoTocar.textContent = "Pausar";
    this.el.botaoTocar.setAttribute("aria-pressed", "true");
    clearInterval(this.timer);
    this.#marcarTick();
    this.timer = setInterval(() => this.#tick(), TICK_MS);
  }

  pausar() {
    this.tocando = false;
    clearInterval(this.timer);
    this.timer = null;
    this.el.botaoTocar.textContent = "Reproduzir";
    this.el.botaoTocar.setAttribute("aria-pressed", "false");
  }

  // Sai do replay e volta ao voo ao vivo. `avisar = false` quando quem chama ja vai redesenhar.
  sair({ avisar = true } = {}) {
    if (!this.ativo) {
      return;
    }
    this.pausar();
    this.ativo = false;
    this.visao = null;
    this.completo = null;
    relogio.agora = RELOGIO_REAL;
    this.el.barra.hidden = true;
    if (avisar) {
      this.aoSair();
    }
  }

  #marcarTick() {
    this.ultimoTick = performance.now();
  }

  #tick() {
    const agora = performance.now();
    const passou = (agora - this.ultimoTick) * Number(this.el.velocidade.value);
    this.ultimoTick = agora;
    const destino = this.posicaoMs + passou;
    if (destino >= this.duracaoMs) {
      this.#irPara(this.duracaoMs);
      this.pausar(); // chegou ao fim: fica parado no ultimo pacote
      this.#mostrarTempo(this.posicaoMs);
      return;
    }
    this.#irPara(destino);
  }

  #irPara(ms) {
    const alvo = Math.max(0, Math.min(ms, this.duracaoMs));
    const pontos = this.completo.pontos;
    if (!this.visao || alvo < this.posicaoMs) {
      // voltar no tempo (ou comecar): visao nova, as partes redesenham do zero
      this.visao = new DadosVoo(this.completo.id);
      this.indice = 0;
    }
    const novos = [];
    while (this.indice < pontos.length && pontos[this.indice].ts - this.t0 <= alvo) {
      novos.push(pontos[this.indice]);
      this.indice += 1;
    }
    this.visao.adicionar(novos);
    this.posicaoMs = alvo;
    this.#mostrarTempo(alvo);
    this.aoRenderizar(this.visao);
  }

  #mostrarTempo(ms) {
    const cursor = this.el.cursor;
    cursor.max = String(this.duracaoMs);
    if (!this.arrastando) {
      cursor.value = String(ms);
    }
    const texto = `T+ ${formatarTempo(ms / 1000)} / ${formatarTempo(this.duracaoMs / 1000)}`;
    this.el.tempo.textContent = texto;
    cursor.setAttribute("aria-valuetext", texto);
  }
}
