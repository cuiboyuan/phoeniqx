# Hardware and Software Setup

This guide covers hardware preparation, dependency installation, and configuration of the QNX target.

## Hardware Preparation

### Assemble the Robot and Cameras

1. Follow the [SO-101 assembly guide](https://github.com/TheRobotStudio/SO-ARM100) to purchase or assemble an SO-101 follower arm with a wrist-mounted camera.
2. Follow the [overhead camera mount guide](https://github.com/TheRobotStudio/SO-ARM100/blob/main/Optional/Overhead_Cam_Mount_32x32_UVC_Module/README.md) to assemble and install the overhead camera stand.

For optimal inference performance, the camera placement should resemble the training setup of the selected AI policy checkpoint.

### Prepare the Raspberry Pi 5

1. Obtain a Raspberry Pi 5 with a compatible power supply, cooling solution, and microSD card. This project was developed using the [CanaKit Raspberry Pi 5 Starter Kit](https://www.canakit.com/canakit-raspberry-pi-5-starter-kit-turbine-black.html).
2. Follow the [QNX Quick Start Target Image (QSTI) installation guide](https://www.qnx.com/developers/docs/qnxeverywhere/com.qnx.doc.target_images/topic/qsti/install.html) to install QNX OS 8.0 on the Raspberry Pi 5.

If the Raspberry Pi will connect to the network via Wi-Fi rather than Ethernet, follow the [Wi-Fi configuration instructions](#configure-wi-fi) before booting the Raspberry Pi.

### Calibrate the SO-101

Before running PhoeniQX, the SO-101 follower arm must be calibrated.

1. Follow the [LeRobot SO-101 calibration instructions](https://huggingface.co/docs/lerobot/main/en/so101#calibrate) to calibrate the follower arm on a Linux/WSL host.
2. Locate the generated calibration JSON file. By default, it is stored under:

   ```text
   ~/.cache/huggingface/lerobot/calibration/robots/so_follower/
   ```

   If the `HF_HOME` environment variable is set, the calibration directory is typically located under:

   ```text
   $HF_HOME/lerobot/calibration/robots/so_follower/
   ```

3. Copy the calibration JSON file to an accessible location on the development host.

The calibration file contains servo offsets and joint movement ranges required by PhoeniQX to correctly interpret and execute robot joint commands. It will be included in the deployment artifacts during the build process.

### Connect the Hardware

Once the SO-101, overhead camera stand, and Raspberry Pi 5 are prepared, connect the following devices to the Raspberry Pi via USB:

- SO-101 follower arm motor control board
- Overhead camera
- Wrist camera

Connect the SO-101 to its dedicated power supply.

## Software Setup

### Install Linux Dependencies

On the Linux/WSL development host, install the required development tools:

```bash
sudo apt update
sudo apt install git cmake build-essential \
    openssh-client python3 python3-venv python3-pip
```

PhoeniQX requires CMake 3.16 or later.

### Install QNX SDP 8.0 and Dependencies

On the development host:

1. Download and install the [QNX Software Center](https://www.qnx.com/download/).
2. Open the QNX Software Center and install QNX Software Development Platform (SDP) 8.0.
3. Select the SDP 8.0 installation and navigate to the **Available** tab.
4. Locate and install the following Sensor Framework packages:

   | Package | Package ID |
   |---|---|
   | Sensor Framework Base | `com.qnx.qnx800.target.sf.base` |
   | Sensor Framework Camera API | `com.qnx.qnx800.target.sf.camapi` |

These packages are required because PhoeniQX uses the QNX Camera API to acquire images from the overhead and wrist cameras.

Source the QNX SDP environment script:

```bash
source ~/qnx800/qnxsdp-env.sh
```

Adjust the path if QNX SDP was installed in a different directory.

Verify that the required Camera API header and library are installed:

```bash
find "$QNX_TARGET/usr/include" -name camera_api.h
find "$QNX_TARGET/aarch64le" -name 'libcamapi*'
```

### Clone the Repository

On the development host:

```bash
git clone https://github.com/cuiboyuan/phoeniqx.git
cd phoeniqx
```

Unless otherwise specified, subsequent development host commands should be executed from the repository root.

### Install Python Dependencies

On each inference host, clone the PhoeniQX repository if it is not already available.

From the repository root, create and activate a Python virtual environment:

```bash
python3 -m venv .venv
source .venv/bin/activate
```

Install the policy server dependencies:

```bash
python -m pip install --upgrade pip
python -m pip install -r host/requirements.txt
```

Verify that PyTorch can access the NVIDIA GPU:

```bash
python -c "import torch; print(torch.cuda.is_available())"
```

The expected output for a CUDA-enabled inference host is:

```text
True
```

Depending on the GPU and selected AI policy, additional CUDA-compatible dependencies may be required.

### Configure Network Connectivity

The Raspberry Pi 5 can connect to the local network using Ethernet or Wi-Fi.

The development host must be able to access the QNX target via SSH, and the QNX target must be able to reach the configured AI policy servers.

#### Configure Wi-Fi

After flashing the QNX Quick Start Target Image onto the microSD card:

1. Reconnect the microSD card to your computer.
2. Open the FAT32 boot partition.
3. Locate the `wpa_supplicant.conf` file. Create the file if it does not already exist.
4. Add the following network configuration:

   ```text
   network={
       ssid="YOUR_WIFI_SSID"
       key_mgmt=WPA-PSK
       psk="YOUR_WIFI_PASSWORD"
   }
   ```

5. Replace the SSID and password with your Wi-Fi network credentials.
6. Safely eject the microSD card, insert it into the Raspberry Pi, and boot the system.

For more information, refer to the Wi-Fi section of the [QNX QSTI installation guide](https://www.qnx.com/developers/docs/qnxeverywhere/com.qnx.doc.target_images/topic/qsti/install.html).

#### Verify Network Connectivity

On the QNX target, inspect the network interfaces and their assigned IP addresses:

```sh
ifconfig
```

On the development host, verify connectivity to the Raspberry Pi:

```bash
ping -c 1 qnxpi.local
```

Connect to the Raspberry Pi via SSH:

```bash
ssh qnxuser@qnxpi.local
```

If `qnxpi.local` cannot be resolved reliably, use the Raspberry Pi's IP address directly.

### Configure SSH Key Authentication

SSH key authentication is recommended to simplify deployment and remote operation.

On the development host, generate an SSH key if you do not already have one:

```bash
ssh-keygen -t ed25519
```

Copy the public key to the QNX target:

```bash
cat ~/.ssh/id_ed25519.pub | ssh qnxuser@qnxpi.local \
    'umask 077; mkdir -p ~/.ssh; cat >> ~/.ssh/authorized_keys'
```

Add the following entry to `~/.ssh/config` on the development host:

```text
Host qnxpi
    HostName qnxpi.local
    User qnxuser
    IdentityFile ~/.ssh/id_ed25519
    IdentitiesOnly yes
```

Set the appropriate file permissions:

```bash
chmod 600 ~/.ssh/config
```

Verify that SSH key authentication works:

```bash
ssh qnxpi
```

If hostname resolution is unreliable, replace `qnxpi.local` with the Raspberry Pi's IP address in the SSH configuration.

### Configure the Cameras

<!-- TODO: Document Sensor Framework configuration and camera identification. -->

### Install the USB Serial Driver (If Required)

PhoeniQX uses the QNX `devc-serusb` driver to communicate with the SO-101 motor control board.

Depending on the version of the Raspberry Pi Quick Start Target Image, this driver may not be included by default.

#### Check Whether the Driver Is Installed

On the QNX target:

```sh
which devc-serusb
```

If the driver is already available, skip the installation steps below.

#### Locate the Driver Binary

On the development host, source the QNX SDP environment:

```bash
source ~/qnx800/qnxsdp-env.sh
```

Search for the AArch64 version of the driver:

```bash
find "$QNX_TARGET/aarch64le" -name devc-serusb
```

The expected location is:

```text
$QNX_TARGET/aarch64le/sbin/devc-serusb
```

For a default SDP installation, this corresponds to:

```text
~/qnx800/target/qnx/aarch64le/sbin/devc-serusb
```

If the binary is not found:

1. Open the QNX Software Center.
2. Select your SDP 8.0 installation.
3. Locate the USB serial driver package using the available package search and package contents.
4. Install the package containing the AArch64 version of `devc-serusb`.
5. Repeat the search command above.

#### Transfer the Driver to the Raspberry Pi

On the development host:

```bash
scp "$QNX_TARGET/aarch64le/sbin/devc-serusb" \
    qnxpi:/tmp/devc-serusb
```

Adjust the source path if the binary was found in a different location.

Connect to the QNX target:

```bash
ssh qnxpi
```

Install the driver:

```sh
sudo cp /tmp/devc-serusb /sbin/devc-serusb
sudo chmod 755 /sbin/devc-serusb
```

If `/sbin` is read-only, install the binary in a persistent, writable directory instead and update the PhoeniQX SLM configuration accordingly.

Verify that the driver is available:

```sh
which devc-serusb
```

#### Verify USB Serial Communication

Ensure that the SO-101 motor control board is connected to the Raspberry Pi.

Check that the USB stack is running:

```sh
pidin ar | grep io-usb-otg
```

If `devc-serusb` is not already running, start it:

```sh
sudo devc-serusb
```

Check whether the USB serial device has been created:

```sh
ls /dev/serusb*
```

The serial device used by this project is typically:

```text
/dev/serusb1
```

The actual device path may differ depending on the connected USB devices.

Refer to the [QNX devc-serusb documentation](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/d/devc-serusb.html) for more information.

---

[Back to Getting Started](getting_started.md) | Next: [Build and Deployment](build_and_deploy.md)