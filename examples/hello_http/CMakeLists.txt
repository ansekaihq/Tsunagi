add_executable(hello_http main.cpp)

target_link_libraries(hello_http PRIVATE kagune)
target_compile_options(hello_http PRIVATE -Wall -Wextra)
