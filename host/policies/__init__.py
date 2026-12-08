"""Policy implementations."""

from typing import TYPE_CHECKING

from .base import Policy

if TYPE_CHECKING:
    from .smolvla import PolicySmolVLA
    from .g05 import PolicyG05
    from .llm import PolicyLLM

__all__ = [
    "Policy",
    "PolicySmolVLA",
    "PolicyG05",
    "PolicyLLM"
]

def __getattr__(name):
    if name == "PolicySmolVLA":
        from .smolvla import PolicySmolVLA
        return PolicySmolVLA
    if name == "PolicyG05":
        from .g05 import PolicyG05
        return PolicyG05
    if name == "PolicyLLM":
        from .llm import PolicyLLM
        return PolicyLLM
    raise AttributeError(
        f"module {__name__!r} has no attribute {name!r}"
    )
