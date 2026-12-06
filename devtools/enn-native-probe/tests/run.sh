#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
bin=$(mktemp); trap 'rm -f "$bin"' EXIT
c++ -std=c++17 -Wall -Wextra -Werror -Iapp/src/main/cpp tests/test_probe.cpp app/src/main/cpp/probe.cpp -o "$bin"
"$bin"
