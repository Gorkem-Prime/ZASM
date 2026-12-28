# ZASM v5.0 (Zero-dependency Assembler)

A zero-dependency **Windows x86-64 and ELF Assembler** written from scratch in C++17.
With a single tool, it can assemble `.asm` source files into **COFF AMD64 (`.obj`)**, **ELF (`.o` / ELF64)**, and directly executable **PE32+ (`.exe`)** binaries.

## Project Structure

- `src/preprocessor.h` / `src/preprocessor.cpp` — Preprocessor supporting `%define`, `%assign`, `%ifdef`/`%if`, `%include`, `%rep`, and `%macro`
- `src/lexer.h` / `src/lexer.cpp` — Intel-syntax assembly tokenizer
- `src/parser.h` / `src/parser.cpp` — Parser for sections, labels (including colonless `msg db` / `written resd`), `equ $ - msg`, `times N`, multiple `global`/`extern` declarations, `import`, AVX-512 decorators, and `rep`/`lock` prefixes
- `src/encoder.h` / `src/encoder.cpp` — Two-pass x86-64 / AVX / AVX2 / AVX-512 / FMA3 / VNNI / BMI2 machine code encoder
- `src/diagnostics.h` / `src/diagnostics.cpp` — Colored, source-line-aware error/warning engine with JSON output support and Levenshtein suggestions
- `src/coff_writer.h` / `src/coff_writer.cpp` — Windows AMD64 COFF `.obj` writer
- `src/pe_writer.h` / `src/pe_writer.cpp` — PE32+ `.exe` writer with multi-DLL import support
- `src/main.cpp` — CLI interface (`-f`, `-o`, `-e`, `-s`, `--map`, `--error-log`, `--json-errors`, `--dump-hex`, `-O1`, `-v`)
- `assets/zasm.jpg` / `assets/zasm.ico` / `assets/zasm.rc` — ZASM application icon and Windows resource file
- `examples/` — Ready-to-run sample `.asm` files
- `ZASM.txt` — Complete syntax, register, directive, and instruction reference

## Building

```powershell
# With CMake + Ninja (from the root directory)
cmake -B build -G Ninja
cmake --build build

# Or directly with g++ + windres
windres assets/zasm.rc -O coff -o assets/zasm_res.o
g++ -std=c++17 -O2 -Wall -Wextra -Isrc src/main.cpp src/diagnostics.cpp src/preprocessor.cpp src/lexer.cpp src/parser.cpp src/encoder.cpp src/coff_writer.cpp src/pe_writer.cpp assets/zasm_res.o -o zasm.exe
```

## Usage

```powershell
# Console Hello World (.exe) + section/symbol summary + hex dump
.\zasm.exe examples\hello.asm -f exe -o hello.exe -v --dump-hex
.\hello.exe

# Multi-DLL import: user32.dll MessageBoxA + kernel32.dll ExitProcess (GUI)
.\zasm.exe examples\msgbox.asm -f exe -s gui -o msgbox.exe -v
.\msgbox.exe

# Loop and arithmetic example (exit code: 55)
.\zasm.exe examples\calc.asm -f exe -o calc.exe
.\calc.exe; $LASTEXITCODE

# Generate COFF .obj
.\zasm.exe examples\lib_add.asm -f obj -o lib_add.obj -v

# Generate ELF object file
.\zasm.exe examples\lib_add.asm -f elf -o lib_add.o -v
```
