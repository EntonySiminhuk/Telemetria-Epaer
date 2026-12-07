idf_component_register(
    SRCS main.c oled.c lora.c rede.c rede_cfg.c portal.c telemetria.c relogio.c voo.c nuvem.c fila.c led.c
    PRIV_REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_spi esp_timer
                  esp_wifi esp_netif esp_event nvs_flash esp_http_server wpa_supplicant lwip
                  espressif__mqtt fatfs esp_driver_sdspi sdmmc esp_partition
    EMBED_TXTFILES portal.html
)

# Trata qualquer aviso do nosso codigo como erro
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)

# ---------------------------------------------------------------------------
# Certificado do AWS IoT Core, embutido no firmware.
#
# Os arquivos ficam na pasta certificados/ da raiz do repositorio, que esta no
# .gitignore (a chave privada NUNCA vai para o git). Sao os mesmos que a ponte
# da serial usa:
#   certificados/AmazonRootCA1.pem
#   certificados/<id>-certificate.pem.crt
#   certificados/<id>-private.pem.key
#
# Sem esses arquivos o firmware compila do mesmo jeito, mas sem o envio para a
# AWS (o receptor continua funcionando pela serial e pelo display).
# ---------------------------------------------------------------------------
set(PASTA_CERT "${CMAKE_CURRENT_LIST_DIR}/../../certificados")
file(GLOB CERT_DISPOSITIVO "${PASTA_CERT}/*-certificate.pem.crt")
file(GLOB CERT_CHAVE "${PASTA_CERT}/*-private.pem.key")
set(CERT_CA "${PASTA_CERT}/AmazonRootCA1.pem")
list(LENGTH CERT_DISPOSITIVO n_crt)
list(LENGTH CERT_CHAVE n_chave)

if(n_crt EQUAL 1 AND n_chave EQUAL 1 AND EXISTS "${CERT_CA}")
    target_add_binary_data(${COMPONENT_LIB} "${CERT_CA}" TEXT RENAME_TO aws_ca_pem)
    target_add_binary_data(${COMPONENT_LIB} "${CERT_DISPOSITIVO}" TEXT RENAME_TO aws_cert_pem)
    target_add_binary_data(${COMPONENT_LIB} "${CERT_CHAVE}" TEXT RENAME_TO aws_chave_pem)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NUVEM_COM_CERTIFICADO=1)
    message(STATUS "AWS IoT: certificado embutido (${CERT_DISPOSITIVO})")
else()
    message(WARNING "AWS IoT: certificado nao encontrado em ${PASTA_CERT} "
                    "(precisa de AmazonRootCA1.pem, um *-certificate.pem.crt e um *-private.pem.key). "
                    "Compilando SEM o envio para a AWS.")
endif()
