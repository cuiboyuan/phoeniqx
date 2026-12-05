import importlib
import importlib.util
import json
import logging
import base64
from concurrent.futures import ThreadPoolExecutor
import re
import runpy
import subprocess
import sys
import threading
from pathlib import Path
from types import ModuleType, SimpleNamespace
from unittest.mock import Mock

import numpy as np
import cv2
import pytest
import uvicorn
from fastapi.testclient import TestClient

from host.policies.base import Policy


@pytest.fixture
def create_app(monkeypatch, tmp_path):
    local_policy = ModuleType("host.policies.lerobot")
    local_policy.PolicyLeRobot = object
    monkeypatch.setitem(sys.modules, "host.policies.lerobot", local_policy)
    spec = importlib.util.spec_from_file_location(
        "host._test_policy_server", Path(__file__).with_name("run_policy_server.py")
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    monkeypatch.setattr(module, "RUNS_DIR", tmp_path / "runs")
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
        calibration=None,
    ):
        self.observation = (
            overhead,
            wrist,
            joint_positions,
            task,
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
        "overhead": {"width": 2, "height": 2, "rotation": 90, "flip": "vertical"},
        "wrist": {"width": 2, "height": 2, "rotation": 270, "flip": "horizontal"},
    }

    response = client.post(
        "/infer",
        data={"metadata": json.dumps(metadata)},
        files={
            "overhead": ("overhead.yuyv", b"abcdefgh"),
            "wrist": ("wrist.yuyv", b"ijklmnop"),
        },
    )

    assert response.status_code == 200
    result = response.json()
    assert result["observation_id"] == 7
    assert result["actions"] == [[1.0, 2.0, 3.0, 4.0, 5.0, 6.0]]
    assert result["inference_latency_ms"] >= 0
    overhead, wrist, joints, task, calibration = policy.observation
    expected_overhead = cv2.cvtColor(
        np.frombuffer(b"abcdefgh", dtype=np.uint8).reshape(2, 2, 2),
        cv2.COLOR_YUV2RGB_YUY2,
    )
    expected_wrist = cv2.cvtColor(
        np.frombuffer(b"ijklmnop", dtype=np.uint8).reshape(2, 2, 2),
        cv2.COLOR_YUV2RGB_YUY2,
    )
    np.testing.assert_array_equal(overhead, np.flipud(np.rot90(expected_overhead, -1)))
    np.testing.assert_array_equal(wrist, np.fliplr(np.rot90(expected_wrist, 1)))
    assert task == metadata["task"]
    np.testing.assert_array_equal(joints, np.arange(6, dtype=np.float32))
    assert calibration == metadata["calibration"]
    assert client.get("/health").json() == {
        "status": "ready", "policy_name": "recording-policy"
    }


@pytest.mark.parametrize(
    "overhead,data",
    [
        ({"width": 3, "height": 1}, b"abcdef"),
        ({"width": True, "height": 1}, b"abcd"),
        ({"width": 2, "height": 1}, b"abc"),
        ({"width": 2, "height": 1, "rotation": 45}, b"abcd"),
        ({"width": 2, "height": 1, "flip": "invalid"}, b"abcd"),
    ],
)
def test_server_rejects_invalid_frames_before_inference(create_app, overhead, data):
    policy = RecordingPolicy()
    client = TestClient(create_app(policy))
    metadata = {
        "observation_id": 1,
        "task": "test",
        "image_format": "yuyv",
        "joint_positions": [0] * 6,
        "overhead": overhead,
        "wrist": {"width": 2, "height": 1},
    }
    response = client.post(
        "/infer",
        data={"metadata": json.dumps(metadata)},
        files={"overhead": ("o", data), "wrist": ("w", b"efgh")},
    )
    assert response.status_code == 400
    assert policy.observation is None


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


