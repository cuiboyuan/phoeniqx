# Build and Deployment

This guide covers the configuration, cross-compilation, and deployment of the PhoeniQX robotics runtime to the QNX target.

Before proceeding, complete the [Hardware and Software Setup](setup.md) guide.

All commands in this guide should be executed on the Linux/WSL development host unless otherwise specified.

## PhoeniQX Configuration

### Initialize the QNX Development Environment

Source the QNX SDP environment script:

```bash
source ~/qnx800/qnxsdp-env.sh
```

Adjust the path if QNX SDP was installed in a different directory.

### Configure the QNX Target

Specify the SSH destination and deployment directory:

```bash
export PQX_RPI_HOST="qnxpi"
export PQX_RPI_REMOTE_DIR="/data/home/qnxuser/phoeniqx"
```

If you did not configure an SSH alias, specify the SSH destination directly:

```bash
export PQX_RPI_HOST="qnxuser@qnxpi.local"
```

Using the Raspberry Pi's IP address instead of `qnxpi.local` is recommended if hostname resolution is unreliable.

`PQX_RPI_REMOTE_DIR` must be an absolute path on the QNX target.

### Configure the Policy Servers

Specify the IP addresses and ports of the primary and backup AI policy servers.

For example:

```bash
export PQX_PRIMARY_POLICY_SERVER_IP="192.168.1.100"
export PQX_PRIMARY_POLICY_SERVER_PORT="8000"

export PQX_BACKUP_POLICY_SERVER_IP="192.168.1.101"
export PQX_BACKUP_POLICY_SERVER_PORT="8000"
```

Replace the example IP addresses and ports with the actual endpoints reachable from the QNX target.

The primary and backup policy servers may run on different machines and use different AI models.

If both policy servers run on the same machine, assign them different ports.

Although running a backup policy server is optional, the current build configuration requires all four environment variables to be defined.

### Configure Robot Calibration

Specify the path to the SO-101 calibration JSON file obtained during [robot calibration](setup.md#calibrate-the-so-101):

```bash
export PQX_CALIBRATION_CONFIG="$HOME/calibration/follower_arm.json"
```

Replace the example path with the actual location of your calibration file.

### Configure the Robot Serial Device

Specify the USB serial device used by the SO-101 motor control board:

```bash
export PQX_ROBOT_USB_PORT="/dev/serusb1"
```

Adjust the device path if your robot uses a different serial device.

The default value is `/dev/serusb1` if this environment variable is not set.

Refer to [Verify USB Serial Communication](setup.md#verify-usb-serial-communication) for instructions on identifying the serial device.

### Initialize the PhoeniQX Development Environment

From the repository root:

```bash
source script/envsetup.sh
```

This initializes the project environment and loads the PhoeniQX development utilities.

To display the available development commands:

```bash
pqx_help
```

## Build and Deployment

### Build the Robotics Runtime

Build the QNX robotics runtime:

```bash
pqx_build
```

This command:

- Cross-compiles the QNX applications.
- Generates configuration files using the specified environment variables.
- Prepares the deployment artifacts, including the robot calibration file and SLM configuration.

The generated artifacts are located in:

```text
target/build/artifacts/
```

To perform a clean build:

```bash
pqx_clean
pqx_build
```

If you modify the environment variables or configuration templates, rebuild the project before deploying it.

### Deploy to the QNX Target

Deploy the generated artifacts to the Raspberry Pi:

```bash
pqx_deploy
```

This transfers the runtime executables, generated configuration files, calibration file, and SLM configuration to `PQX_RPI_REMOTE_DIR` on the QNX target.

The deployed directory contains:

```text
phoeniqx/
├── pqxrobotd
├── pqxtaskd
├── pqxctl
├── robot_client
├── slm.xml
├── config/
│   ├── robotd.json
│   ├── taskd.json
│   └── follower_arm.json
└── state/
```

To connect to the QNX target:

```bash
pqx_ssh
```

**Note:** Stop the running PhoeniQX runtime before redeploying updated executables or configuration files. Refer to [Shut Down the Robotics Runtime](usage.md#shut-down-the-robotics-runtime) for instructions.

---

[Previous: Hardware and Software Setup](setup.md) | [Getting Started](getting_started.md) | Next: [Running PhoeniQX](usage.md)