# ZASM v5.0 (Zero-dependency Assembler)

Sıfırdan C++17 ile yazılmış, dış bağımlılığı olmayan **Windows x86-64 Assembler**.
Tek bir araçla `.asm` kaynak dosyalarını hem **COFF AMD64 (`.obj`)** hem de doğrudan çalıştırılabilir **PE32+ (`.exe`)** dosyalarına çevirebilir.

## Proje Yapısı

- `src/preprocessor.h` / `src/preprocessor.cpp` — `%define`, `%assign`, `%ifdef`/`%if`, `%include`, `%rep`, `%macro` ön işlemcisi
- `src/lexer.h` / `src/lexer.cpp` — Intel sözdizimli assembly tokenizer
- `src/parser.h` / `src/parser.cpp` — Bölümler, etiketler (iki noktasız `msg db` / `written resd` dahil), `equ $ - msg`, `times N`, çoklu `global`/`extern`, `import`, AVX-512 dekoratörleri ve `rep`/`lock` ön ekleri için parser
- `src/encoder.h` / `src/encoder.cpp` — İki geçişli (two-pass) x86-64 / AVX / AVX2 / AVX-512 / FMA3 / VNNI / BMI2 makine kodu kodlayıcı
- `src/diagnostics.h` / `src/diagnostics.cpp` — Renkli, kaynak satırlı, JSON destekli hata/uyarı ve Levenshtein öneri motoru
- `src/coff_writer.h` / `src/coff_writer.cpp` — Windows AMD64 COFF `.obj` yazıcı
- `src/pe_writer.h` / `src/pe_writer.cpp` — Çoklu DLL import destekli PE32+ `.exe` yazıcı
- `src/main.cpp` — CLI arayüzü (`-f`, `-o`, `-e`, `-s`, `--map`, `--error-log`, `--json-errors`, `--dump-hex`, `-O1`, `-v`)
- `assets/zasm.jpg` / `assets/zasm.ico` / `assets/zasm.rc` — ZASM uygulama ikonu ve Windows kaynak dosyası
- `examples/` — Çalışmaya hazır örnek `.asm` dosyaları
- `ZASM.txt` — Tam sözdizimi, yazmaç, direktif ve komut referansı

## Derleme

```powershell
# CMake + Ninja ile (kök klasörden)
cmake -B build -G Ninja
cmake --build build

# veya g++ + windres ile doğrudan
windres assets/zasm.rc -O coff -o assets/zasm_res.o
g++ -std=c++17 -O2 -Wall -Wextra -Isrc src/main.cpp src/diagnostics.cpp src/preprocessor.cpp src/lexer.cpp src/parser.cpp src/encoder.cpp src/coff_writer.cpp src/pe_writer.cpp assets/zasm_res.o -o zasm.exe
```

## Kullanım

```powershell
# Konsol Hello World (.exe) + bölüm/sembol özeti + hex dump
.\zasm.exe examples\hello.asm -f exe -o hello.exe -v --dump-hex
.\hello.exe

# Çoklu DLL import: user32.dll MessageBoxA + kernel32.dll ExitProcess (GUI)
.\zasm.exe examples\msgbox.asm -f exe -s gui -o msgbox.exe -v
.\msgbox.exe

# Döngü ve aritmetik örneği (çıkış kodu: 55)
.\zasm.exe examples\calc.asm -f exe -o calc.exe
.\calc.exe; $LASTEXITCODE

# COFF .obj üret
.\zasm.exe examples\lib_add.asm -f obj -o lib_add.obj -v
```
