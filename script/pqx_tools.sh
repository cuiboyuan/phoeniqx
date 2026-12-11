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
    if [[ -z "${PQX_PROJECT_ROOT:-}" || ! -r "$PQX_PROJECT_ROOT/script/pqx_artifacts.sh" ]]; then
        echo "Cannot read pqx_artifacts.sh. Load envsetup.sh first." >&2
        return 1
    fi
    if ! source "$PQX_PROJECT_ROOT/script/pqx_artifacts.sh"; then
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

# Follow the QNX system log.
pqx_log() {
    local arg command="sudo slog2info -w"
    if [[ -z "${PQX_RPI_HOST:-}" ]]; then
        echo "Set PQX_RPI_HOST first." >&2
        return 1
    fi
    for arg in "$@"; do
        arg=${arg//\'/\'\\\'\'}
        command+=" '$arg'"
    done
    ssh -t "$PQX_RPI_HOST" "$command"
}


_pqx_slm() {
    local remote_dir script
    if [[ -z "${PQX_RPI_HOST:-}" || -z "${PQX_RPI_REMOTE_DIR:-}" ]]; then
        echo "Set PQX_RPI_HOST and PQX_RPI_REMOTE_DIR first." >&2
        return 1
    fi
    remote_dir=${PQX_RPI_REMOTE_DIR//\'/\'\\\'\'}
    script=$(cat <<'EOF'
action=$1
remote_dir=$2
lock=$HOME/.pqx-slm-pqx
endpoint=/dev/slm-pqx

if [ "$action" = launch ]; then
    if [ ! -r "$remote_dir/slm.xml" ]; then
        echo "Cannot read $remote_dir/slm.xml." >&2
        exit 1
    fi
    if ! mkdir "$lock"; then
        echo "SLM is already launched or $lock needs inspection." >&2
        exit 1
    fi
    if [ -e "$endpoint" ]; then
        rmdir "$lock"
        echo "$endpoint is already in use." >&2
        exit 1
    fi
    nohup slm -a -n "$endpoint" -V "$remote_dir/slm.xml" \
        </dev/null >"$remote_dir/slm.log" 2>&1 &
    pid=$!
    if ! printf '%s\n' "$pid" > "$lock/pid"; then
        kill "$pid"
        echo "Cannot record SLM PID; inspect $lock." >&2
        exit 1
    fi
    count=0
    while [ "$count" -lt 10 ]; do
        if ! kill -0 "$pid" 2>/dev/null; then
            rm -f "$lock/pid"
            rmdir "$lock"
            echo "SLM exited during startup; inspect $remote_dir/slm.log." >&2
            exit 1
        fi
        if [ -e "$endpoint" ]; then
            echo "SLM launched (PID $pid); output: $remote_dir/slm.log"
            exit 0
        fi
        sleep 1
        count=$((count + 1))
    done
    echo "SLM did not become ready; inspect $remote_dir/slm.log and use pqx_term." >&2
    exit 1
fi

if [ ! -r "$lock/pid" ]; then
    echo "No recorded SLM process; inspect $lock." >&2
    exit 1
fi
if ! mkdir "$lock/terminating"; then
    echo "SLM termination is already in progress; inspect $lock." >&2
    exit 1
fi
trap 'rmdir "$lock/terminating" 2>/dev/null' 0
IFS= read -r pid < "$lock/pid"
case $pid in
    ''|*[!0-9]*|0) echo "Invalid SLM PID in $lock/pid." >&2; exit 1 ;;
esac
if ! args=$(pidin -p "$pid" -F '%A'); then
    echo "Cannot inspect SLM PID $pid." >&2
    exit 1
fi
if ! printf '%s\n' "$args" | grep -Eq '(^|[[:space:]/])slm[[:space:]]+-a[[:space:]]+-n[[:space:]]+/dev/slm-pqx[[:space:]]+-V([[:space:]]|$)'; then
    echo "PID $pid is not the recorded PhoeniQX SLM; inspect $lock." >&2
    exit 1
fi
if ! kill "$pid"; then
    echo "Cannot terminate SLM PID $pid." >&2
    exit 1
fi
count=0
while kill -0 "$pid" 2>/dev/null || [ -e "$endpoint" ]; do
    if [ "$count" -ge 10 ]; then
        echo "SLM termination not confirmed; inspect PID $pid and $lock." >&2
        exit 1
    fi
    sleep 1
    count=$((count + 1))
done
rm "$lock/pid" && rmdir "$lock/terminating" && rmdir "$lock" || exit 1
echo "SLM terminated."
EOF
    ) || return 1
    script=${script//\'/\'\\\'\'}
    ssh -t "$PQX_RPI_HOST" "sudo sh -c '$script' sh '$1' '$remote_dir'"
}


pqx_launch() {
    _pqx_slm launch
}


pqx_term() {
    _pqx_slm term
}


# Start a 60-second task on the Raspberry Pi.
pqx_task() {
    local remote_dir task
    if [[ $# -ne 1 || -z "$1" ]]; then
        echo "Usage: pqx_task <task>" >&2
        return 1
    fi
    if [[ -z "${PQX_RPI_HOST:-}" || -z "${PQX_RPI_REMOTE_DIR:-}" ]]; then
        echo "Set PQX_RPI_HOST and PQX_RPI_REMOTE_DIR first." >&2
        return 1
    fi
    remote_dir=${PQX_RPI_REMOTE_DIR//\'/\'\\\'\'}
    task=${1//\'/\'\\\'\'}
    ssh -t "$PQX_RPI_HOST" \
        "cd '$remote_dir' && sudo ./pqxctl start --task '$task' --duration 60"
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
  pqx_log [args...]         Follow the QNX system log (pass args to slog2info)
  pqx_launch                Launch SLM on Raspberry Pi
  pqx_term                  Terminate the SLM launched by pqx_launch
  pqx_task <task>           Start a 60-second task on Raspberry Pi
  pqx_pull <src> <dst>      Download from Raspberry Pi
  pqx_push <src> <dst>      Upload to Raspberry Pi
  pqx_help                  Display available commands

EOF
}