def test_server_records_separate_runs_and_duplicate_observations(create_app, tmp_path):
    client = TestClient(create_app(RecordingPolicy()))
    metadata = {
        "run_id": "a" * 32,
        "observation_id": 1,
        "task": "test",
        "image_format": "yuyv",
        "joint_positions": [0] * 6,
        "overhead": {"width": 2, "height": 1},
        "wrist": {"width": 2, "height": 1},
    }

    def post():
        return client.post(
            "/infer",
            data={"metadata": json.dumps(metadata)},
            files={"overhead": ("o", b"abcd"), "wrist": ("w", b"efgh")},
        )

    assert post().status_code == 200
    assert post().status_code == 200
    metadata["run_id"] = "b" * 32
    assert post().status_code == 200
    metadata["run_id"] = "../invalid"
    assert post().status_code == 400

    for run_id, count in (("a" * 32, 2), ("b" * 32, 1)):
        matching = list((tmp_path / "runs").glob(f"*_{run_id}"))
        assert len(matching) == 1
        run = matching[0]
        assert re.fullmatch(rf"\d{{8}}_\d{{6}}_\d{{6}}_{run_id}", run.name)
        overheads = sorted(run.glob("*_overhead.png"))
        wrists = sorted(run.glob("*_wrist.png"))
        assert len(overheads) == len(wrists) == count
        assert {file.name for file in overheads} == {
            "00000001_overhead.png",
            *({"00000001_2_overhead.png"} if count == 2 else set()),
        }
        for overhead in overheads:
            wrist = overhead.with_name(overhead.name.replace("_overhead.png", "_wrist.png"))
            for path, data in ((overhead, b"abcd"), (wrist, b"efgh")):
                expected = cv2.cvtColor(
                    np.frombuffer(data, np.uint8).reshape(1, 2, 2),
                    cv2.COLOR_YUV2BGR_YUY2,
                )
                np.testing.assert_array_equal(cv2.imread(str(path)), expected)


def test_recording_runs_concurrently_with_inference(create_app, monkeypatch, tmp_path):
    recording_started = threading.Event()
    inference_started = threading.Event()
    save_frames = create_app.__globals__["save_frames"]

    def blocked_save(*args):
        recording_started.set()
        assert inference_started.wait(5), "inference did not run concurrently"
        save_frames(*args)

    class MutatingPolicy(RecordingPolicy):
        def infer(self, overhead, wrist, joint_positions, task, calibration=None):
            inference_started.set()
            assert recording_started.wait(5), "recording did not run concurrently"
            overhead[:] = 0
            wrist[:] = 0
            return [[0] * 6]

    monkeypatch.setitem(create_app.__globals__, "save_frames", blocked_save)
    client = TestClient(create_app(MutatingPolicy()))
    metadata = {
        "run_id": "e" * 32,
        "observation_id": 1,
        "task": "test",
        "image_format": "yuyv",
        "joint_positions": [0] * 6,
        "overhead": {"width": 2, "height": 1},
        "wrist": {"width": 2, "height": 1},
    }
    response = client.post(
        "/infer", data={"metadata": json.dumps(metadata)},
        files={"overhead": ("o", b"abcd"), "wrist": ("w", b"efgh")},
    )
    assert response.status_code == 200
    run_dir = next((tmp_path / "runs").glob(f"*_{'e' * 32}"))
    for name, data in (("overhead", b"abcd"), ("wrist", b"efgh")):
        expected = cv2.cvtColor(
            np.frombuffer(data, np.uint8).reshape(1, 2, 2), cv2.COLOR_YUV2BGR_YUY2
        )
        np.testing.assert_array_equal(
            cv2.imread(str(run_dir / f"00000001_{name}.png")), expected
        )


def test_server_reuses_run_folder_after_restart(create_app, tmp_path):
    metadata = {
        "run_id": "f" * 32,
        "observation_id": 1,
        "task": "test",
        "image_format": "yuyv",
        "joint_positions": [0] * 6,
        "overhead": {"width": 2, "height": 1},
        "wrist": {"width": 2, "height": 1},
    }
    for _ in range(2):
        client = TestClient(create_app(RecordingPolicy()))
        response = client.post(
            "/infer", data={"metadata": json.dumps(metadata)},
            files={"overhead": ("o", b"abcd"), "wrist": ("w", b"efgh")},
        )
        assert response.status_code == 200
    runs = list((tmp_path / "runs").glob(f"*_{'f' * 32}"))
    assert len(runs) == 1
    assert {path.name for path in runs[0].glob("*.png")} == {
        "00000001_overhead.png", "00000001_wrist.png",
        "00000001_2_overhead.png", "00000001_2_wrist.png",
    }


