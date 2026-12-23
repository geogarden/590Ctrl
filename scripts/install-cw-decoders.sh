#!/usr/bin/env bash
set -euo pipefail
mode=${1:-all}
case "$mode" in all|narrow|cwformer) ;; *) echo "Użycie: bash $0 [all|narrow|cwformer]" >&2; exit 2;; esac
root="$HOME/.local/share/590ctrl/decoders"
mkdir -p "$root"
tmp=$(mktemp -d "$root/.download.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
download() { curl --fail --location --retry 3 --output "$2" "$1"; }
if [[ "$mode" != cwformer ]]; then
    url=https://raw.githubusercontent.com/e04/deepcw-engine/main/model_narrow.onnx
    download "$url" "$tmp/model.onnx"
    download "$url.json" "$tmp/model.onnx.json"
    if (( $(wc -c < "$tmp/model.onnx") < 1024 )); then echo 'Niepełny model Narrow' >&2; exit 1; fi
    grep -Eq '"spectrogram_frequency_bins":[[:space:]]*3[ ,]*$' "$tmp/model.onnx.json"
    mkdir -p "$root/narrow"
    mv "$tmp"/model.onnx* "$root/narrow/"
    echo 'Zainstalowano DeepCW Narrow'
fi
if [[ "$mode" != narrow ]]; then
    py=${PYTHON:-python3.12}
    if ! command -v "$py" >/dev/null; then py=python3; fi
    dir="$root/cwformer"
    "$py" -m venv "$dir/venv"
    python="$dir/venv/bin/python"
    download https://github.com/parsimo2010/CWformer/releases/download/v0.5.0/cwformer-field-greedy-standalone.zip "$tmp/field.zip"
    "$python" -m zipfile -e "$tmp/field.zip" "$tmp/unpacked"
    cd "$tmp/unpacked"
    test -f neural_decoder/greedy_receiver.py && test -s cwformer-field-greedy.pt || exit 1
    "$python" -m pip install torch==2.11.0 --index-url https://download.pytorch.org/whl/cpu
    "$python" -m pip install -r requirements.txt
    "$python" -m neural_decoder.greedy_receiver --help >/dev/null
    cp -R . "$dir/"
    echo 'Zainstalowano CWformer Field v5'
fi
