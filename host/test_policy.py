import importlib
import importlib.util
import json
import logging
import runpy
import subprocess
import sys
from pathlib import Path
from types import ModuleType, SimpleNamespace
from unittest.mock import Mock

import numpy as np
import pytest
import uvicorn
from fastapi.testclient import TestClient

from host.policies.base import Policy


@pytest.fixture
def create_app(monkeypatch):
    local_policy = ModuleType("host.policies.lerobot")
    local_policy.PolicyLeRobot = object
    monkeypatch.setitem(sys.modules, "host.policies.lerobot", local_policy)
    spec = importlib.util.spec_from_file_location(
        "host._test_policy_server", Path(__file__).with_name("run_policy_server.py")
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.create_app


class RecordingPolicy(Policy):
    def __init__(self):
        self.observation = None

    def get_policy_name(self) -> str:
        return "recording-policy"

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
        self.observation = (
            overhead,
            wrist,
            joint_positions,
            task,
            overhead_size,
            wrist_size,
            overhead_orientation,
            wrist_orientation,
            calibration,
        )
        return [[1.0, 2.0, 3.0, 4.0, 5.0, 6.0]]


def test_policy_requires_abstract_methods():
    with pytest.raises(TypeError):
        Policy()

    class InferenceOnlyPolicy(Policy):
        def infer(self, *args, **kwargs):
            return []

    with pytest.raises(TypeError, match="get_policy_name"):
        InferenceOnlyPolicy()


def test_base_import_does_not_load_policy_implementations():
    subprocess.run(
        [
            sys.executable,
            "-c",
            "import sys; from host.policies import Policy; "
            "assert 'host.policies.lerobot' not in sys.modules; "
            "assert 'host.policies.llm' not in sys.modules",
        ],
        check=True,
    )


@pytest.mark.parametrize("package_name", ["host.policies", "policies"])
def test_policy_package_exports(monkeypatch, package_name):
    monkeypatch.syspath_prepend(str(Path(__file__).parent))
    package = importlib.import_module(package_name)
    local_policy = ModuleType(f"{package_name}.lerobot")
    local_policy.PolicyLeRobot = type("PolicyLeRobot", (), {})
    llm_policy = ModuleType(f"{package_name}.llm")
    llm_policy.PolicyLLM = type("PolicyLLM", (), {})
    monkeypatch.setitem(sys.modules, local_policy.__name__, local_policy)
    monkeypatch.setitem(sys.modules, llm_policy.__name__, llm_policy)

    namespace = {}
    exec(f"from {package_name} import *", namespace)
    assert namespace["Policy"] is importlib.import_module(f"{package_name}.base").Policy
    assert namespace["PolicyLeRobot"] is local_policy.PolicyLeRobot
    assert namespace["PolicyLLM"] is llm_policy.PolicyLLM
    with pytest.raises(AttributeError):
        package.not_a_policy


@pytest.mark.parametrize("package", ["host.policies", "policies"])
def test_llm_policy_import(monkeypatch, package):
    monkeypatch.syspath_prepend(str(Path(__file__).parent))
    module = importlib.import_module(f"{package}.llm")
    base = importlib.import_module(f"{package}.base")
    monkeypatch.setattr(module, "OpenAI", Mock())

    policy = module.PolicyLLM("model")
    assert isinstance(policy, base.Policy)
    assert policy.get_policy_name() == "model"


@pytest.mark.parametrize("as_module", [True, False])
def test_server_entrypoint(monkeypatch, as_module, capsys):
    monkeypatch.syspath_prepend(str(Path(__file__).parent))
    package_name = "host.policies" if as_module else "policies"
    importlib.import_module(package_name)
    local_policy = ModuleType("policies.lerobot")
    local_policy.PolicyLeRobot = Mock()
    llm_policy = ModuleType("policies.llm")
    llm_policy.PolicyLLM = Mock()
    monkeypatch.setitem(sys.modules, f"{package_name}.lerobot", local_policy)
    monkeypatch.setitem(sys.modules, f"{package_name}.llm", llm_policy)
    monkeypatch.setattr(uvicorn, "run", lambda *args, **kwargs: None)

    def run_server(args):
        monkeypatch.setattr(sys, "argv", ["run_policy_server", *args])
        if as_module:
            runpy.run_module("host.run_policy_server", run_name="__main__")
        else:
            runpy.run_path(str(Path(__file__).with_name("run_policy_server.py")), run_name="__main__")

    run_server(["--model", "checkpoint"])
    run_server(["--policy-type", "lerobot", "--model", "checkpoint"])
    assert local_policy.PolicyLeRobot.call_count == 2
    local_policy.PolicyLeRobot.assert_called_with("checkpoint")
    llm_policy.PolicyLLM.assert_not_called()

    run_server(["--policy-type", "llm", "--model", "llm-model"])
    llm_policy.PolicyLLM.assert_called_once_with("llm-model")
    assert local_policy.PolicyLeRobot.call_count == 2

    for args, message in (
        ([], "the following arguments are required: --model"),
        (["--policy-type", "llm"], "the following arguments are required: --model"),
        (["--policy-type", "other", "--model", "checkpoint"], "invalid choice"),
        (["--model", "checkpoint", "--device", "cpu"], "unrecognized arguments"),
    ):
        with pytest.raises(SystemExit) as exc:
            run_server(args)
        assert exc.value.code == 2
        assert message in capsys.readouterr().err
    assert local_policy.PolicyLeRobot.call_count == 2
    llm_policy.PolicyLLM.assert_called_once_with("llm-model")


@pytest.mark.parametrize("cuda_available,device", [(True, "cuda"), (False, "cpu")])
@pytest.mark.parametrize("package", ["host.policies", "policies"])
def test_local_policy_initialization(monkeypatch, create_app, caplog, cuda_available, device, package):
    monkeypatch.syspath_prepend(str(Path(__file__).parent))
    torch = ModuleType("torch")
    torch.cuda = SimpleNamespace(is_available=lambda: cuda_available)
    torch.inference_mode = lambda: lambda function: function
    monkeypatch.setitem(sys.modules, "torch", torch)
    monkeypatch.setitem(sys.modules, "cv2", ModuleType("cv2"))

    model = SimpleNamespace(
        config=SimpleNamespace(
            input_features={
                "observation.images.camera1": SimpleNamespace(),
                "observation.images.camera2": SimpleNamespace(),
                "observation.state": SimpleNamespace(shape=(6,)),
            },
            output_features={"action": SimpleNamespace(shape=(6,))},
            rtc_config=SimpleNamespace(enabled=True),
            n_obs_steps=1,
            chunk_size=4,
        ),
        to=Mock(),
        eval=lambda: None,
    )
    factory = ModuleType("lerobot.policies.factory")
    factory.make_pre_post_processors = Mock(return_value=("pre", "post"))
    modeling = ModuleType("lerobot.policies.smolvla.modeling_smolvla")
    modeling.SmolVLAPolicy = SimpleNamespace(from_pretrained=lambda path: model)
    for name in ("lerobot", "lerobot.policies", "lerobot.policies.smolvla"):
        monkeypatch.setitem(sys.modules, name, ModuleType(name))
    monkeypatch.setitem(sys.modules, factory.__name__, factory)
    monkeypatch.setitem(sys.modules, modeling.__name__, modeling)

    spec = importlib.util.spec_from_file_location(
        f"{package}._test_lerobot", Path(__file__).parent.joinpath("policies", "lerobot.py")
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    with caplog.at_level(logging.INFO, logger="policy_server"):
        policy = module.PolicyLeRobot("checkpoint")

    assert isinstance(policy, importlib.import_module(f"{package}.base").Policy)
    assert (policy.model_path, policy.device) == ("checkpoint", device)
    assert f"Using device: {device}" in caplog.messages
    model.to.assert_called_once_with(device)
    factory.make_pre_post_processors.assert_called_once_with(
        model.config,
        pretrained_path="checkpoint",
        preprocessor_overrides={"device_processor": {"device": device}},
    )
    assert policy.get_policy_name() == "checkpoint"
    assert TestClient(create_app(policy)).get("/health").json() == {
        "status": "ready", "policy_name": "checkpoint"
    }
    assert (policy.preprocessor, policy.postprocessor) == ("pre", "post")
    assert not model.config.rtc_config.enabled
    with pytest.raises(ValueError, match="Invalid image size"):
        policy.infer(
            b"", b"", [0] * 6, "task", (2, 1), (2, 1),
            calibration={"shoulder_pan": {"range_min": 123}},
        )


def test_server_uses_policy_interface(create_app):
    policy = RecordingPolicy()
    client = TestClient(create_app(server=policy))
    metadata = {
        "observation_id": 7,
        "task": "pick up the object",
        "image_format": "yuyv",
        "joint_positions": [0, 1, 2, 3, 4, 5],
        "calibration": {
            "shoulder_pan": {
                "id": 1, "drive_mode": 0, "homing_offset": -5,
                "range_min": 123, "range_max": 3987,
            },
            "shoulder_lift": {
                "id": 2, "drive_mode": 0, "homing_offset": 0,
                "range_min": 120, "range_max": 3980,
            },
            "elbow_flex": {
                "id": 3, "drive_mode": 0, "homing_offset": 2,
                "range_min": 130, "range_max": 3970,
            },
            "wrist_flex": {
                "id": 4, "drive_mode": 0, "homing_offset": 3,
                "range_min": 140, "range_max": 3960,
            },
            "wrist_roll": {
                "id": 5, "drive_mode": 0, "homing_offset": 4,
                "range_min": 150, "range_max": 3950,
            },
            "gripper": {
                "id": 6, "drive_mode": 0, "homing_offset": 11,
                "range_min": 200, "range_max": 3500,
            },
        },
        "overhead": {"width": 2, "height": 1, "rotation": 90},
        "wrist": {"width": 2, "height": 1, "flip": "horizontal"},
    }

    response = client.post(
        "/infer",
        data={"metadata": json.dumps(metadata)},
        files={
            "overhead": ("overhead.yuyv", b"abcd"),
            "wrist": ("wrist.yuyv", b"efgh"),
        },
    )

    assert response.status_code == 200
    result = response.json()
    assert result["observation_id"] == 7
    assert result["actions"] == [[1.0, 2.0, 3.0, 4.0, 5.0, 6.0]]
    assert result["inference_latency_ms"] >= 0
    overhead, wrist, joints, task, *image_info, calibration = policy.observation
    assert (overhead, wrist, task) == (b"abcd", b"efgh", metadata["task"])
    np.testing.assert_array_equal(joints, np.arange(6, dtype=np.float32))
    assert image_info == [(2, 1), (2, 1), (90, "none"), (0, "horizontal")]
    assert calibration == metadata["calibration"]
    assert client.get("/health").json() == {
        "status": "ready", "policy_name": "recording-policy"
    }


@pytest.mark.parametrize("calibration", [None, [], "invalid", 42])
def test_server_rejects_non_object_calibration(create_app, calibration):
    policy = RecordingPolicy()
    client = TestClient(create_app(server=policy))
    metadata = {
        "observation_id": 1,
        "task": "test",
        "image_format": "yuyv",
        "joint_positions": [0] * 6,
        "calibration": calibration,
        "overhead": {"width": 2, "height": 1},
        "wrist": {"width": 2, "height": 1},
    }
    response = client.post(
        "/infer",
        data={"metadata": json.dumps(metadata)},
        files={
            "overhead": ("overhead.yuyv", b"abcd"),
            "wrist": ("wrist.yuyv", b"efgh"),
        },
    )
    assert response.status_code == 400
    assert policy.observation is None


def test_server_accepts_request_without_calibration(create_app):
    policy = RecordingPolicy()
    client = TestClient(create_app(server=policy))
    metadata = {
        "observation_id": 1,
        "task": "test",
        "image_format": "yuyv",
        "joint_positions": [0] * 6,
        "overhead": {"width": 2, "height": 1},
        "wrist": {"width": 2, "height": 1},
    }
    response = client.post(
        "/infer",
        data={"metadata": json.dumps(metadata)},
        files={
            "overhead": ("overhead.yuyv", b"abcd"),
            "wrist": ("wrist.yuyv", b"efgh"),
        },
    )
    assert response.status_code == 200
    assert policy.observation[-1] is None
