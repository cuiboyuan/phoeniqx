# PhoeniQX

**A fault-resilient robotics runtime for Physical AI on QNX.**

*Rise from crashes.*

PhoeniQX bridges AI-driven decision-making with reliable robot control through process-level fault isolation, automatic process recovery, and inference failover.

**[Watch Demo](https://www.youtube.com/watch?v=Cj0n1RNBGew) | [Devpost Project](https://devpost.com/software/phoeniqx)**


## Architecture

PhoeniQX consists of two main components: a robotics runtime running on a QNX target and an AI inference policy server running on a Linux or WSL host.

### Robotics Runtime

The QNX runtime consists of three applications: two persistent daemons and one command-line utility.

| Application | Responsibility |
|---|---|
| `pqxrobotd` | Controls robot hardware and executes actions |
| `pqxtaskd` | Manages tasks, acquires observations, and requests AI inference |
| `pqxctl` | Command-line utility for submitting and controlling tasks |

Users submit robot tasks through `pqxctl`, which forwards requests to `pqxtaskd`. The task management daemon captures camera frames, retrieves the current robot state, and sends these observations along with the task description to the AI policy server.

The policy server returns a sequence of predicted actions, which `pqxtaskd` forwards to `pqxrobotd` for execution.

The task management and robot control daemons are separated by design to provide **process-level fault isolation**. A crash in one daemon does not directly terminate the other, allowing the surviving daemon to remain operational while the failed daemon is recovered.

The runtime leverages native QNX facilities:

- **QNX message passing** for interprocess communication.
- **QNX Sensor Framework** for camera acquisition.
- **`devc-serusb`** for serial communication with the robot's servos.
- **System Launch and Monitor (SLM)** for process supervision and automatic recovery.

This architecture decouples AI inference and task management from hardware control, reducing the impact of individual process failures on the overall system.

### AI Policy Server

PhoeniQX provides a Python-based policy server that hosts AI models for robot action inference. The server can run locally on Linux/WSL or remotely on a GPU-enabled cloud platform.

Users can launch a policy server with a selected model through `host/run_policy_server.py`. PhoeniQX currently supports SmolVLA, G0.5, and MolmoAct2 model architectures, as well as an experimental LLM-based policy.

The policy server's IP address and port are specified in the configuration file for `pqxtaskd`.

#### Inference Failover and Failback

PhoeniQX supports an optional backup policy server to improve resilience against inference server and network failures. The primary and backup servers can host different AI models.

A typical deployment consists of:

- **Primary policy server:** A larger model hosted on a cloud platform with a powerful GPU.
- **Backup policy server:** A smaller model hosted locally on a consumer-grade GPU.

If inference on the primary server fails, `pqxtaskd` automatically switches to the backup server to continue the task. While operating with the backup server, `pqxtaskd` periodically checks the availability of the primary server and automatically switches back once it becomes available again.

This mechanism combines the computational capabilities of cloud-based AI inference with the availability of local inference, reducing dependence on a single inference server or network connection.

## Repository Structure

```text
phoeniqx/
├── host/       # AI policy servers and inference implementations
├── target/     # QNX runtime, hardware interfaces, and IPC
├── script/     # Development, build, and deployment scripts
├── docs/       # Setup, build, and usage documentation
├── README.md
└── LICENSE
```

## Requirements

### Hardware

- Raspberry Pi 5
- [SO-101 robot arm](https://github.com/TheRobotStudio/SO-ARM100)
- Two 32 × 32 mm USB camera modules (overhead and wrist)
- [Overhead camera mount for SO-101](https://github.com/TheRobotStudio/SO-ARM100/blob/main/Optional/Overhead_Cam_Mount_32x32_UVC_Module/README.md)
- NVIDIA GPU-enabled inference host (local or cloud)

### Software

- QNX OS 8.0 ([Quick Start Target Image for Raspberry Pi 5](https://www.qnx.com/developers/docs/qnxeverywhere/com.qnx.doc.target_images/topic/qsti/intro.html))
- QNX Software Development Platform (SDP) 8.0
- QNX SDP 8.0, including the QNX C++ toolchain (C++17)
    - The CMake toolchain file for QNX cross-compilation is included in the repository (`target/qnx.toolchain.cmake`).
- Linux or Windows Subsystem for Linux (WSL)
- CMake 3.16 or later
- Python, PyTorch, and LeRobot

## Getting Started

See the [Getting Started Guide](docs/getting_started.md) for instructions on environment setup, hardware configuration, building and deploying PhoeniQX to QNX, and running robot tasks.

## Third-Party Software

This project incorporates the following third-party software:

| Component | License | Notes |
|---|---|---|
| [FTServo_Linux](https://github.com/ftservo/FTServo_Linux) | MIT | Vendored and modified for QNX compatibility |
| [nlohmann/json](https://github.com/nlohmann/json) | MIT | Vendored as a single-header library without modifications |

The original license files are retained in their respective directories under [`target/third_party/`](target/third_party/).

Local modifications to FTServo_Linux are documented in [`README.qnx.md`](target/third_party/FTServo_Linux/README.qnx.md).

AI inference is powered by [LeRobot](https://github.com/huggingface/lerobot) and compatible pretrained policy checkpoints, subject to their respective licenses.

## License

PhoeniQX is licensed under the [MIT License](LICENSE).
