import base64
import json
import logging

import cv2
import numpy as np

from openai import OpenAI
from pydantic import BaseModel

from .base import Policy

if __package__ == "policies":
    from camera_utils import apply_orientation
else:
    from ..camera_utils import apply_orientation


logger = logging.getLogger("policy_server")


JOINT_NAMES = (
    "shoulder_pan",
    "shoulder_lift",
    "elbow_flex",
    "wrist_flex",
    "wrist_roll",
    "gripper",
)


SYSTEM_PROMPT = """
You are a direct robotic manipulation policy controlling
a physical SO-101 follower robot arm.

Your objective is to accomplish the given task by
generating a short sequence of robot joint targets.

OBSERVATIONS

You receive:
- An overhead RGB camera image.
- A wrist-mounted RGB camera image.
- Current calibrated joint positions.
- Calibrated joint limits.
- A natural-language task instruction.

ROBOT EMBODIMENT

The robot has five arm joints and one actuated gripper.

The joint order is:
1. shoulder_pan
2. shoulder_lift
3. elbow_flex
4. wrist_flex
5. wrist_roll
6. gripper

The first five joints are expressed in calibrated degrees.
Zero degrees corresponds to the midpoint of each joint's
calibrated encoder range.

The gripper is expressed on a scale of 0 to 100,
where 0 represents closed and 100 represents open.

ACTION REPRESENTATION

Each action is a six-dimensional vector:

[shoulder_pan, shoulder_lift, elbow_flex,
 wrist_flex, wrist_roll, gripper]

All actions are absolute calibrated joint targets,
not relative movements or raw encoder positions.

Generate between 1 and the given max_actions consecutive actions.

Choose the action chunk length according to the
current manipulation phase.

Use longer chunks for predictable movements through
unobstructed space.

Use shorter chunks when approaching objects,
aligning the gripper, grasping, or placing objects.

The robot executes these actions sequentially.
You will receive a fresh observation after execution.

CONTROL STRATEGY

Inspect both camera images and the current robot state.

Determine the next useful movement toward the task.
Use small, deliberate joint movements.

Use the overhead camera for global spatial reasoning
and the wrist camera for local alignment and grasping.

For pick-and-place tasks, approach the object,
align the gripper, grasp, lift, transfer, and release.

Do not assume the previous movement was successful.
Use the current observations as evidence.

CONSTRAINTS

- Respect the supplied joint limits.
- Respect the supplied maximum joint displacement.
- Avoid collisions with the table, objects and robot.
- Do not assume camera pixels correspond directly to
  robot coordinates.
- Do not invent observations or robot geometry.
- When uncertain about safe movement, return the
  current joint positions as a stationary action.
- If the task is complete, return a stationary action.

Return only the requested structured action chunk.
"""


class ActionChunk(BaseModel):
    actions: list[list[float]]


