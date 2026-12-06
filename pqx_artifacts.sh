if [[ -z "${PQX_ARTIFACTS_DIR:-}" ]]; then
    echo "Set PQX_ARTIFACTS_DIR first; load envsetup.sh." >&2
    return 1
fi

# Artifact entries are: local source, deployment-relative destination.
PQX_DEPLOY_ARTIFACTS=(
    "$PQX_ARTIFACTS_DIR/pqxrobotd" "pqxrobotd"
    "$PQX_ARTIFACTS_DIR/pqxtaskd" "pqxtaskd"
    "$PQX_ARTIFACTS_DIR/pqxctl" "pqxctl"
    "$PQX_ARTIFACTS_DIR/robot_client" "robot_client"
    "$PQX_ARTIFACTS_DIR/config/robotd.json" "config/robotd.json"
    "$PQX_ARTIFACTS_DIR/config/taskd.json" "config/taskd.json"
    "$PQX_ARTIFACTS_DIR/config/follower_arm.json" "config/follower_arm.json"
    "$PQX_ARTIFACTS_DIR/config/slm.xml" "slm.xml"
)

PQX_DEPLOY_DIRECTORIES=("state")
