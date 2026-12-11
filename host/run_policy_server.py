
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import json
import logging
from pathlib import Path
import re
import threading
import time
import uuid

import cv2
import numpy as np
import uvicorn

from fastapi import FastAPI, File, Form, HTTPException, UploadFile

if __package__:
    from .camera_utils import apply_orientation
    from .logging_config import add_client_address_argument, create_log_config
    from .policies import Policy, PolicySmolVLA, PolicyG05, PolicyLLM
else:
    from camera_utils import apply_orientation
    from logging_config import add_client_address_argument, create_log_config
    from policies import Policy, PolicySmolVLA, PolicyG05, PolicyLLM


logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [%(levelname)s] %(message)s"
)

logger = logging.getLogger("phoeniqx.server")

RUNS_DIR = Path(__file__).resolve().parent.parent / "runs"


def decode_frame(data, size, orientation):
    width, height = size
    if (
        type(width) is not int
        or type(height) is not int
        or not 0 < width <= 1920
        or not 0 < height <= 1080
        or width % 2 != 0
    ):
        raise ValueError("Invalid image dimensions")

    expected_size = width * height * 2
    if len(data) != expected_size:
        raise ValueError(
            f"Invalid image size: expected {expected_size}, got {len(data)}"
        )

    yuyv = np.frombuffer(data, dtype=np.uint8).reshape(height, width, 2)
    rgb = cv2.cvtColor(yuyv, cv2.COLOR_YUV2RGB_YUY2)
    return apply_orientation(rgb, *orientation)


def save_frames(run_dir, prefix, overhead_image, wrist_image):
    for name, image in (("overhead", overhead_image), ("wrist", wrist_image)):
        bgr = cv2.cvtColor(image, cv2.COLOR_RGB2BGR)
        success, encoded = cv2.imencode(".png", bgr)
        if not success:
            raise RuntimeError(f"Failed to encode {name} PNG")
        (run_dir / f"{prefix}_{name}.png").write_bytes(encoded.tobytes())


