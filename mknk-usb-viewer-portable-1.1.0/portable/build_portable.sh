#!/usr/bin/env bash
set -euo pipefail

project_dir="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
portable_dir="$project_dir/portable"
build_dir="$(mktemp -d /tmp/mknk-usb-portable.XXXXXX)"

cleanup() {
  rm -rf -- "$build_dir"
}
trap cleanup EXIT

(
  cd "$portable_dir"
  ld -r -b binary ui.html -o "$build_dir/ui_html.o"
)
objcopy --rename-section .data=.rodata,alloc,load,readonly,data,contents "$build_dir/ui_html.o"

mkdir -p "$project_dir/dist"
output="$project_dir/dist/mknk-usb-viewer-portable-x86_64"
gcc \
  -std=c11 -O2 -pipe -static -s \
  -Wall -Wextra -Wpedantic \
  -Wl,-z,noexecstack \
  "$portable_dir/portable.c" "$build_dir/ui_html.o" \
  -o "$output"
chmod 0755 "$output"
echo "$output"
