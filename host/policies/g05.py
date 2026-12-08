
import logging
import threading

import torch

from lerobot.policies.factory import make_pre_post_processors
from lerobot.policies.g05.modeling_g05 import G05Policy
from lerobot.policies.g05.configuration_g05 import G05Config

from .base import Policy

logger = logging.getLogger("phoeniqx.policies.g05")


class PolicyG05(Policy):

    def __init__(self, model_path):
        if not torch.cuda.is_available():
            raise RuntimeError("G0.5 requires a CUDA GPU in this implementation")

        self.device = "cuda"
        self.model_path = model_path
        self.lock = threading.Lock()

        logger.info("Loading model: %s", model_path)
        logger.info("Using device: %s", self.device)

        # Load the pretrained policy.
        config = G05Config.from_pretrained(model_path)
        config.runtime_system = "system1"
        self.policy = G05Policy.from_pretrained(
            model_path,
            config=config
        )
        self.policy.to(self.device)
        self.policy.eval()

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
        logger.info(
            "Action execution horizon: %d",
            self.policy.config.n_action_steps
        )
        logger.info(
            "Runtime system: %s",
            self.policy.config.runtime_system
        )

    def get_policy_name(self) -> str:
        return self.model_path

    def validate_model(self):
        features = self.policy.config.input_features

        required_features = [
            "observation.images.exterior",
            "observation.images.wrist_right",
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
        return (
            torch.from_numpy(rgb)
            .permute(2, 0, 1)
            .contiguous()
            .float()
            / 255.0
        )

    @torch.inference_mode()
    def infer(
        self,
        overhead,
        wrist,
        joint_positions,
        task,
        calibration=None,
    ):
        # Construct the G0.5 observation.
        observation = {
            "observation.images.exterior":
                self.prepare_image(overhead),

            "observation.images.wrist_right":
                self.prepare_image(wrist),

            "observation.state":
                torch.tensor(
                    joint_positions,
                    dtype=torch.float32
                ),

            "task": task
        }

        with self.lock:
            # Each request generates an independent action chunk.
            self.policy.reset()
            self.preprocessor.reset()
            self.postprocessor.reset()

            # Prepare images, state and language.
            batch = self.preprocessor(observation)

            # Generate a fresh action chunk.
            output = self.policy.predict_action_chunk(batch)

            # System 2 may return predictions alongside actions.
            if isinstance(output, torch.Tensor):
                chunk = output
            else:
                chunk = output["action"]

                prediction = output.get("prediction")

                if prediction is not None:
                    logger.info(
                        "Policy prediction: %s",
                        prediction
                    )

            # Expected shape: [1, chunk_size, policy_action_dim].
            if (
                chunk.ndim != 3
                or chunk.shape[0] != 1
                or chunk.shape[1] == 0
                or chunk.shape[2] != self.policy.config.policy_action_dim
            ):
                raise RuntimeError(
                    f"Unexpected raw action shape: {chunk.shape}"
                )

            if not torch.isfinite(chunk).all():
                raise RuntimeError(
                    "Policy returned non-finite raw actions"
                )

            # Postprocess the entire action chunk.
            actions = self.postprocessor(chunk)

            actions = (
                actions.detach()
                .cpu()
                .float()
                .squeeze(0)
            )

            # Expected shape: [chunk_size, 6].
            if (
                actions.ndim != 2
                or actions.shape[0] == 0
                or actions.shape[1] != 6
            ):
                raise RuntimeError(
                    f"Unexpected processed action shape: {actions.shape}"
                )

            if not torch.isfinite(actions).all():
                raise RuntimeError(
                    "Policy returned non-finite actions"
                )

            # Respect the checkpoint's execution horizon.
            actions = actions[:self.policy.config.n_action_steps]

        return actions.tolist()
