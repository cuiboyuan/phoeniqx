#!/bin/bash

# Build all QNX applications
pqx_build() {
    if [[ -z "${PQX_ARTIFACTS_DIR:-}" ]]; then
        echo "Set PQX_ARTIFACTS_DIR first; load envsetup.sh." >&2
        return 1
    fi

    cmake -S "$PQX_TARGET_DIR" \
          -B "$PQX_BUILD_DIR" \
          -DCMAKE_TOOLCHAIN_FILE="$PQX_TARGET_DIR/qnx.toolchain.cmake" \
          -DCMAKE_RUNTIME_OUTPUT_DIRECTORY="$PQX_BIN_DIR" \
          || return 1

    cmake --build "$PQX_BUILD_DIR" --parallel "$(nproc)" \
          || return 1

    cmake --install "$PQX_BUILD_DIR" --prefix "$PQX_ARTIFACTS_DIR"
}


# Clean QNX build directory
pqx_clean() {
    rm -rf -- "${PQX_BUILD_DIR:?}" || return 1
    echo "QNX build directory cleaned."
}


# Transfer the artifacts declared in pqx_artifacts.sh to Raspberry Pi.
pqx_deploy() (
    local -a PQX_DEPLOY_ARTIFACTS=() PQX_DEPLOY_DIRECTORIES=()
    local i source destination directory
    local remote_dir remote_root mkdir_command

    if [[ -z "${PQX_RPI_HOST:-}" || -z "${PQX_RPI_REMOTE_DIR:-}" ]]; then
        echo "Set PQX_RPI_HOST and PQX_RPI_REMOTE_DIR first." >&2
        return 1
    fi
    if [[ -z "${PQX_PROJECT_ROOT:-}" || ! -r "$PQX_PROJECT_ROOT/pqx_artifacts.sh" ]]; then
        echo "Cannot read pqx_artifacts.sh. Load envsetup.sh first." >&2
        return 1
    fi
    if ! source "$PQX_PROJECT_ROOT/pqx_artifacts.sh"; then
        echo "Cannot load deployment artifact manifest." >&2
        return 1
    fi
    if (( ${#PQX_DEPLOY_ARTIFACTS[@]} == 0 || ${#PQX_DEPLOY_ARTIFACTS[@]} % 2 != 0 )); then
        echo "Invalid deployment artifact manifest." >&2
        return 1
    fi
    for ((i = 0; i < ${#PQX_DEPLOY_ARTIFACTS[@]}; i += 2)); do
        source=${PQX_DEPLOY_ARTIFACTS[i]}
        destination=${PQX_DEPLOY_ARTIFACTS[i+1]}
        if [[ ! -f "$source" || ! -r "$source" ]]; then
            echo "Missing or invalid deployment artifact: $source" >&2
            return 1
        fi
        if [[ -z "$destination" || "$destination" == /* || "$destination" == */ ||
              "/$destination/" == *"/../"* || "$destination" == *$'\n'* ]]; then
            echo "Invalid deployment destination: $destination" >&2
            return 1
        fi
        directory=${destination%/*}
        [[ "$directory" == "$destination" ]] && directory=.
        PQX_DEPLOY_DIRECTORIES+=("$directory")
    done
    for directory in "${PQX_DEPLOY_DIRECTORIES[@]}"; do
        if [[ -z "$directory" || "$directory" == /* ||
              "/$directory/" == *"/../"* || "$directory" == *$'\n'* ]]; then
            echo "Invalid deployment directory: $directory" >&2
            return 1
        fi
    done

    remote_dir=${PQX_RPI_REMOTE_DIR//\'/\'\\\'\'}
    remote_root=$(ssh "$PQX_RPI_HOST" \
        "mkdir -p '$remote_dir' && cd '$remote_dir' && pwd -P") || {
            echo "Cannot create or resolve the remote deployment directory." >&2
            return 1
        }
    if [[ -z "$remote_root" || "$remote_root" == *$'\n'* ||
          "$remote_root" == *'"'* || "$remote_root" == *'\'* ]]; then
        echo "Cannot determine remote deployment directory." >&2
        return 1
    fi
    mkdir_command="mkdir -p"
    for directory in "${PQX_DEPLOY_DIRECTORIES[@]}"; do
        remote_dir="$remote_root/$directory"
        remote_dir=${remote_dir//\'/\'\\\'\'}
        mkdir_command+=" '$remote_dir'"
    done
    ssh "$PQX_RPI_HOST" "$mkdir_command" || {
        echo "Cannot create remote artifact directories." >&2
        return 1
    }
    for ((i = 0; i < ${#PQX_DEPLOY_ARTIFACTS[@]}; i += 2)); do
        source=${PQX_DEPLOY_ARTIFACTS[i]}
        destination=${PQX_DEPLOY_ARTIFACTS[i+1]}
        scp "$source" "$PQX_RPI_HOST:$PQX_RPI_REMOTE_DIR/$destination" || {
            echo "Failed to deploy artifact: $source" >&2
            return 1
        }
    done
    echo "Deployed to $remote_root."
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