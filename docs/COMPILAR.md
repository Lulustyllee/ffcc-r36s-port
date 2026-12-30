# Compilar

Feito em Ubuntu (WSL2), com clang 21, lld, CMake 4.2 e Ninja, gerando para ARM64.

## O que é preciso

1. **As bases com os patches:** `tools/preparar.sh` baixa o gekko-recomp e a Starlet nas versões certas para
   `../gekko-recomp` e aplica os patches.
2. **`FFCC_SYSROOT`:** um sistema Debian 10 (buster) arm64 com `libsdl2-dev`. O Debian antigo mantém o programa compatível com
   sistemas de 2018 em diante. O `debootstrap` cria um.
3. **`FFCC_GL`:** uma pasta com `include/` (os cabeçalhos EGL, GLES2, GLES3 e KHR do
   [Khronos](https://github.com/KhronosGroup/OpenGL-Registry)) e `lib/libGLESv2.so`. A biblioteca só serve para ligar o
   programa e pode ser gerada daqui:

   ```sh
   clang --target=aarch64-linux-gnu -fuse-ld=lld -shared -nostdlib -Wl,-soname,libGLESv2.so.2 \
     -o "$FFCC_GL/lib/libGLESv2.so" tools/gl/stub.c
   ```

## Configurar e compilar

```sh
export FFCC_SYSROOT=/caminho/sysroot-buster FFCC_GL=/caminho/gl
cmake -S . -B build-pgo -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/toolchain-r36s.cmake" \
  -DCMAKE_C_FLAGS="-mcpu=cortex-a35" -DCMAKE_CXX_FLAGS="-mcpu=cortex-a35 -flto=thin" \
  -DCMAKE_EXE_LINKER_FLAGS="-fuse-ld=lld -static-libstdc++ -static-libgcc -Wl,--lto-O3" \
  -DGC_PROFILE_USE="$PWD/pgo/ffcc.profdata"
ninja -C build-pgo ffcc
```

O alvo `ffcc_test` gera a versão de medições, com o atalho que abre direto em uma fase (`src/test_party.cpp`).

## Montar a pasta do jogo

- Ao lado da pasta `ffcc`: `packaging/Final Fantasy Crystal Chronicles.sh`
- Dentro de `ffcc`: o executável `ffcc`, os três arquivos de `config/`, `packaging/programs.list` e, em `gamefiles`, a sua
  ISO

`GCCE01.cfg` e o executável precisam ser da mesma versão, ou o jogo se recusa a abrir.
