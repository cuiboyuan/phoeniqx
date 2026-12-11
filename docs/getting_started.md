# Getting Started

This guide walks through the steps required to set up, build, deploy, and run PhoeniQX.

## Development Environment

PhoeniQX operates across three environments:

- **Development host (Linux/WSL):** Builds and deploys the QNX robotics runtime.
- **QNX target (Raspberry Pi 5):** Runs the robotics runtime and communicates with the robot hardware.
- **Inference host (Linux/WSL):** Runs the AI policy server on a local or cloud-based GPU.

The development host and inference host may be the same machine.

## Setup and Usage

Follow the guides below in order to get started with PhoeniQX.

1. [Hardware and Software Setup](setup.md) — Prepare the robot hardware, install dependencies, and configure the QNX target.
2. [Build and Deployment](build_and_deploy.md) — Configure, cross-compile, and deploy the robotics runtime.
3. [Running PhoeniQX](usage.md) — Start the policy servers, launch the robotics runtime, execute robot tasks, and monitor runtime logs.

---

[Back to README](../README.md)