"""Servidor local do dashboard (so a biblioteca padrao do Python: roda no Windows e no WSL).

    python servir.py              # http://localhost:8123
    python servir.py --porta 9000
    python servir.py --rede       # aceita conexoes de outros aparelhos da rede (ex.: celular)

Diferencas para o `python -m http.server`:
- manda "Cache-Control: no-cache", entao o navegador sempre pega a versao nova dos
  arquivos depois de uma alteracao (sem precisar de Ctrl+F5);
- serve .js como text/javascript mesmo quando o registro do Windows diz outra coisa
  (com o tipo errado o navegador recusa os modulos e a pagina fica em branco);
- serve sempre a pasta onde este arquivo esta, de qualquer pasta que for chamado.
"""

import argparse
import functools
import http.server
from pathlib import Path

PASTA = Path(__file__).resolve().parent


class SemCache(http.server.SimpleHTTPRequestHandler):
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        ".js": "text/javascript",
        ".css": "text/css",
        ".json": "application/json",
        ".svg": "image/svg+xml",
    }

    def end_headers(self):
        self.send_header("Cache-Control", "no-cache")
        super().end_headers()


def main():
    parser = argparse.ArgumentParser(description="Servidor local do dashboard de telemetria")
    parser.add_argument("--porta", type=int, default=8123)
    parser.add_argument("--rede", action="store_true", help="aceitar conexoes de outros aparelhos da rede")
    args = parser.parse_args()

    endereco = "0.0.0.0" if args.rede else "127.0.0.1"
    handler = functools.partial(SemCache, directory=str(PASTA))
    with http.server.ThreadingHTTPServer((endereco, args.porta), handler) as servidor:
        print(f"Dashboard em http://localhost:{args.porta}  (Ctrl+C para parar)")
        try:
            servidor.serve_forever()
        except KeyboardInterrupt:
            print("\nServidor parado.")


if __name__ == "__main__":
    main()
