find_package(Threads REQUIRED)

add_library(tsunagi_test_support STATIC support/test.cpp support/net.cpp support/loop.cpp support/big_buffer.cpp)
target_include_directories(tsunagi_test_support PUBLIC .)
target_link_libraries(tsunagi_test_support PUBLIC tsunagi Threads::Threads)

# Every file is one executable and one test
function(tsunagi_add_test name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE tsunagi_test_support)
    target_compile_options(${name} PRIVATE -Wall -Wextra)

    add_test(NAME ${name} COMMAND ${name})

    # Rings and zero copy sends share the ulimit -l of the user, tests that run together take it from each other
    set_tests_properties(${name} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endfunction()

tsunagi_add_test(loop_test core/loop_test.cpp)
tsunagi_add_test(buffer_test core/buffer_test.cpp)
tsunagi_add_test(timer_test core/timer_test.cpp)
tsunagi_add_test(write_pool_test core/write_pool_test.cpp)
tsunagi_add_test(socket_test net/socket_test.cpp)
tsunagi_add_test(listener_test net/listener_test.cpp)
tsunagi_add_test(stream_test net/stream_test.cpp)
tsunagi_add_test(file_test net/file_test.cpp)
tsunagi_add_test(udp_test net/udp_test.cpp)
tsunagi_add_test(modes_test net/modes_test.cpp)
tsunagi_add_test(fs_test fs/fs_test.cpp)
