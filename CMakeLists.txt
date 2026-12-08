cmake_minimum_required(VERSION 4.4)
project(vkfeedbacklooprepro)

set(CMAKE_CXX_STANDARD 20)


find_package(SDL3 REQUIRED)
find_package(Vulkan REQUIRED)

find_package(PkgConfig REQUIRED)
pkg_check_modules(Shaderc REQUIRED IMPORTED_TARGET shaderc)

add_executable(vkfeedbacklooprepro main.cpp)

target_link_libraries(vkfeedbacklooprepro PRIVATE SDL3 Vulkan::Vulkan PkgConfig::Shaderc)
target_precompile_headers(vkfeedbacklooprepro PRIVATE precomp.h)