#!/usr/bin/env sh
# Native Linux, WSL and macOS build entry point.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
exec bash "$ROOT/scripts/build.sh" "$@"
