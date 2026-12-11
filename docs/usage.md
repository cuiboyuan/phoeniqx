# Running PhoeniQX

This guide covers launching the AI policy servers and QNX robotics runtime, submitting robot tasks, monitoring logs, and shutting down the runtime.

Before proceeding, ensure that the [Hardware and Software Setup](setup.md) and [Build and Deployment](build_and_deploy.md) steps have been completed.

## Start the Policy Servers

### Start the Primary Policy Server

On the inference host, navigate to the repository root and activate the Python virtual environment:

```bash
source .venv/bin/activate
```

Start the policy server with the desired policy type and model checkpoint:

```bash
python -u host/run_policy_server.py \
    --policy-type smolvla \
    --model "<checkpoint>" \
    --port 8000
```

Replace `<checkpoint>` with a compatible Hugging Face checkpoint ID or local checkpoint path.

PhoeniQX supports the following policy implementations:

| Model Architecture | `--policy-type` |
|---|---|
| SmolVLA | `smolvla` |
| MolmoAct2 | `smolvla` |
| G0.5 | `g05` |
| LLM-based policy (experimental) | `llm` |

For example, to start a MolmoAct2 policy server:

```bash
python -u host/run_policy_server.py \
    --policy-type smolvla \
    --model lerobot/MolmoAct2-SO100_101-LeRobot \
    --port 8000
```

For the experimental LLM-based policy, configure the `OPENAI_API_KEY` environment variable before launching the server.

The selected checkpoint must be compatible with the SO-101 robot and the available camera observations.

Ensure that the server's IP address and port match the primary policy server configuration specified during [PhoeniQX configuration](build_and_deploy.md#configure-the-policy-servers).

To display all available command-line arguments:

```bash
python host/run_policy_server.py --help
```

### Start the Backup Policy Server (Optional)

On the backup inference host, follow the same procedure using a compatible checkpoint.

If both policy servers run on the same machine, use a different port for the backup server:

```bash
python -u host/run_policy_server.py \
    --policy-type smolvla \
    --model "<checkpoint>" \
    --port 8001
```

Ensure that the IP address and port match the backup policy server configuration specified when building PhoeniQX.

The backup policy server may use a different AI model from the primary policy server.

### Verify Policy Server Connectivity

Before launching the robotics runtime, verify that the QNX target can reach the policy server.

On the QNX target:

```sh
curl http://192.168.1.100:8000/health
```

Replace the example IP address and port with the configured primary policy server endpoint.

A successful response contains a status of `ready` and the policy name.

Repeat this check for the backup server if one is running.

For cloud-hosted inference servers, ensure that the configured endpoint is reachable from the QNX target. An SSH tunnel is recommended when accessing a remote policy server over an untrusted network.

## Operate the Robotics Runtime

### Launch the Robotics Runtime

Connect to the QNX target from the development host:

```bash
pqx_ssh
```

On the QNX target, navigate to the deployment directory:

```sh
cd /data/home/qnxuser/phoeniqx
```

Adjust the path if a different deployment directory was specified during configuration.

Launch the QNX System Launch and Monitor (SLM):

```sh
sudo slm -a -n /dev/slm-pqx -V ./slm.xml
```

SLM uses the deployed configuration file to launch and supervise the PhoeniQX runtime components, providing automatic process recovery.

If SLM remains attached to the terminal, open a separate SSH session for subsequent commands.

Verify that the PhoeniQX daemons are running:

```sh
pidin ar | grep pqx
```

Both `pqxrobotd` and `pqxtaskd` should be running before a task is submitted.

### Submit a Robot Task

Before submitting a task, ensure that the robot's workspace is clear and that the robot's power supply can be disconnected quickly if necessary.

On the QNX target, from the deployment directory:

```sh
sudo ./pqxctl start \
    --task "Pick up the cube" \
    --duration 30
```

The arguments are:

- `--task`: Natural-language instruction describing the task.
- `--duration`: Maximum task duration in seconds.

Alternatively, submit a task directly from the development host:

```bash
pqx_task "Pick up the cube"
```

The `pqx_task` helper uses a task duration of 60 seconds.

Task execution performance depends on the selected AI policy, checkpoint, camera placement, and physical environment.

### Stop a Robot Task

On the QNX target, from the deployment directory:

```sh
sudo ./pqxctl stop
```

During normal operation, the robot stops executing the current task and returns to its starting position.

**Warning:** PhoeniQX does not currently implement collision avoidance. Ensure that the return path is unobstructed. The stop command is not an emergency stop and may initiate additional robot motion.

## Monitoring and Shutdown

### Monitor Runtime Logs

PhoeniQX uses the QNX system logging facility for runtime logging.

On the QNX target, follow PhoeniQX-related logs:

```sh
sudo slog2info -w | grep pqx
```

To follow all system logs:

```sh
sudo slog2info -w
```

The AI policy server logs inference requests, observations, and inference latency in its own terminal.

Captured camera frames are saved under the `runs/` directory on the inference host.

### Shut Down the Robotics Runtime

Stop any active robot task and wait until the robot has finished moving.

On the QNX target, stop the SLM-managed components:

```sh
sudo slmctl -n /dev/slm-pqx "stop all"
```

Identify the PhoeniQX SLM process:

```sh
pidin ar | grep slm-pqx
```

Terminate the corresponding SLM process using its process ID:

```sh
sudo kill <PID>
```

Replace `<PID>` with the process ID of the PhoeniQX SLM instance.

Verify that the PhoeniQX daemons are no longer running:

```sh
pidin ar | grep pqx
```

The policy servers can then be stopped using `Ctrl+C` in their respective terminals.

## Development Utilities

### Standalone Robot Client

`robot_client` is a standalone application retained for development and debugging. It captures camera frames, reads the robot's joint positions, requests policy inference, and optionally executes the returned actions within a single process.

Unlike the PhoeniQX runtime, it does not provide process-level fault isolation or automatic process recovery.

Before running `robot_client`, ensure that the required hardware drivers and policy server are running, and that `pqxrobotd` and `pqxtaskd` are stopped to avoid hardware access conflicts.

From the PhoeniQX deployment directory on the QNX target, run:

```bash
./robot_client \
    --task "Pick up the cube" \
    --overhead-camera-id 5 \
    --wrist-camera-id 8 \
    --policy-server-ip <SERVER_IP> \
    --policy-server-port 8000 \
    --calibration-config config/follower_arm.json \
    --robot-usb-port /dev/serusb1 \
    --joint-units degrees \
    --fps 10 \
    --execution-horizon 10 \
    --duration 30
```

By default, the client prints the inference latency and returned actions without executing them. To enable robot motion, append `--execute` to the command.

Ensure that the camera IDs, serial device, camera orientation, and joint units match your hardware setup and policy configuration before enabling motion.

To view all available command-line options, run:

```bash
./robot_client --help
```

The standalone client is not required for normal PhoeniQX operation.

---

[Previous: Build and Deployment](build_and_deploy.md) | [Getting Started](getting_started.md)