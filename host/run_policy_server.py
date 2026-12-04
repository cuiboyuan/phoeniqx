
import argparse
import copy
import json
import logging
import time

import numpy as np
import uvicorn

from fastapi import FastAPI, File, Form, HTTPException, UploadFile

if __package__:
    from .policy_lerobot import PolicyLeRobot
    from .policy_llm import PolicyLLM
    from .policy import Policy
else:
    from policy_lerobot import PolicyLeRobot
    from policy_llm import PolicyLLM
    from policy import Policy


logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [%(levelname)s] %(message)s"
)

logger = logging.getLogger("policy_server")

def create_app(server: Policy):
    app = FastAPI(title="Local VLA Policy Server")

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
            task = meta["task"]
            calibration = meta.get("calibration")

            if type(observation_id) is not int or observation_id < 0:
                raise ValueError("Invalid observation ID")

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

        # Run synchronous inference.
        try:
            actions = server.infer(
                overhead_data,
                wrist_data,
                joint_positions,
                task,
                overhead_size,
                wrist_size,
                overhead_orientation,
                wrist_orientation,
                calibration=calibration
            )

        except ValueError as exc:
            raise HTTPException(
                status_code=400,
                detail=str(exc)
            ) from exc

        except Exception as exc:
            logger.exception("Inference failed")

            raise HTTPException(
                status_code=500,
                detail="Policy inference failed"
            ) from exc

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
        description="Policy inference server"
    )

    parser.add_argument(
        "--policy-type",
        choices=("lerobot", "llm"),
        default="lerobot",
        help="Policy implementation (default: lerobot)"
    )

    parser.add_argument(
        "--model",
        help="LeRobot model ID or local checkpoint path (required for lerobot)"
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

    args = parser.parse_args()

    if args.policy_type == "lerobot":
        if not args.model:
            parser.error("--model is required for the lerobot policy")
        policy = PolicyLeRobot(args.model)
    else:
        if args.model is not None:
            parser.error("--model is only supported for the lerobot policy")
        policy = PolicyLLM()

    app = create_app(policy)

    log_config = copy.deepcopy(uvicorn.config.LOGGING_CONFIG)
    for formatter in log_config["formatters"].values():
        formatter["fmt"] = "%(asctime)s " + formatter["fmt"]

    uvicorn.run(
        app,
        host=args.host,
        port=args.port,
        log_config=log_config
    )


if __name__ == "__main__":
    main()
