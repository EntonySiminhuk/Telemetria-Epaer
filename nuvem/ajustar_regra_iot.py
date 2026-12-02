# /// script
# requires-python = ">=3.10"
# dependencies = [
#   "boto3[crt]",  # crt: necessario para as credenciais do `aws login`
# ]
# ///
"""Faz a regra do IoT usar o "ts" que vem no pacote (hora em que chegou no PC), se houver.

Antes: a regra grava ts = timestamp() (hora em que chegou na AWS). Um pacote guardado sem
internet e enviado depois ganharia a hora do reenvio, e reenviar o mesmo pacote criaria um
item novo (duplicado) no DynamoDB, cuja chave e (voo, ts).

Depois: ts = o do pacote quando ele vem (ponte_serial.py), senao timestamp() (simulador e
quem mais publicar sem ts continua igual). O mesmo pacote reenviado cai no mesmo item.

    uv run nuvem/ajustar_regra_iot.py            # so mostra a regra atual e a nova
    uv run nuvem/ajustar_regra_iot.py --aplicar  # troca o SQL (o resto da regra fica igual)
"""

import argparse
import re
import sys

import boto3

REGIAO = "us-east-2"
TOPICO = "epaer/telemetria"
NOVO_TS = "CASE isUndefined(ts) WHEN true THEN timestamp() ELSE ts END AS ts"
RE_TS = re.compile(r"timestamp\(\)\s+(AS\s+)?ts\b", re.IGNORECASE)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--aplicar", action="store_true", help="grava o SQL novo na regra")
    parser.add_argument("--perfil", default="utfpr-projeto", help="perfil da AWS CLI")
    args = parser.parse_args()

    iot = boto3.Session(profile_name=args.perfil).client("iot", region_name=REGIAO)
    regras = [r for r in iot.list_topic_rules(topic=TOPICO)["rules"]]
    if not regras:
        sys.exit(f"Nenhuma regra le o topico {TOPICO}.")

    for resumo in regras:
        nome = resumo["ruleName"]
        regra = iot.get_topic_rule(ruleName=nome)["rule"]
        sql = regra["sql"]
        print(f"Regra {nome}\n  SQL atual: {sql}")
        if "isUndefined(ts)" in sql:
            print("  Ja usa o ts do pacote. Nada a fazer.")
            continue
        if not RE_TS.search(sql):
            print("  Nao achei 'timestamp() AS ts' no SQL: ajuste a mao no console do IoT Core.")
            continue
        novo = RE_TS.sub(NOVO_TS, sql, count=1)
        print(f"  SQL novo:  {novo}")
        if not args.aplicar:
            print("  (nada mudou: rode com --aplicar para gravar)")
            continue
        carga = {
            "sql": novo,
            "actions": regra["actions"],
            "ruleDisabled": regra.get("ruleDisabled", False),
            "awsIotSqlVersion": regra.get("awsIotSqlVersion") or "2016-03-23",
        }
        if regra.get("description"):
            carga["description"] = regra["description"]
        if regra.get("errorAction"):
            carga["errorAction"] = regra["errorAction"]
        iot.replace_topic_rule(ruleName=nome, topicRulePayload=carga)
        print("  Gravado.")


if __name__ == "__main__":
    main()
