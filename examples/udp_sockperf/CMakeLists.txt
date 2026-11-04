add_executable(udp_sockperf main.cpp)

target_link_libraries(udp_sockperf PRIVATE kagune)
target_compile_options(udp_sockperf PRIVATE -Wall -Wextra)
