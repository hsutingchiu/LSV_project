#!/usr/bin/env bash
# 下載及編譯固定版本的 C++ Open-WBO；所有內容僅放在專案 .tools/。
set -euo pipefail

project_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
solver_dir="$project_root/.tools/open-wbo"
revision=80f3073e41028b219b0b0ad7c61fba28351f88e6

for tool in git make g++; do
    command -v "$tool" >/dev/null || { echo "Missing dependency: $tool" >&2; exit 1; }
done
mkdir -p "$project_root/.tools"
if [[ ! -d "$solver_dir/.git" ]]; then
    git clone --no-checkout https://github.com/sat-group/open-wbo.git "$solver_dir"
    git -C "$solver_dir" checkout --detach "$revision"
fi
actual=$(git -C "$solver_dir" rev-parse HEAD)
if [[ "$actual" != "$revision" ]]; then
    echo "Unexpected Open-WBO revision: $actual (expected $revision)" >&2
    exit 1
fi

# 上游 Makefile 在 include 前使用 PWD，因此必須先 cd，不能只用 make -C。
echo "Building Open-WBO $revision ..."
# 此工作機器缺少 GMP headers。需要時只下載 libgmp-dev 並解壓到專案，
# 靜態連結其中的 GMP，無需 sudo 或修改 WSL 的系統套件。
extra_link=()
if ! printf '#include <gmpxx.h>\n' | g++ -x c++ -E - >/dev/null 2>&1; then
    deps_dir="$project_root/.tools/maxsat-deps"
    mkdir -p "$deps_dir"
    if [[ ! -f "$deps_dir/usr/include/gmpxx.h" ]]; then
        (cd "$deps_dir" && apt-get download libgmp-dev)
        for package in "$deps_dir"/*.deb; do
            dpkg-deb -x "$package" "$deps_dir"
        done
    fi
    triplet=$(g++ -dumpmachine)
    export CPATH="$deps_dir/usr/include:$deps_dir/usr/include/$triplet${CPATH:+:$CPATH}"
    extra_link=("LFLAGS=-L$deps_dir/usr/lib/$triplet -Wl,-Bstatic -lgmpxx -lgmp -Wl,-Bdynamic -lz -lpthread")
fi
if ! (cd "$solver_dir" && make -j "${JOBS:-2}" r "${extra_link[@]}") >"$solver_dir/build.log" 2>&1; then
    tail -60 "$solver_dir/build.log" >&2
    echo "Build failed. Ubuntu dependencies: g++ make git zlib1g-dev libgmp-dev" >&2
    exit 1
fi
echo "Solver: $solver_dir/open-wbo_release"