def test_concurrent_duplicate_observations_do_not_overwrite(create_app, tmp_path):
    client = TestClient(create_app(RecordingPolicy()))
    metadata = {
        "run_id": "1" * 32,
        "observation_id": 1,
        "task": "test",
        "image_format": "yuyv",
        "joint_positions": [0] * 6,
        "overhead": {"width": 2, "height": 1},
        "wrist": {"width": 2, "height": 1},
    }

    def post():
        return client.post(
            "/infer", data={"metadata": json.dumps(metadata)},
            files={"overhead": ("o", b"abcd"), "wrist": ("w", b"efgh")},
        )

    with ThreadPoolExecutor(max_workers=2) as executor:
        responses = list(executor.map(lambda _: post(), range(2)))
    assert all(response.status_code == 200 for response in responses)
    run_dir = next((tmp_path / "runs").glob(f"*_{'1' * 32}"))
    assert {path.name for path in run_dir.glob("*.png")} == {
        "00000001_overhead.png", "00000001_wrist.png",
        "00000001_2_overhead.png", "00000001_2_wrist.png",
    }


def test_background_recording_failure_fails_request(create_app, monkeypatch):
    def failing_save(*args):
        raise OSError("disk full")

    monkeypatch.setitem(create_app.__globals__, "save_frames", failing_save)
    policy = RecordingPolicy()
    client = TestClient(create_app(policy))
    metadata = {
        "run_id": "2" * 32,
        "observation_id": 1,
        "task": "test",
        "image_format": "yuyv",
        "joint_positions": [0] * 6,
        "overhead": {"width": 2, "height": 1},
        "wrist": {"width": 2, "height": 1},
    }
    response = client.post(
        "/infer", data={"metadata": json.dumps(metadata)},
        files={"overhead": ("o", b"abcd"), "wrist": ("w", b"efgh")},
    )
    assert response.status_code == 500
    assert response.json()["detail"] == "Frame recording failed"
    assert policy.observation is not None


def test_server_reports_recording_failure(create_app, tmp_path):
    (tmp_path / "runs").write_text("not a directory")
    policy = RecordingPolicy()
    client = TestClient(create_app(policy))
    response = client.post(
        "/infer",
        data={"metadata": json.dumps({
            "run_id": "a" * 32,
            "observation_id": 1,
            "task": "test",
            "image_format": "yuyv",
            "joint_positions": [0] * 6,
            "overhead": {"width": 2, "height": 1},
            "wrist": {"width": 2, "height": 1},
        })},
        files={"overhead": ("o", b"abcd"), "wrist": ("w", b"efgh")},
    )
    assert response.status_code == 500
    assert response.json()["detail"] == "Frame recording failed"
    assert policy.observation is None


def test_server_records_frames_even_if_inference_fails(create_app, tmp_path):
    policy = RecordingPolicy()
    policy.infer = Mock(side_effect=RuntimeError("policy failure"))
    client = TestClient(create_app(policy))
    metadata = {
        "run_id": "d" * 32,
        "observation_id": 1,
        "task": "test",
        "image_format": "yuyv",
        "joint_positions": [0] * 6,
        "overhead": {"width": 2, "height": 1},
        "wrist": {"width": 2, "height": 1},
    }
    response = client.post(
        "/infer", data={"metadata": json.dumps(metadata)},
        files={"overhead": ("o", b"abcd"), "wrist": ("w", b"efgh")},
    )
    assert response.status_code == 500
    run_dir = next((tmp_path / "runs").glob(f"*_{'d' * 32}"))
    assert len(list(run_dir.glob("*.png"))) == 2
    policy.infer.assert_called_once()


