#!/bin/bash

# Build all QNX applications
qnx_build() {
    cmake -S "$TARGET_DIR" \
          -B "$BUILD_DIR" \
          -DCMAKE_TOOLCHAIN_FILE="$TARGET_DIR/qnx.toolchain.cmake" \
          -DCMAKE_RUNTIME_OUTPUT_DIRECTORY="$BIN_DIR" \
          || return 1

    cmake --build "$BUILD_DIR" --parallel "$(nproc)"
}


# Clean QNX build directory
qnx_clean() {
    rm -rf -- "${BUILD_DIR:?}" || return 1
    echo "QNX build directory cleaned."
}


# Transfer compiled binaries to Raspberry Pi
qnx_deploy() (
    shopt -s nullglob

    local binaries=()
    local file

    for file in "$BIN_DIR"/*; do
        if [[ -f "$file" && -x "$file" ]]; then
            binaries+=("$file")
        fi
    done

    if [[ ${#binaries[@]} -eq 0 ]]; then
        echo "No binaries found. Run qnx_build first."
        return 1
    fi

    ssh "$RPI_HOST" "mkdir -p '$RPI_REMOTE_DIR'" || return 1

    scp "${binaries[@]}" "$RPI_HOST:$RPI_REMOTE_DIR/"
)


# Connect to Raspberry Pi via SSH
rpi_ssh() {
    ssh "$RPI_HOST" "$@"
}


# Transfer files between host and Raspberry Pi
rpi_pull() {
    if [[ $# -ne 2 ]]; then
        echo "Usage: rpi_pull <remote_path> <local_path>"
        return 1
    fi

    scp -r "$RPI_HOST:$1" "$2"
}


# Upload files to Raspberry Pi
rpi_push() {
    if [[ $# -ne 2 ]]; then
        echo "Usage: rpi_push <local_path> <remote_path>"
        return 1
    fi

    scp -r "$1" "$RPI_HOST:$2"
}


# Display available commands
qnx_help() {
    cat <<'EOF'

Available commands:

  qnx_build                 Build QNX applications
  qnx_clean                 Remove QNX build directory
  qnx_deploy                Deploy binaries to Raspberry Pi
  rpi_ssh                   Connect to Raspberry Pi
  rpi_pull <src> <dst>      Download from Raspberry Pi
  rpi_push <src> <dst>      Upload to Raspberry Pi
  qnx_help                  Display available commands

EOF
}