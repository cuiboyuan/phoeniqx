"""Policy implementations."""

from typing import TYPE_CHECKING

from .base import Policy

if TYPE_CHECKING:
    from .lerobot import PolicyLeRobot
    from .llm import PolicyLLM

__all__ = ["Policy", "PolicyLeRobot", "PolicyLLM"]


def __getattr__(name):
    """Load implementations only when requested."""
    if name == "PolicyLeRobot":
        from .lerobot import PolicyLeRobot
        return PolicyLeRobot
    if name == "PolicyLLM":
        from .llm import PolicyLLM
        return PolicyLLM
    raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
