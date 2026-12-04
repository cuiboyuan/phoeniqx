if __package__:
    from .policy import Policy
else:
    from policy import Policy


class PolicyLLM(Policy):
    def get_policy_name(self) -> str:
        raise NotImplementedError("LLM policy name is not implemented")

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
        raise NotImplementedError("LLM policy inference is not implemented")