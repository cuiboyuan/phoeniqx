#!/bin/bash

# Project paths
export PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export TARGET_DIR="$PROJECT_ROOT/target"
export BUILD_DIR="$TARGET_DIR/build"
export BIN_DIR="$BUILD_DIR/bin"

# Load QNX utility functions
source "$PROJECT_ROOT/qnx_tools.sh" || return 1

echo "QNX environment loaded."
qnx_help