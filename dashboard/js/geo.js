// Calculos geograficos usados pelo enlace (distancia e direcao ate a estacao de solo).

const RAIO_TERRA_M = 6_371_000;
const CARDEAIS = ["N", "NE", "L", "SE", "S", "SO", "O", "NO"];

const rad = (graus) => (graus * Math.PI) / 180;

// Distancia em metros entre dois pontos {lat, lon} (formula de haversine)
export function distanciaM(a, b) {
  const dLat = rad(b.lat - a.lat);
  const dLon = rad(b.lon - a.lon);
  const h = Math.sin(dLat / 2) ** 2 + Math.cos(rad(a.lat)) * Math.cos(rad(b.lat)) * Math.sin(dLon / 2) ** 2;
  return 2 * RAIO_TERRA_M * Math.asin(Math.min(1, Math.sqrt(h)));
}

// Direcao de `de` para `para`, em graus a partir do norte geografico (sentido horario)
export function direcaoGraus(de, para) {
  const y = Math.sin(rad(para.lon - de.lon)) * Math.cos(rad(para.lat));
  const x = Math.cos(rad(de.lat)) * Math.sin(rad(para.lat))
    - Math.sin(rad(de.lat)) * Math.cos(rad(para.lat)) * Math.cos(rad(para.lon - de.lon));
  return ((Math.atan2(y, x) * 180) / Math.PI + 360) % 360;
}

export function cardeal(graus) {
  return CARDEAIS[Math.round((((graus % 360) + 360) % 360) / 45) % 8];
}

// "850 m" ou "1,24 km"
export function formatarDistancia(metros) {
  if (!Number.isFinite(metros)) {
    return "—";
  }
  if (metros < 1000) {
    return `${Math.round(metros)} m`;
  }
  return `${(metros / 1000).toLocaleString("pt-BR", { minimumFractionDigits: 2, maximumFractionDigits: 2 })} km`;
}
