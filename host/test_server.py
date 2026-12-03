from pathlib import Path
import os
import tempfile

import cv2
import numpy as np

from fastapi import APIRouter, FastAPI, HTTPException, Request

router = APIRouter()

OUTPUT = Path(__file__).resolve().parent / "captures"

CAMERAS = {
    5: "camera_5.jpg",
    8: "camera_8.jpg",
}


@router.post("/camera/{camera_id}")
async def receive_frame(
    camera_id: int,
    width: int,
    height: int,
    request: Request
):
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

    print(f"Saved {path} ({width}x{height})", flush=True)

    return {
        "camera_id": camera_id,
        "bytes_received": len(data),
        "saved": path.name,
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

    uvicorn.run(app, host="0.0.0.0", port=8000)

