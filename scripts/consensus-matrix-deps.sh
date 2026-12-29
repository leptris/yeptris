#!/usr/bin/env bash
# consensus-matrix-deps.sh — fetch + build the consensus matrix's
# reference implementations into deps/consensus (CI helper; local runs
# may point the CONSENSUS_* env vars at their own builds instead).
#
# Pins follow the repo's ledger: libyaml 90a56d4 (bench.yml's pin),
# libfyaml 04e0b58 (the pin the differential ledger cites), ruamel.yaml
# and js-yaml at the versions the local matrix ran against.
set -euo pipefail
cd "$(dirname "$0")/.."
D=deps/consensus
mkdir -p "$D"

LIBYAML_PIN=90a56d4500aa1a1798514c5cb55c3ad4cb095f94
LIBFYAML_PIN=04e0b58135c2e1a9264e1c4b915a6c8e750aa923

if [ ! -f "$D/libyaml/build/libyaml.a" ]; then
    git clone --depth 1 https://github.com/yaml/libyaml.git "$D/libyaml"
    git -C "$D/libyaml" fetch --depth 1 origin "$LIBYAML_PIN"
    git -C "$D/libyaml" checkout "$LIBYAML_PIN"
    cmake -B "$D/libyaml/build" -S "$D/libyaml" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DBUILD_SHARED_LIBS=OFF
    cmake --build "$D/libyaml/build"
fi

if [ ! -f "$D/libfyaml/build/libfyaml.a" ]; then
    git clone https://github.com/pantoniou/libfyaml.git "$D/libfyaml"
    git -C "$D/libfyaml" fetch --depth 1 origin "$LIBFYAML_PIN"
    git -C "$D/libfyaml" checkout "$LIBFYAML_PIN"
    cmake -B "$D/libfyaml/build" -S "$D/libfyaml" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF \
        -DENABLE_PYTHON_BINDINGS=OFF -DENABLE_REFLECTION=OFF -DENABLE_LIBCLANG=OFF
    cmake --build "$D/libfyaml/build"
fi

if [ ! -x "$D/venv/bin/python" ]; then
    python3 -m venv "$D/venv"
    "$D/venv/bin/pip" install --quiet 'ruamel.yaml==0.19.1'
fi

if [ ! -d "$D/node/node_modules/js-yaml" ]; then
    mkdir -p "$D/node"
    npm install --prefix "$D/node" --silent 'js-yaml@4.3.2'
fi

echo "consensus-matrix-deps: libyaml/libfyaml/ruamel/js-yaml ready under $D"
