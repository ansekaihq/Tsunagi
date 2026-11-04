add_executable(udp_echo main.cpp)

target_link_libraries(udp_echo PRIVATE kagune)
target_compile_options(udp_echo PRIVATE -Wall -Wextra)
