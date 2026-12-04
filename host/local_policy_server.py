
import argparse
import copy
import json
import logging
import threading
import time

import cv2
import numpy as np
import torch
import uvicorn

from fastapi import FastAPI, File, Form, HTTPException, UploadFile

from lerobot.policies.factory import make_pre_post_processors
from lerobot.policies.smolvla.modeling_smolvla import SmolVLAPolicy


logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [%(levelname)s] %(message)s"
)

logger = logging.getLogger("policy_server")

def apply_orientation(
    image: np.ndarray,
    rotation: int = 0,
    flip: str = "none",
) -> np.ndarray:

    rotation_codes = {
        90: cv2.ROTATE_90_CLOCKWISE,
        180: cv2.ROTATE_180,
        270: cv2.ROTATE_90_COUNTERCLOCKWISE,
    }

    flip_codes = {
        "horizontal": 1,
        "vertical": 0,
        "both": -1,
    }

    if type(rotation) is not int or rotation not in (
        0, 90, 180, 270
    ):
        raise ValueError("Invalid rotation")

    if not isinstance(flip, str) or flip not in (
        "none", "horizontal", "vertical", "both"
    ):
        raise ValueError("Invalid flip")

    # Rotate first.
    if rotation != 0:
        image = cv2.rotate(image, rotation_codes[rotation])

    # Flip second.
    if flip != "none":
        image = cv2.flip(image, flip_codes[flip])

    return image

class PolicyServer:

    def __init__(self, model_path, device):
        self.device = device
        self.model_path = model_path
        self.lock = threading.Lock()

        logger.info("Loading model: %s", model_path)
        logger.info("Using device: %s", device)

        # Load the pretrained policy.
        self.policy = SmolVLAPolicy.from_pretrained(model_path)
        self.policy.to(device)
        self.policy.eval()

        # Disable RTC for synchronous inference.
        if getattr(self.policy.config, "rtc_config", None) is not None:
            self.policy.config.rtc_config.enabled = False

        # Load checkpoint-specific processors.
        self.preprocessor, self.postprocessor = (
            make_pre_post_processors(
                self.policy.config,
                pretrained_path=model_path,
                preprocessor_overrides={
                    "device_processor": {
                        "device": device
                    }
                }
            )
        )

        self.validate_model()

        logger.info("Model loaded successfully")
        logger.info(
            "Input features: %s",
            self.policy.config.input_features
        )
        logger.info(
            "Output features: %s",
            self.policy.config.output_features
        )
        logger.info(
            "Action chunk size: %d",
            self.policy.config.chunk_size
        )

    def validate_model(self):
        features = self.policy.config.input_features

        required_features = [
            "observation.images.camera1",
            "observation.images.camera2",
            "observation.state"
        ]

        for key in required_features:
            if key not in features:
                raise ValueError(
                    f"Checkpoint missing required feature: {key}"
                )

        if tuple(features["observation.state"].shape) != (6,):
            raise ValueError(
                "Expected six-dimensional robot state"
            )

        action_shape = tuple(
            self.policy.config.output_features["action"].shape
        )

        if action_shape != (6,):
            raise ValueError(
                "Expected six-dimensional robot actions"
            )

        if self.policy.config.n_obs_steps != 1:
            raise ValueError(
                "Only single-step observations are supported"
            )

    @staticmethod
    def decode_image(
        data,
        width,
        height,
        rotation=0,
        flip="none",
    ):
        # Validate image dimensions.
        if (
            type(width) is not int
            or type(height) is not int
            or not 0 < width <= 1920
            or not 0 < height <= 1080
            or width % 2 != 0
        ):
            raise ValueError("Invalid image dimensions")

        # YUYV uses two bytes per pixel.
        expected_size = width * height * 2

        if len(data) != expected_size:
            raise ValueError(
                f"Invalid image size: expected "
                f"{expected_size}, got {len(data)}"
            )

        # Raw bytes -> YUYV NumPy array.
        yuyv = np.frombuffer(
            data,
            dtype=np.uint8
        ).reshape(height, width, 2)

        # YUYV -> RGB.
        rgb = cv2.cvtColor(
            yuyv,
            cv2.COLOR_YUV2RGB_YUY2
        )

        # Apply camera orientation.
        rgb = apply_orientation(rgb, rotation, flip)

        # HWC uint8 -> CHW float32 in [0, 1].
        image = (
            torch.from_numpy(rgb)
            .permute(2, 0, 1)
            .contiguous()
            .float()
            / 255.0
        )

        return image

    @torch.inference_mode()
    def infer(
        self,
        overhead,
        wrist,
        joint_positions,
        task,
        overhead_size,
        wrist_size,
        overhead_orientation=(0, "none"),
        wrist_orientation=(0, "none"),
    ):
        # Construct the LeRobot observation.
        observation = {
            "observation.images.camera1":
                self.decode_image(
                    overhead,
                    *overhead_size,
                    *overhead_orientation
                ),

            "observation.images.camera2":
                self.decode_image(
                    wrist,
                    *wrist_size,
                    *wrist_orientation
                ),

            "observation.state":
                torch.tensor(
                    joint_positions,
                    dtype=torch.float32
                ),

            "task": task
        }

        with self.lock:
            # Normalize observations, tokenize the task,
            # add batch dimensions and move to device.
            batch = self.preprocessor(observation)

            # Generate a fresh action chunk.
            chunk = self.policy.predict_action_chunk(batch)

            # Support LeRobot versions returning a dict.
            if isinstance(chunk, dict):
                chunk = chunk["action"]

            # Expected shape: [1, chunk_size, 6].
            if (
                chunk.ndim != 3
                or chunk.shape[0] != 1
                or chunk.shape[1] == 0
                or chunk.shape[2] != 6
            ):
                raise RuntimeError(
                    f"Unexpected action shape: {chunk.shape}"
                )

            # Denormalize each action.
            actions = []

            for i in range(chunk.shape[1]):
                action = self.postprocessor(
                    chunk[:, i, :]
                )

                action = (
                    action.detach()
                    .cpu()
                    .reshape(-1)
                )

                if action.numel() != 6:
                    raise RuntimeError(
                        "Invalid postprocessed action shape"
                    )

                actions.append(action)

            actions = torch.stack(actions)

        if not torch.isfinite(actions).all():
            raise RuntimeError(
                "Policy returned non-finite actions"
            )

        return actions.tolist()


def create_app(server):
    app = FastAPI(title="Local VLA Policy Server")

    @app.get("/health")
    def health():
        return {
            "status": "ready",
            "model": server.model_path,
            "device": server.device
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

            if type(observation_id) is not int or observation_id < 0:
                raise ValueError("Invalid observation ID")

            if not isinstance(task, str) or not task.strip():
                raise ValueError("Invalid task instruction")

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
                wrist_orientation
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
        description="Local SmolVLA inference server"
    )

    parser.add_argument(
        "--model",
        required=True,
        help="Hugging Face model ID or local checkpoint path"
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

    parser.add_argument(
        "--device",
        default="cuda" if torch.cuda.is_available() else "cpu",
        help="Inference device"
    )

    args = parser.parse_args()

    server = PolicyServer(
        args.model,
        args.device
    )

    app = create_app(server)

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
