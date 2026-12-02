idf_component_register(
    SRCS main.c oled.c lora.c gps_filtro.c gy91.c imu.c altitude.c flog.c
    PRIV_REQUIRES esp_driver_uart esp_driver_gpio esp_driver_i2c esp_driver_spi esp_timer esp_partition
)

# Trata qualquer aviso do nosso codigo como erro
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
