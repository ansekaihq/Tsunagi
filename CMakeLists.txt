cmake_minimum_required(VERSION 3.25)
project(tsunagi LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(URING REQUIRED IMPORTED_TARGET liburing) # Find the lib uring

# Sanitizers for test runs
option(TSUNAGI_SANITIZE "Build with address and undefined behavior sanitizers" OFF)
if(TSUNAGI_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

file(GLOB_RECURSE TSUNAGI_SOURCES CONFIGURE_DEPENDS src/*.cpp) # Find the all sources

add_library(tsunagi STATIC ${TSUNAGI_SOURCES}) # Build sources as tsunagi

target_compile_features(tsunagi PUBLIC cxx_std_23) # Consumers need C++23 too
target_include_directories(tsunagi PUBLIC include) # Add the include directory 

target_link_libraries(tsunagi PUBLIC PkgConfig::URING)
target_compile_options(tsunagi PRIVATE -Wall -Wextra)

# Link time optimization for release builds
# A project that uses tsunagi decides this itself, its linker can't read LTO objects without it
if(PROJECT_IS_TOP_LEVEL)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT TSUNAGI_LTO OUTPUT TSUNAGI_LTO_ERROR)
    if(TSUNAGI_LTO)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
        set_target_properties(tsunagi PROPERTIES INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    endif()
endif()

# Build examples and tests only when tsunagi is not a subproject
if(PROJECT_IS_TOP_LEVEL)
    add_subdirectory(examples/hello_http)
    add_subdirectory(examples/multithread_http)
    add_subdirectory(examples/udp_echo)
    add_subdirectory(examples/udp_sockperf)

    enable_testing()
    add_subdirectory(tests)
endif()
