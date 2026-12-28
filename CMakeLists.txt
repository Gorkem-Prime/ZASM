cmake_minimum_required(VERSION 3.16)
project(zasm LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(ZASM_SOURCES
    src/main.cpp
    src/diagnostics.cpp
    src/preprocessor.cpp
    src/lexer.cpp
    src/parser.cpp
    src/encoder.cpp
    src/legacy_encoder.cpp
    src/bin_writer.cpp
    src/coff_writer.cpp
    src/elf_writer.cpp
    src/pe_writer.cpp
)

if(WIN32)
    list(APPEND ZASM_SOURCES assets/zasm.rc)
endif()

add_executable(zasm ${ZASM_SOURCES})

target_include_directories(zasm PRIVATE src)

if(MSVC)
    target_compile_options(zasm PRIVATE /W4 /utf-8)
else()
    target_compile_options(zasm PRIVATE -Wall -Wextra -Wpedantic)
endif()
