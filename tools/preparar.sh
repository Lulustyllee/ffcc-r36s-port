#!/bin/bash
# Baixa o gekko-recomp e a Starlet nas versoes usadas aqui e aplica os patches deste repositorio.
# Uso: tools/preparar.sh [PASTA]   (padrao: ../gekko-recomp, onde o CMakeLists.txt procura)
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
dir=${1:-$here/../gekko-recomp}
[ -e "$dir" ] && { echo "$dir ja existe"; exit 1; }
git clone https://github.com/Producdevity/gekko-recomp "$dir"
cd "$dir"
git checkout -q 85edf1ec4d87c6cb84400cb5da0e525bba6f258b
git submodule update --init --recursive
git apply "$here/patches/gekko-recomp-ffcc.patch"
cd third_party/starlet && git apply "$here/patches/starlet-ffcc.patch"
echo "Pronto: $dir"
