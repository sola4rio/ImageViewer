cmake_minimum_required(VERSION 3.28)
project(ImageViewer VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# 再頒布可能パッケージのないPCでも動くよう、ランタイムを静的リンクする
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(IV_ASAN "Build with AddressSanitizer" OFF)

add_compile_options(/W4 /WX /permissive- /utf-8 /EHsc /MP
    /external:anglebrackets /external:W0)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00 WINVER=0x0A00)

# Release にも PDB を付ける(性能計測とクラッシュ解析用)
add_compile_options($<$<CONFIG:Release>:/Zi>)
add_link_options($<$<CONFIG:Release>:/DEBUG> $<$<CONFIG:Release>:/OPT:REF>
    $<$<CONFIG:Release>:/OPT:ICF>)

if(IV_ASAN)
    add_compile_options(/fsanitize=address)
    add_link_options(/INCREMENTAL:NO)
endif()

enable_testing()
add_subdirectory(prototype)
