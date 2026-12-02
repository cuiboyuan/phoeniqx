# lerobot_qnx

## Setup
1. Activate python venv
2. Load QNX SDP environment (i.e. `source <QNX SDP Install Path>/qnxsdp-env.sh`)
3. Set the Raspberry Pi 5 host name and remote dir (i.e. where all the bins are pushed to), for example:
    ```
    export RPI_HOST="qnxuser@qnxpi.local"
    export RPI_REMOTE_DIR="qnx-apps"
    ```
4. Load the dev environment to get access to helper functions:
    ```
    source envsetup.sh
    ```

## Third-Party Software

This project incorporates the following third-party software:

| Component | License | Notes |
|---|---|---|
| [FTServo_Linux](https://github.com/ftservo/FTServo_Linux) | MIT | Vendored and modified for QNX compatibility |

The original license and documentation of local modifications are available in [`target/third_party/FTServo_Linux/`](target/third_party/FTServo_Linux/).