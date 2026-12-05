# PhoeniQX

A fault-resilient robotics runtime for Physical AI on QNX, designed to rise again after failure.

PhoeniQX bridges probabilistic AI inference with predictable robot control through process-level fault isolation, automatic process recovery, and inference failover.

## Setup
1. Activate python venv
2. Load QNX SDP environment (i.e. `source <QNX SDP Install Path>/qnxsdp-env.sh`)
3. Set the Raspberry Pi 5 host name and remote dir (i.e. where all the bins are pushed to), for example:
    ```
    export PQX_RPI_HOST="qnxuser@qnxpi.local"
    export PQX_RPI_REMOTE_DIR="phoeniqx"
    ```
    - Recommend to replace qnxpi.local with actual IP of the Raspberry Pi. The hostname resolution sometimes doesn't work.
    - Can use `ping -c 1 qnxpi.local` to check Raspberry Pi IP.
4. Load the dev environment to get access to helper functions:
    ```
    source envsetup.sh
    ```
    This exports `PQX_PROJECT_ROOT`, `PQX_TARGET_DIR`,
    `PQX_BUILD_DIR`, and `PQX_BIN_DIR`.

## Device setup

1. SSH key:
on WSL, generate SSH key:
```
ssh-keygen -t ed25519
```
Copy public key to Raspberry Pi:
```
cat ~/.ssh/id_ed25519.pub | ssh qnxuser@qnxpi.local \
    'umask 077; mkdir -p ~/.ssh; cat >> ~/.ssh/authorized_keys'
```
Add these to ~/.ssh/config on WSL:
```
Host qnxpi
    HostName qnxpi.local
    User qnxuser
    IdentityFile ~/.ssh/id_ed25519
    IdentitiesOnly yes
```
And set proper permission on WSL: `chmod 600 ~/.ssh/config`

2. Check if USB serial driver is running correctly.
    - If not, start it in QNX shell: `sudo devc-serusb &`

## Third-Party Software

This project incorporates the following third-party software:

| Component | License | Notes |
|---|---|---|
| [FTServo_Linux](https://github.com/ftservo/FTServo_Linux) | MIT | Vendored and modified for QNX compatibility |
| [nlohmann/json](https://github.com/nlohmann/json) | MIT | Vendored as a single-header library without modifications |

The original license files are retained in their respective
directories under [`target/third_party/`](target/third_party/).

Local modifications to FTServo_Linux are documented in
[`README.qnx.md`](target/third_party/FTServo_Linux/README.qnx.md).
