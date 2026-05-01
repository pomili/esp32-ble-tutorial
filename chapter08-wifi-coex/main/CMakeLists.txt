set(srcs "main.c")

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "."
    REQUIRES nvs_flash nimble esp_wifi esp_coexist esp_pm
)
