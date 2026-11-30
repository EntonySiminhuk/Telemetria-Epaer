// Parte 6: exportar o voo inteiro em CSV.
//
// Dois formatos:
//   "excel":  separador ";" e virgula decimal -> abre direto no Excel em portugues
//   "padrao": separador "," e ponto decimal   -> Python (pandas.read_csv), R, Google Sheets
//
// Um campo sem dado (flag desligada) sai VAZIO, nao zero, para nao virar um zero falso na
// analise. A coluna `flags` vai junto para quem quiser conferir.

import { FLAGS, temFlag } from "./dados.js";

// [cabecalho, funcao que devolve o valor (numero, texto ou null), casas decimais]
const COLUNAS = [
  ["voo", (p) => p.voo, null],
  ["seq", (p) => p.seq, 0],
  ["recebido_utc", (p) => new Date(p.ts).toISOString(), null],
  ["t_s", (p, t0) => (p.ts - t0) / 1000, 1],
  ["data_gps", (p) => (temFlag(p, FLAGS.GPS_VIVO) && p.data && !p.data.startsWith("00/") ? p.data : null), null],
  ["lat", (p) => (temFlag(p, FLAGS.POSICAO) ? p.lat : null), 6],
  ["lon", (p) => (temFlag(p, FLAGS.POSICAO) ? p.lon : null), 6],
  ["alt_gps_m", (p) => (temFlag(p, FLAGS.POSICAO) ? p.alt : null), 1],
  ["sats", (p) => (temFlag(p, FLAGS.GPS_VIVO) ? p.sats : null), 0],
  ["alt_bar_m", (p) => (temFlag(p, FLAGS.ALT_BAR) ? p.alt_bar : null), 2],
  ["vel_ms", (p) => (temFlag(p, FLAGS.VEL) ? p.vel : null), 2],
  ["roll_graus", (p) => (temFlag(p, FLAGS.IMU) ? p.roll : null), 1],
  ["pitch_graus", (p) => (temFlag(p, FLAGS.IMU) ? p.pitch : null), 1],
  ["rumo_mag_graus", (p) => (temFlag(p, FLAGS.RUMO) ? p.rumo : null), 1],
  ["tensao_v", (p) => (temFlag(p, FLAGS.POTENCIA) ? p.tensao : null), 2],
  ["corrente_a", (p) => (temFlag(p, FLAGS.POTENCIA) ? p.corrente : null), 2],
  ["rssi_dbm", (p) => p.rssi, 0],
  ["snr_db", (p) => p.snr, 1],
  ["flags", (p) => p.flags, 0],
];

const FORMATOS = {
  excel: { separador: ";", decimal: "," },
  padrao: { separador: ",", decimal: "." },
};

function celula(valor, casas, formato) {
  if (valor === null || valor === undefined || (typeof valor === "number" && !Number.isFinite(valor))) {
    return "";
  }
  if (typeof valor === "number") {
    const texto = casas === null ? String(valor) : valor.toFixed(casas);
    return formato.decimal === "," ? texto.replace(".", ",") : texto;
  }
  // texto: aspas se tiver separador, aspas ou quebra de linha (padrao RFC 4180)
  const texto = String(valor);
  return /[";,\n\r]/.test(texto) ? `"${texto.replaceAll('"', '""')}"` : texto;
}

export function gerarCsv(voo, nomeFormato = "excel") {
  const formato = FORMATOS[nomeFormato] ?? FORMATOS.excel;
  const t0 = voo.pontos[0]?.ts ?? 0;
  const linhas = [COLUNAS.map(([nome]) => nome).join(formato.separador)];
  for (const p of voo.pontos) {
    linhas.push(COLUNAS.map(([, valor, casas]) => celula(valor(p, t0), casas, formato)).join(formato.separador));
  }
  // BOM: faz o Excel reconhecer o UTF-8 (acentos do id do voo)
  return `﻿${linhas.join("\r\n")}\r\n`;
}

export function nomeArquivo(voo, nomeFormato) {
  const seguro = String(voo.id).replace(/[^\w.-]+/g, "_").slice(0, 80) || "voo";
  return `telemetria_${seguro}${nomeFormato === "padrao" ? "" : "_excel"}.csv`;
}

export function baixarCsv(voo, nomeFormato = "excel") {
  const blob = new Blob([gerarCsv(voo, nomeFormato)], { type: "text/csv;charset=utf-8" });
  const url = URL.createObjectURL(blob);
  const link = document.createElement("a");
  link.href = url;
  link.download = nomeArquivo(voo, nomeFormato);
  document.body.append(link);
  link.click();
  link.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}
