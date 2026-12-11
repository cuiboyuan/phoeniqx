#!/bin/bash

# Project paths
export PQX_PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export PQX_TARGET_DIR="$PQX_PROJECT_ROOT/target"
export PQX_BUILD_DIR="$PQX_TARGET_DIR/build"
export PQX_BIN_DIR="$PQX_BUILD_DIR/bin"
export PQX_ARTIFACTS_DIR="$PQX_BUILD_DIR/artifacts"

# Load QNX utility functions
source "$PQX_PROJECT_ROOT/script/pqx_tools.sh" || return 1

echo "PhoeniQX development environment loaded."
pqx_help