def test_server_orients_llm_input_before_recording(create_app, tmp_path):
    from host.policies.llm import PolicyLLM

    policy = PolicyLLM.__new__(PolicyLLM)
    policy.model = "test"
    policy.get_joint_limits = Mock(return_value=[[0, 1]] * 6)
    policy.validate_actions = Mock(return_value=[[0] * 6])
    parse = Mock(return_value=SimpleNamespace(status="completed", output_parsed=SimpleNamespace(actions=[])))
    policy.client = SimpleNamespace(responses=SimpleNamespace(parse=parse))
    client = TestClient(create_app(policy))
    metadata = {
        "run_id": "c" * 32,
        "observation_id": 1,
        "task": "test",
        "image_format": "yuyv",
        "joint_positions": [0] * 6,
        "overhead": {"width": 4, "height": 2, "rotation": 90, "flip": "horizontal"},
        "wrist": {"width": 2, "height": 2, "rotation": 270, "flip": "vertical"},
    }
    overhead, wrist = bytes(range(16)), bytes(range(16, 24))
    response = client.post(
        "/infer", data={"metadata": json.dumps(metadata)},
        files={"overhead": ("o", overhead), "wrist": ("w", wrist)},
    )
    assert response.status_code == 200
    content = parse.call_args.kwargs["input"][0]["content"]
    urls = [item["image_url"] for item in content if item["type"] == "input_image"]
    run_dir = next((tmp_path / "runs").glob(f"*_{'c' * 32}"))
    for data, width, rotation, flip, name, url in (
        (overhead, 4, -1, 1, "overhead", urls[0]),
        (wrist, 2, 1, 0, "wrist", urls[1]),
    ):
        bgr = cv2.cvtColor(
            np.frombuffer(data, np.uint8).reshape(2, width, 2), cv2.COLOR_YUV2BGR_YUY2
        )
        oriented = np.flip(np.rot90(bgr, rotation), axis=flip).copy()
        success, expected = cv2.imencode(".jpg", oriented, [cv2.IMWRITE_JPEG_QUALITY, 90])
        assert success
        jpeg = base64.b64decode(url.split(",")[1])
        assert jpeg == expected.tobytes()
        saved = next(run_dir.glob(f"*_{name}.png"))
        np.testing.assert_array_equal(cv2.imread(str(saved)), oriented)


def test_lerobot_prepares_oriented_model_input(monkeypatch):
    import threading
    import torch

    factory = ModuleType("lerobot.policies.factory")
    factory.make_pre_post_processors = Mock()
    modeling = ModuleType("lerobot.policies.smolvla.modeling_smolvla")
    modeling.SmolVLAPolicy = Mock()
    for name in ("lerobot", "lerobot.policies", "lerobot.policies.smolvla"):
        monkeypatch.setitem(sys.modules, name, ModuleType(name))
    monkeypatch.setitem(sys.modules, factory.__name__, factory)
    monkeypatch.setitem(sys.modules, modeling.__name__, modeling)
    spec = importlib.util.spec_from_file_location(
        "host.policies._test_recording_lerobot",
        Path(__file__).parent / "policies" / "lerobot.py",
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    policy = module.PolicyLeRobot.__new__(module.PolicyLeRobot)
    policy.lock = threading.Lock()
    batch = {
        "observation.images.camera1": torch.tensor([[[[1.2]], [[0.5]], [[-0.1]]]]),
        "observation.images.camera2": torch.tensor([[[[0.0]], [[0.25]], [[1.0]]]]),
    }
    overhead = np.array([[[255, 128, 0]], [[1, 2, 3]]], dtype=np.uint8)
    wrist = np.array([[[0, 32, 255]]], dtype=np.uint8)

    def preprocess(observation):
        torch.testing.assert_close(
            observation["observation.images.camera1"],
            torch.from_numpy(overhead).permute(2, 0, 1).float() / 255,
        )
        torch.testing.assert_close(
            observation["observation.images.camera2"],
            torch.from_numpy(wrist).permute(2, 0, 1).float() / 255,
        )
        return batch

    policy.preprocessor = preprocess
    policy.postprocessor = lambda action: action
    def predict(received):
        assert received is batch
        return torch.zeros((1, 1, 6))

    policy.policy = SimpleNamespace(predict_action_chunk=predict)
    assert policy.infer(overhead, wrist, [0] * 6, "test") == [[0] * 6]
