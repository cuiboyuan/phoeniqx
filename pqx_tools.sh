#!/bin/bash

# Build all QNX applications
pqx_build() {
    cmake -S "$PQX_TARGET_DIR" \
          -B "$PQX_BUILD_DIR" \
          -DCMAKE_TOOLCHAIN_FILE="$PQX_TARGET_DIR/qnx.toolchain.cmake" \
          -DCMAKE_RUNTIME_OUTPUT_DIRECTORY="$PQX_BIN_DIR" \
          || return 1

    cmake --build "$PQX_BUILD_DIR" --parallel "$(nproc)"
}


# Clean QNX build directory
pqx_clean() {
    rm -rf -- "${PQX_BUILD_DIR:?}" || return 1
    echo "QNX build directory cleaned."
}


# Transfer compiled binaries to Raspberry Pi
pqx_deploy() (
    shopt -s nullglob

    local binaries=()
    local file

    for file in "$PQX_BIN_DIR"/*; do
        if [[ -f "$file" && -x "$file" ]]; then
            binaries+=("$file")
        fi
    done

    if [[ ${#binaries[@]} -eq 0 ]]; then
        echo "No binaries found. Run pqx_build first."
        return 1
    fi

    ssh "$PQX_RPI_HOST" "mkdir -p '$PQX_RPI_REMOTE_DIR'" || return 1

    scp "${binaries[@]}" "$PQX_RPI_HOST:$PQX_RPI_REMOTE_DIR/"
)


# Connect to Raspberry Pi via SSH
pqx_ssh() {
    ssh "$PQX_RPI_HOST" "$@"
}


# Transfer files between host and Raspberry Pi
pqx_pull() {
    if [[ $# -ne 2 ]]; then
        echo "Usage: pqx_pull <remote_path> <local_path>"
        return 1
    fi

    scp -r "$PQX_RPI_HOST:$1" "$2"
}


# Upload files to Raspberry Pi
pqx_push() {
    if [[ $# -ne 2 ]]; then
        echo "Usage: pqx_push <local_path> <remote_path>"
        return 1
    fi

    scp -r "$1" "$PQX_RPI_HOST:$2"
}


# Display available commands
pqx_help() {
    cat <<'EOF'

Available commands:

  pqx_build                 Build QNX applications
  pqx_clean                 Remove QNX build directory
  pqx_deploy                Deploy binaries to Raspberry Pi
  pqx_ssh                   Connect to Raspberry Pi
  pqx_pull <src> <dst>      Download from Raspberry Pi
  pqx_push <src> <dst>      Upload to Raspberry Pi
  pqx_help                  Display available commands

EOF
}