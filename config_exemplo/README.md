# Arquivos de configuração de exemplo

Modelos para montar a solução em **outra conta da AWS** ou conferir a configuração atual. Os
valores entre `< >` precisam ser trocados (região, id da conta, papel IAM). Nenhum arquivo aqui
tem senha, chave ou certificado.

| Arquivo | Para quê | Onde é usado |
|---|---|---|
| [politica_iot.json](politica_iot.json) | Policy do certificado do AWS IoT: só conecta com o client id `epaer-estacao-solo` e só publica no tópico `epaer/telemetria` | Anexada ao certificado no console do IoT Core |
| [regra_iot.json](regra_iot.json) | Regra do IoT Core que grava cada mensagem do tópico no DynamoDB, usando o `ts` do pacote (ou a hora da AWS, se ele não vier) | `aws iot create-topic-rule` |
| [tabela_dynamodb.json](tabela_dynamodb.json) | Tabela `epaer-telemetria`, chave `voo` (texto) + `ts` (número, ms) | `aws dynamodb create-table` |
| [politica_lambda.json](politica_lambda.json) | Permissão mínima da Lambda `epaer-api`: só lê a tabela (`Query` e `Scan`) e grava log | Papel de execução da Lambda |
| [pacote_exemplo.json](pacote_exemplo.json) | Uma mensagem publicada no tópico (formato versão 2) | Testar a regra pelo *MQTT test client* do console |

Outros arquivos de configuração que já estão no lugar em que são usados:

| Arquivo | Conteúdo |
|---|---|
| [../nuvem/lambda_api/cors.json](../nuvem/lambda_api/cors.json) | Origens que podem ler a API pelo navegador (CORS da URL da Lambda) |
| [../nuvem/amplify-cabecalhos.yml](../nuvem/amplify-cabecalhos.yml) | Cabeçalhos HTTP do dashboard publicado no Amplify |
| [../dashboard/js/config.js](../dashboard/js/config.js) | URL da API e intervalos de consulta do dashboard |
| [../receptor/main/nuvem.h](../receptor/main/nuvem.h) | Endpoint do IoT Core, porta, tópico e client id usados pelo receptor |
| [../receptor/partitions.csv](../receptor/partitions.csv) / [../transmissor/partitions.csv](../transmissor/partitions.csv) | Tabelas de partições da flash (8 MB) |
| [../receptor/sdkconfig](../receptor/sdkconfig) / [../transmissor/sdkconfig](../transmissor/sdkconfig) | Configuração do ESP-IDF de cada firmware (alvo `esp32s3`) |
| [../transmissor/main/lora.h](../transmissor/main/lora.h) / [../receptor/main/lora.h](../receptor/main/lora.h) | Parâmetros do rádio LoRa (precisam ser iguais nas duas placas) |

## Pasta `certificados/` (não vai para o git)

O receptor (Wi-Fi) e a ponte da serial publicam no IoT Core com um certificado X.509. Crie a
pasta `certificados/` **na raiz do repositório** com os três arquivos baixados do console do
IoT Core ao criar o certificado:

```
certificados/
├── AmazonRootCA1.pem
├── <id>-certificate.pem.crt
└── <id>-private.pem.key
```

A pasta está no `.gitignore`: **a chave privada nunca pode ir para o repositório**. Sem ela, o
receptor compila e funciona pela serial e pelo display, mas não envia para a AWS.

## Montar a nuvem em outra conta (AWS CLI)

Na raiz do repositório, com a AWS CLI logada (troque `<...>` nos arquivos antes):

```powershell
aws dynamodb create-table --cli-input-json file://config_exemplo/tabela_dynamodb.json
aws iot create-policy --policy-name epaer-estacao-policy --policy-document file://config_exemplo/politica_iot.json
aws iot create-topic-rule --rule-name epaer_grava_dynamodb --topic-rule-payload file://config_exemplo/regra_iot.json
aws iot describe-endpoint --endpoint-type iot:Data-ATS
```

Depois:

1. Crie o certificado no console do IoT Core, anexe a policy `epaer-estacao-policy` e baixe os
   arquivos para `certificados/`.
2. Troque o endpoint (saída do `describe-endpoint`) em `NUVEM_HOST` de
   [receptor/main/nuvem.h](../receptor/main/nuvem.h) e em `HOST_IOT` de
   [nuvem/ponte_serial.py](../nuvem/ponte_serial.py).
3. Crie a Lambda `epaer-api` (Python 3.12) com o código de
   [nuvem/lambda_api/lambda_function.py](../nuvem/lambda_api/lambda_function.py), um papel com
   [politica_lambda.json](politica_lambda.json), 512 MB e 15 s, e uma *Function URL* sem
   autenticação com o CORS de [cors.json](../nuvem/lambda_api/cors.json).
4. Coloque a URL da função em `API_URL` de [dashboard/js/config.js](../dashboard/js/config.js).
