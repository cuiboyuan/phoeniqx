"""Shared policy interface."""

from abc import ABC, abstractmethod


class Policy(ABC):
    @abstractmethod
    def get_policy_name(self) -> str:
        """Return the name identifying this policy."""
        raise NotImplementedError

    @abstractmethod
    def infer(
        self,
        overhead,
        wrist,
        joint_positions,
        task,
        calibration=None,
    ):
        """Accept oriented HWC uint8 RGB images and return actions."""
        raise NotImplementedError