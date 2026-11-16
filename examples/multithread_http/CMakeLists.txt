find_package(Threads REQUIRED)

add_executable(multithread_http main.cpp)

target_link_libraries(multithread_http PRIVATE tsunagi Threads::Threads)
target_compile_options(multithread_http PRIVATE -Wall -Wextra)
