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
        overhead_size,
        wrist_size,
        overhead_orientation=(0, "none"),
        wrist_orientation=(0, "none"),
    ):
        """Return a sequence of actions for an observation."""
        raise NotImplementedError