# Component-level CMakeLists.txt
# Register the main component and declare NimBLE dependency

idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES nimble nvs_flash freertos
)
