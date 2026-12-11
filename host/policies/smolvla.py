import logging
import threading

import torch

from lerobot.configs.policies import PreTrainedConfig
from lerobot.policies.factory import (
    get_policy_class,
    make_pre_post_processors,
)

from .base import Policy

logger = logging.getLogger("phoeniqx.policies.smolvla")

class PolicySmolVLA(Policy):

    def __init__(self, model_path):
        self.device = "cuda" if torch.cuda.is_available() else "cpu"
        self.model_path = model_path
        self.lock = threading.Lock()

        logger.info("Loading model: %s", model_path)
        logger.info("Using device: %s", self.device)

        # Load the pretrained policy.
        config = PreTrainedConfig.from_pretrained(model_path)
        config.device = self.device

        logger.info("Policy type: %s", config.type)

        policy_class = get_policy_class(config.type)
        self.policy = policy_class.from_pretrained(
            model_path,
            config=config
        )
        self.policy.to(self.device)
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
                        "device": self.device
                    }
                }
            )
        )

        if config.type == "molmoact2":
            self.overhead_key = "observation.images.cam0"
            self.wrist_key = "observation.images.cam1"
        else:
            self.overhead_key = "observation.images.camera1"
            self.wrist_key = "observation.images.camera2"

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

    def get_policy_name(self) -> str:
        return self.model_path

    def validate_model(self):
        features = self.policy.config.input_features

        required_features = [
            self.overhead_key,
            self.wrist_key,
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
    def prepare_image(rgb):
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
        calibration=None,
    ):
        # Construct the LeRobot observation.
        observation = {
            self.overhead_key:
                self.prepare_image(overhead),

            self.wrist_key
            :
                self.prepare_image(wrist),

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


