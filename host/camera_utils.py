import cv2
import numpy as np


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

    if type(rotation) is not int or rotation not in (
        0, 90, 180, 270
    ):
        raise ValueError("Invalid rotation")

    if not isinstance(flip, str) or flip not in (
        "none", "horizontal", "vertical", "both"
    ):
        raise ValueError("Invalid flip")

    # Rotate first.
    if rotation != 0:
        image = cv2.rotate(image, rotation_codes[rotation])

    # Flip second.
    if flip != "none":
        image = cv2.flip(image, flip_codes[flip])

    return image