def create_app(server: Policy):
    app = FastAPI(title="PhoeniQX Policy Server")
    legacy_run_id = uuid.uuid4().hex
    run_lock = threading.Lock()
    run_dirs = {}
    allocated_prefixes = set()

    def allocate_recording(run_id, observation_id):
        with run_lock:
            if run_id not in run_dirs:
                matches = list(RUNS_DIR.glob(f"*_{run_id}"))
                if len(matches) > 1:
                    raise RuntimeError(f"Multiple folders found for run {run_id}")
                if matches:
                    run_dir = matches[0]
                else:
                    timestamp = datetime.now(timezone.utc).strftime("%Y%m%d_%H%M%S_%f")
                    run_dir = RUNS_DIR / f"{timestamp}_{run_id}"
                    run_dir.mkdir(parents=True, exist_ok=True)
                run_dirs[run_id] = run_dir

            run_dir = run_dirs[run_id]
            prefix = f"{observation_id:08d}"
            suffix = 1
            while (
                (run_id, prefix) in allocated_prefixes
                or (run_dir / f"{prefix}_overhead.png").exists()
                or (run_dir / f"{prefix}_wrist.png").exists()
            ):
                suffix += 1
                prefix = f"{observation_id:08d}_{suffix}"
            allocated_prefixes.add((run_id, prefix))
            return run_dir, prefix

    @app.get("/health")
    def health():
        return {
            "status": "ready",
            "policy_name": server.get_policy_name()
        }

    @app.post("/infer")
    def infer(
        metadata: str = Form(...),
        overhead: UploadFile = File(...),
        wrist: UploadFile = File(...)
    ):
        start = time.perf_counter()

        # Parse and validate the incoming observation.
        try:
            meta = json.loads(metadata)

            observation_id = meta["observation_id"]
            run_id = meta.get("run_id", legacy_run_id)
            task = meta["task"]
            calibration = meta.get("calibration")

            if type(observation_id) is not int or observation_id < 0:
                raise ValueError("Invalid observation ID")

            if not isinstance(run_id, str) or not re.fullmatch(r"[0-9a-f]{32}", run_id):
                raise ValueError("Invalid run ID")

            if not isinstance(task, str) or not task.strip():
                raise ValueError("Invalid task instruction")

            if "calibration" in meta and not isinstance(calibration, dict):
                raise ValueError("Invalid calibration: expected an object")

            if meta["image_format"] != "yuyv":
                raise ValueError("Unsupported image format")

            joint_positions = np.asarray(
                meta["joint_positions"],
                dtype=np.float32
            )

            if joint_positions.shape != (6,):
                raise ValueError(
                    "Expected six joint positions"
                )

            if not np.isfinite(joint_positions).all():
                raise ValueError(
                    "Invalid joint positions"
                )

            overhead_size = (
                meta["overhead"]["width"],
                meta["overhead"]["height"]
            )

            wrist_size = (
                meta["wrist"]["width"],
                meta["wrist"]["height"]
            )

            overhead_orientation = (
                meta["overhead"].get("rotation", 0),
                meta["overhead"].get("flip", "none")
            )

            wrist_orientation = (
                meta["wrist"].get("rotation", 0),
                meta["wrist"].get("flip", "none")
            )

            max_frame_size = 1920 * 1080 * 2

            overhead_data = overhead.file.read(
                max_frame_size + 1
            )
            wrist_data = wrist.file.read(
                max_frame_size + 1
            )

            if (
                len(overhead_data) > max_frame_size
                or len(wrist_data) > max_frame_size
            ):
                raise ValueError("Camera frame too large")

            overhead_image = decode_frame(
                overhead_data, overhead_size, overhead_orientation
            )
            wrist_image = decode_frame(
                wrist_data, wrist_size, wrist_orientation
            )

        except (ValueError, KeyError, TypeError, OverflowError) as exc:
            logger.warning("Invalid request: %s", exc)

            raise HTTPException(
                status_code=400,
                detail=str(exc)
            ) from exc

        logger.info(
            "Received observation %d",
            observation_id
        )

        logger.info("Task: %s", task)
        logger.info(
            "Joint positions: %s",
            joint_positions.tolist()
        )

        logger.info(
            "Overhead: %dx%d, %d bytes",
            *overhead_size,
            len(overhead_data)
        )

        logger.info(
            "Wrist: %dx%d, %d bytes",
            *wrist_size,
            len(wrist_data)
        )

        logger.info(
            "Overhead orientation: rotation=%d, flip=%s",
            *overhead_orientation
        )

        logger.info(
            "Wrist orientation: rotation=%d, flip=%s",
            *wrist_orientation
        )

        try:
            run_dir, prefix = allocate_recording(run_id, observation_id)
        except (OSError, RuntimeError) as exc:
            logger.exception("Frame recording failed")
            raise HTTPException(
                status_code=500,
                detail="Frame recording failed"
            ) from exc

        with ThreadPoolExecutor(max_workers=1) as executor:
            recording = executor.submit(
                save_frames, run_dir, prefix,
                overhead_image.copy(), wrist_image.copy()
            )

            def release_prefix(_):
                with run_lock:
                    allocated_prefixes.discard((run_id, prefix))

            recording.add_done_callback(release_prefix)
            inference_error = None
            inference_cause = None
            try:
                actions = server.infer(
                    overhead_image,
                    wrist_image,
                    joint_positions,
                    task,
                    calibration=calibration
                )
            except ValueError as exc:
                inference_error = HTTPException(status_code=400, detail=str(exc))
                inference_cause = exc
            except Exception as exc:
                logger.exception("Inference failed")
                inference_error = HTTPException(
                    status_code=500, detail="Policy inference failed"
                )
                inference_cause = exc

            try:
                recording.result()
            except (OSError, RuntimeError, cv2.error) as exc:
                logger.exception("Frame recording failed")
                raise HTTPException(
                    status_code=500,
                    detail="Frame recording failed"
                ) from exc

            if inference_error is not None:
                raise inference_error from inference_cause

        latency_ms = (
            time.perf_counter() - start
        ) * 1000.0

        logger.info(
            "Observation %d: generated %d actions in %.2f ms",
            observation_id,
            len(actions),
            latency_ms
        )

        # Return calibrated joint targets to QNX.
        return {
            "observation_id": observation_id,
            "actions": actions,
            "inference_latency_ms": latency_ms
        }

    return app


def main():
    parser = argparse.ArgumentParser(
        description="PhoeniQX policy inference server"
    )

    parser.add_argument(
        "--policy-type",
        choices=("smolvla", "g05", "llm"),
        default="smolvla",
        help="Policy implementation (default: smolvla)"
    )

    parser.add_argument(
        "--model",
        required=True,
        help="LeRobot checkpoint path or OpenAI model ID"
    )

    parser.add_argument(
        "--host",
        default="0.0.0.0",
        help="Server bind address"
    )

    parser.add_argument(
        "--port",
        type=int,
        default=8000,
        help="Server port"
    )

    add_client_address_argument(parser)

    args = parser.parse_args()

    if args.policy_type == "smolvla":
        policy = PolicySmolVLA(args.model)
    elif args.policy_type == "g05":
        policy = PolicyG05(args.model)
    else:
        policy = PolicyLLM(args.model)

    app = create_app(policy)

    uvicorn.run(
        app,
        host=args.host,
        port=args.port,
        log_config=create_log_config(args.hide_client_address, timestamps=True)
    )


if __name__ == "__main__":
    main()
