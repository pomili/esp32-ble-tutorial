# 主组件 CMakeLists.txt
# 声明对 nimble 组件的依赖
idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES nimble)
