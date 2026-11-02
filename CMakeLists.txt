cmake_minimum_required(VERSION 3.25)
project(kagune LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(URING REQUIRED IMPORTED_TARGET liburing) # Find the lib uring

file(GLOB_RECURSE KAGUNE_SOURCES CONFIGURE_DEPENDS src/*.cpp) # Find the all sources

add_executable(kagune ${KAGUNE_SOURCES}) # Build sources as kagune

target_include_directories(kagune PUBLIC include) # Add the include directory 

target_link_libraries(kagune PUBLIC PkgConfig::URING)
target_compile_options(kagune PRIVATE -Wall -Wextra)