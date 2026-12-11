
import argparse
import json
import time
import uuid

import requests


JOINT_NAMES = (
    "shoulder_pan",
    "shoulder_lift",
    "elbow_flex",
    "wrist_flex",
    "wrist_roll",
    "gripper",
)


def generate_frame(width, height, brightness=128):
    # Generate a plain gray YUYV image.
    # Each four bytes represent two pixels: Y0 U Y1 V.
    return bytes([
        brightness, 128, brightness, 128
    ]) * (width * height // 2)


def main():
    parser = argparse.ArgumentParser(
        description="PhoeniQX policy server test client"
    )

    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8000)
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--count", type=int, default=1)
    parser.add_argument(
        "--task",
        default="Pick up the red cube"
    )

    args = parser.parse_args()

    url = f"http://{args.host}:{args.port}"

    # Check server health.
    response = requests.get(
        f"{url}/health",
        timeout=5
    )

    response.raise_for_status()

    print("Server health:")
    print(json.dumps(response.json(), indent=2))

    # Generate sample camera frames.
    width = 640
    height = 480

    overhead = generate_frame(width, height, 128)
    wrist = generate_frame(width, height, 160)

    # Synthetic motor calibration for testing LLM policies.
    calibration = {
        name: {
            "id": i + 1,
            "drive_mode": 0,
            "homing_offset": 0,
            "range_min": 1024,
            "range_max": 3072
        }
        for i, name in enumerate(JOINT_NAMES)
    }

    metadata = {
        "run_id": uuid.uuid4().hex,
        "observation_id": 0,
        "task": args.task,
        "joint_positions": [
            0.0, -20.0, 30.0, 0.0, 0.0, 50.0
        ],
        "calibration": calibration,
        "image_format": "yuyv",
        "overhead": {
            "width": width,
            "height": height,
            "rotation": 0,
            "flip": "none"
        },
        "wrist": {
            "width": width,
            "height": height,
            "rotation": 0,
            "flip": "none"
        }
    }

    for i in range(args.count):
        metadata["observation_id"] = i

        files = {
            "overhead": (
                "overhead.yuyv",
                overhead,
                "application/octet-stream"
            ),
            "wrist": (
                "wrist.yuyv",
                wrist,
                "application/octet-stream"
            )
        }

        print(f"\nSending observation {i}...")

        start = time.perf_counter()

        response = requests.post(
            f"{url}/infer",
            data={"metadata": json.dumps(metadata)},
            files=files,
            timeout=args.timeout
        )

        elapsed = time.perf_counter() - start

        print(f"HTTP status: {response.status_code}")
        print(f"Request latency: {elapsed:.3f}s")

        print("Response:")

        try:
            result = response.json()
            print(json.dumps(result, indent=2))
        except ValueError:
            print(response.text)

        response.raise_for_status()


if __name__ == "__main__":
    main()
