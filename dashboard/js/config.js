// Configuracao do dashboard. A URL da API e publica (a Lambda so le a tabela),
// entao pode ficar no codigo: nao ha nenhuma chave da AWS na pagina.

// URL da funcao Lambda epaer-api (us-east-2)
export const API_URL = "https://rkoptfhmy5ztjdamhbv7tc6mli0uffeu.lambda-url.us-east-2.on.aws/";

// Intervalo entre consultas de pontos novos (o receptor manda ~4,5 pacotes/s: chegam ~4 por consulta)
export const INTERVALO_MS = 1000;

// Intervalo para atualizar a lista de voos (e trocar para um voo novo, se "seguir" estiver marcado)
export const LISTA_VOOS_MS = 30000;

// Tempo maximo de cada consulta antes de desistir e tentar de novo
export const TIMEOUT_MS = 8000;

// Mesmo limite da Lambda (MAX_PONTOS): se vier cheio, ha mais pontos para baixar
export const MAX_POR_PEDIDO = 5000;

// Estado do enlace a partir da idade do ultimo pacote, em segundos
export const AO_VIVO_S = 3;
export const PARADO_S = 30;
