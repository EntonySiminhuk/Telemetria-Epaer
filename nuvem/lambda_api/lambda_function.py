"""API de leitura da telemetria (Lambda epaer-api, URL de funcao com CORS liberado).

GET ?voo=<id>&desde=<ts>  -> pontos do voo com ts > desde (ts em ms, gravado pela regra do IoT)
GET (sem parametros)      -> lista de voos: id, quantidade de pontos, primeiro e ultimo ts

Os cabecalhos de CORS ficam na configuracao da URL da funcao: nao repetir aqui.
Configuracao: 512 MB e timeout de 15 s. Com 128 MB/3 s, abrir um voo inteiro
(~2700 pontos) estourava o tempo e a URL respondia 502.
"""

import json
from decimal import Decimal

import boto3
from boto3.dynamodb.conditions import Key

tabela = boto3.resource("dynamodb").Table("epaer-telemetria")

MAX_PONTOS = 5000  # por chamada; o dashboard pede de novo se vier cheio


def _numero(valor):
    # O DynamoDB devolve numeros como Decimal, que o json nao sabe converter
    if isinstance(valor, Decimal):
        return int(valor) if valor == valor.to_integral_value() else float(valor)
    raise TypeError(f"Tipo nao suportado: {type(valor)}")


def _resposta(status, corpo):
    return {
        "statusCode": status,
        "headers": {"Content-Type": "application/json"},
        "body": json.dumps(corpo, default=_numero),
    }


def _listar_voos():
    # Scan lendo so voo e ts. Simples e suficiente para o volume do projeto;
    # o dashboard chama isto so ao abrir e a cada 30 s.
    voos = {}
    pedido = {"ProjectionExpression": "#v, ts", "ExpressionAttributeNames": {"#v": "voo"}}
    while True:
        resultado = tabela.scan(**pedido)
        for item in resultado["Items"]:
            ts = int(item["ts"])
            info = voos.setdefault(item["voo"], {"voo": item["voo"], "pontos": 0, "inicio": ts, "fim": ts})
            info["pontos"] += 1
            info["inicio"] = min(info["inicio"], ts)
            info["fim"] = max(info["fim"], ts)
        if "LastEvaluatedKey" not in resultado:
            break
        pedido["ExclusiveStartKey"] = resultado["LastEvaluatedKey"]
    return sorted(voos.values(), key=lambda v: v["fim"], reverse=True)


def _pontos(voo, desde):
    itens = []
    pedido = {
        "KeyConditionExpression": Key("voo").eq(voo) & Key("ts").gt(desde),
        "Limit": 1000,
    }
    while True:
        resultado = tabela.query(**pedido)
        itens.extend(resultado["Items"])
        if "LastEvaluatedKey" not in resultado or len(itens) >= MAX_PONTOS:
            break
        pedido["ExclusiveStartKey"] = resultado["LastEvaluatedKey"]
    return itens


def lambda_handler(event, context):
    params = event.get("queryStringParameters") or {}
    voo = params.get("voo")
    if not voo:
        return _resposta(200, {"voos": _listar_voos()})

    try:
        desde = int(params.get("desde", 0))
    except ValueError:
        return _resposta(400, {"erro": "'desde' precisa ser um numero (ts em milissegundos)"})

    itens = _pontos(voo, desde)
    return _resposta(200, {"voo": voo, "quantidade": len(itens), "pontos": itens})
