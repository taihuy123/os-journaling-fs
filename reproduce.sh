#!/bin/sh
set -eu
cd "$(dirname "$0")"
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic src/main.cpp -o jfs
if [ "$#" -eq 0 ]; then set -- --out "run-$(date +%Y%m%d-%H%M%S)"; fi
exec ./jfs reproduce "$@"
