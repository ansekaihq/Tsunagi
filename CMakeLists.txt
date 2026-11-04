cmake_minimum_required(VERSION 3.25)
project(kagune LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(URING REQUIRED IMPORTED_TARGET liburing) # Find the lib uring

file(GLOB_RECURSE KAGUNE_SOURCES CONFIGURE_DEPENDS src/*.cpp) # Find the all sources

add_library(kagune STATIC ${KAGUNE_SOURCES}) # Build sources as kagune

target_compile_features(kagune PUBLIC cxx_std_23) # Consumers need C++23 too
target_include_directories(kagune PUBLIC include) # Add the include directory 

target_link_libraries(kagune PUBLIC PkgConfig::URING)
target_compile_options(kagune PRIVATE -Wall -Wextra)

# Build examples only when kagune is not a subproject
if(PROJECT_IS_TOP_LEVEL)
    add_executable(sockets examples/sockets.cpp)
    target_link_libraries(sockets PRIVATE kagune)
    target_compile_options(sockets PRIVATE -Wall -Wextra)

    add_executable(udp_echo examples/udp_echo.cpp)
    target_link_libraries(udp_echo PRIVATE kagune)
    target_compile_options(udp_echo PRIVATE -Wall -Wextra)
endif()
