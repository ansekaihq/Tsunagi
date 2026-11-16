find_package(Threads REQUIRED)

add_executable(udp_sockperf main.cpp)

target_link_libraries(udp_sockperf PRIVATE tsunagi Threads::Threads)
target_compile_options(udp_sockperf PRIVATE -Wall -Wextra)