class PolicyLLM(Policy):

    MAX_ACTIONS = 15
    # MAX_ARM_DISPLACEMENT = 5.0
    # MAX_GRIPPER_DISPLACEMENT = 10.0

    def __init__(self, model):
        self.model = model

        self.client = OpenAI(
            timeout=45.0,
            max_retries=0,
        )

        logger.info("Using LLM policy: %s", model)

    def get_policy_name(self) -> str:
        return self.model

    @staticmethod
    def encode_image(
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

        expected_size = width * height * 2

        if len(data) != expected_size:
            raise ValueError("Invalid YUYV image size")

        # Raw YUYV -> BGR.
        yuyv = np.frombuffer(
            data,
            dtype=np.uint8
        ).reshape(height, width, 2)

        image = cv2.cvtColor(
            yuyv,
            cv2.COLOR_YUV2BGR_YUY2
        )

        # Rotate and flip on the server side.
        image = apply_orientation(
            image,
            rotation,
            flip
        )

        # BGR -> JPEG.
        success, encoded = cv2.imencode(
            ".jpg",
            image,
            [cv2.IMWRITE_JPEG_QUALITY, 90]
        )

        if not success:
            raise RuntimeError("Failed to encode image")

        # JPEG -> Base64 data URL.
        encoded = base64.b64encode(
            encoded.tobytes()
        ).decode("ascii")

        return f"data:image/jpeg;base64,{encoded}"

    @staticmethod
    def get_joint_limits(calibration):
        if calibration is None:
            raise ValueError(
                "LLM policy requires motor calibration"
            )

        limits = []

        for name in JOINT_NAMES:
            config = calibration[name]

            range_min = config["range_min"]
            range_max = config["range_max"]

            if not 0 <= range_min < range_max <= 4095:
                raise ValueError(
                    f"Invalid calibration for {name}"
                )

            if name == "gripper":
                limits.append([0.0, 100.0])
            else:
                half_range = (
                    (range_max - range_min)
                    / 2.0 * 360.0 / 4095.0
                )

                limits.append([
                    -half_range,
                    half_range
                ])

        return limits

    def validate_actions(
        self,
        actions,
        joint_positions,
        joint_limits,
    ):
        actions = np.asarray(
            actions,
            dtype=np.float64
        )

        if (
            actions.ndim != 2
            or not 1 <= actions.shape[0] <= self.MAX_ACTIONS
            or actions.shape[1] != 6
        ):
            raise RuntimeError(
                f"Invalid action shape: {actions.shape}"
            )

        if not np.isfinite(actions).all():
            raise RuntimeError(
                "Policy returned non-finite actions"
            )

        limits = np.asarray(joint_limits)

        if (
            np.any(actions < limits[:, 0])
            or np.any(actions > limits[:, 1])
        ):
            raise RuntimeError(
                "Policy returned out-of-range joint targets"
            )

        # max_displacement = np.array(
        #     [self.MAX_ARM_DISPLACEMENT] * 5
        #     + [self.MAX_GRIPPER_DISPLACEMENT]
        # )

        # Bound the entire action chunk relative to
        # the measured position at observation time.
        # if np.any(
        #     np.abs(actions - joint_positions)
        #     > max_displacement
        # ):
        #     raise RuntimeError(
        #         "Policy returned excessive joint displacement"
        #     )

        # Also bound consecutive action transitions.
        # sequence = np.vstack([
        #     joint_positions,
        #     actions
        # ])

        # if np.any(
        #     np.abs(np.diff(sequence, axis=0))
        #     > max_displacement
        # ):
        #     raise RuntimeError(
        #         "Excessive displacement between actions"
        #     )

        return actions.tolist()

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
        calibration=None,
    ):
        joint_limits = self.get_joint_limits(
            calibration
        )

        joint_positions = np.asarray(
            joint_positions,
            dtype=np.float64
        )

        if (
            joint_positions.shape != (6,)
            or not np.isfinite(joint_positions).all()
        ):
            raise ValueError("Invalid robot state")

        overhead_image = self.encode_image(
            overhead,
            *overhead_size,
            *overhead_orientation
        )

        wrist_image = self.encode_image(
            wrist,
            *wrist_size,
            *wrist_orientation
        )

        observation = {
            "task": task,

            "joint_positions": dict(zip(
                JOINT_NAMES,
                joint_positions.tolist()
            )),

            "joint_limits": dict(zip(
                JOINT_NAMES,
                joint_limits
            )),

            # "max_arm_displacement_deg":
            #     self.MAX_ARM_DISPLACEMENT,

            # "max_gripper_displacement":
            #     self.MAX_GRIPPER_DISPLACEMENT,

            "max_actions": self.MAX_ACTIONS,
        }

        response = self.client.responses.parse(
            model=self.model,
            instructions=SYSTEM_PROMPT,
            input=[
                {
                    "role": "user",
                    "content": [
                        {
                            "type": "input_text",
                            "text": json.dumps(
                                observation,
                                indent=2
                            )
                        },
                        {
                            "type": "input_text",
                            "text": "Overhead camera:"
                        },
                        {
                            "type": "input_image",
                            "image_url": overhead_image
                        },
                        {
                            "type": "input_text",
                            "text": "Wrist camera:"
                        },
                        {
                            "type": "input_image",
                            "image_url": wrist_image
                        }
                    ]
                }
            ],
            text_format=ActionChunk,
            store=False,
        )

        if (
            response.status != "completed"
            or response.output_parsed is None
        ):
            raise RuntimeError(
                "LLM did not return a valid action chunk"
            )

        actions = self.validate_actions(
            response.output_parsed.actions,
            joint_positions,
            joint_limits
        )

        logger.info("LLM actions: %s", actions)

        return actions