import argparse
from pathlib import Path
import os
import tempfile

import cv2
import numpy as np

from fastapi import APIRouter, FastAPI, HTTPException, Request

if __package__:
    from .logging_config import add_client_address_argument, create_log_config
else:
    from logging_config import add_client_address_argument, create_log_config

router = APIRouter()

OUTPUT = Path(__file__).resolve().parent / "captures"

CAMERAS = {
    5: "camera_5.jpg",
    8: "camera_8.jpg",
}

WRIST_ROTATION = 0  # Clockwise: 0, 90, 180, 270
WRIST_FLIP = "none"

ROTATIONS = {
    90: cv2.ROTATE_90_CLOCKWISE,
    180: cv2.ROTATE_180,
    270: cv2.ROTATE_90_COUNTERCLOCKWISE,
}

FLIPS = {
    "horizontal": 1,
    "vertical": 0,
}


def apply_orientation(
    image: np.ndarray,
    rotation: int = 0,
    flip: str = "none",
) -> np.ndarray:

    rotation_codes = {
        90: cv2.ROTATE_90_CLOCKWISE,
        180: cv2.ROTATE_180,
        270: cv2.ROTATE_90_COUNTERCLOCKWISE,
    }

    flip_codes = {
        "horizontal": 1,
        "vertical": 0,
        "both": -1,
    }

    # Rotate first.
    if rotation != 0:
        image = cv2.rotate(image, rotation_codes[rotation])

    # Flip second.
    if flip != "none":
        image = cv2.flip(image, flip_codes[flip])

    return image


@router.post("/camera/{camera_id}")
async def receive_frame(
    camera_id: int,
    width: int,
    height: int,
    request: Request,
    rotation: int = 0,
    flip: str = "none",
):
    if rotation not in (0, 90, 180, 270):
        raise HTTPException(400, "Invalid rotation")

    if flip not in ("none", "horizontal", "vertical", "both"):
        raise HTTPException(400, "Invalid flip")

    if camera_id not in CAMERAS:
        raise HTTPException(400, "Unknown camera unit")

    if not (
        0 < width <= 1920
        and width % 2 == 0
        and 0 < height <= 1080
    ):
        raise HTTPException(400, "Invalid image dimensions")

    expected = width * height * 2
    data = bytearray()

    async for chunk in request.stream():
        if len(data) + len(chunk) > expected:
            raise HTTPException(400, "Frame too large")

        data.extend(chunk)

    if len(data) != expected:
        raise HTTPException(400, "Incorrect frame size")

    # Convert raw bytes into a NumPy array.
    yuyv = np.frombuffer(data, dtype=np.uint8)
    yuyv = yuyv.reshape(height, width, 2)

    # Convert YUYV to BGR.
    bgr = cv2.cvtColor(yuyv, cv2.COLOR_YUV2BGR_YUY2)

    # Apply orientation specified by the QNX client.
    bgr = apply_orientation(bgr, rotation, flip)

    # Get the processed image dimensions.
    output_height, output_width = bgr.shape[:2]

    # Encode image as JPEG.
    ok, jpg = cv2.imencode(".jpg", bgr)

    if not ok:
        raise HTTPException(500, "JPEG encoding failed")

    OUTPUT.mkdir(parents=True, exist_ok=True)

    path = OUTPUT / CAMERAS[camera_id]

    # Replace the image only after writing it completely.
    with tempfile.NamedTemporaryFile(
        dir=OUTPUT, delete=False
    ) as f:
        temp_path = Path(f.name)

        try:
            f.write(jpg.tobytes())
            f.close()
            os.replace(temp_path, path)
        finally:
            temp_path.unlink(missing_ok=True)

    print(
        f"Saved {path} | "
        f"{width}x{height} -> {output_width}x{output_height} | "
        f"rotation={rotation}, flip={flip}",
        flush=True,
    )

    return {
        "camera_id": camera_id,
        "bytes_received": len(data),
        "saved": path.name,
        "rotation": rotation,
        "flip": flip,
        "width": output_width,
        "height": output_height,
    }


app = FastAPI()
app.include_router(router)

@app.get("/health")
def health():
    return {
        "status": "ok",
        "model_loaded": False
    }

if __name__ == "__main__":
    import uvicorn

    parser = argparse.ArgumentParser(description="PhoeniQX camera test server")
    add_client_address_argument(parser)
    args = parser.parse_args()

    uvicorn.run(
        app, host="0.0.0.0", port=8000,
        log_config=create_log_config(args.hide_client_address)
    )

