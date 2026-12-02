"""Prepare an Unreal Landscape heightmap from the Orogen Worlds source maps.

Run with Python 3 plus Pillow and NumPy. The generated heightmap represents a
flat ocean at Z=0 and land with the same land lift, relief curve, and coastal
height ramp used by AWorldReliefMapActor. It does not modify the source maps.
"""

from __future__ import annotations

import json
from pathlib import Path

import numpy as np
from PIL import Image


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "SourceData" / "WorldMap"
OUTPUT = ROOT / "Saved" / "WorldMapLandscape"
HEIGHT_SIZE = (4081, 2041)  # 16x8 components, 255 quads per component
WORLD_WIDTH_CM = 2_000_000.0
LAND_BASE_HEIGHT_CM = 500.0
MAXIMUM_RELIEF_CM = 4_000.0
COASTAL_RAMP_WIDTH_CM = 8_000.0
CURVE_EXPONENT = 1.0
MOUNTAIN_THRESHOLD = 0.62
MOUNTAIN_EXPONENT = 1.6
PEAK_THRESHOLD = 0.84
PEAK_EXPONENT = 1.8
SMOOTHING = 0.16


def load_resampled(path: Path, size: tuple[int, int], mode: str, resample: Image.Resampling) -> np.ndarray:
    with Image.open(path) as image:
        image = image.convert(mode).resize(size, resample=resample)
        return np.asarray(image).copy()


def smooth_land_heights(height: np.ndarray, land: np.ndarray) -> np.ndarray:
    """Match the actor's land-only 3x3 weighted blur closely."""
    h = np.pad(height, 1, mode="edge")
    m = np.pad(land, 1, mode="constant", constant_values=False)
    total = np.zeros_like(height, dtype=np.float32)
    weights = np.zeros_like(height, dtype=np.float32)
    for oy in range(-1, 2):
        for ox in range(-1, 2):
            wx = 2.0 if ox == 0 else 1.0
            wy = 2.0 if oy == 0 else 1.0
            weight = wx * wy
            neighbor_h = h[1 + oy : 1 + oy + height.shape[0], 1 + ox : 1 + ox + height.shape[1]]
            neighbor_m = m[1 + oy : 1 + oy + height.shape[0], 1 + ox : 1 + ox + height.shape[1]]
            valid_weight = neighbor_m.astype(np.float32) * weight
            total += neighbor_h * valid_weight
            weights += valid_weight
    blurred = np.divide(total, np.maximum(weights, 1.0), dtype=np.float32)
    out = height.copy()
    out[land] = height[land] * (1.0 - SMOOTHING) + blurred[land] * SMOOTHING
    return out


def coast_distance_cm(land: np.ndarray, cell_cm: float, ramp_cm: float) -> np.ndarray:
    """Bounded 8-neighbor chamfer distance; only the first coast ramp is needed."""
    far = np.float32(ramp_cm + cell_cm * 2.0)
    distance = np.where(land, far, 0.0).astype(np.float32)
    diagonal = np.float32(cell_cm * np.sqrt(2.0))
    # The desired ramp is only 8 km, or about 17 output samples. Relax slightly
    # beyond that distance; values beyond the ramp are saturated in the caller.
    iterations = int(np.ceil(ramp_cm / cell_cm)) + 2
    for _ in range(iterations):
        padded = np.pad(distance, 1, mode="constant", constant_values=0.0)
        best = distance
        for oy in (-1, 0, 1):
            for ox in (-1, 0, 1):
                if ox == 0 and oy == 0:
                    continue
                step = diagonal if ox and oy else np.float32(cell_cm)
                neighbor = padded[1 + oy : 1 + oy + land.shape[0], 1 + ox : 1 + ox + land.shape[1]]
                best = np.minimum(best, neighbor + step)
        distance = np.where(land, best, 0.0).astype(np.float32)
    return distance


def transform_relief(raw: np.ndarray) -> np.ndarray:
    height = np.power(np.clip(raw, 0.0, 1.0), CURVE_EXPONENT)
    peak = height > PEAK_THRESHOLD
    if np.any(peak):
        t = (height[peak] - PEAK_THRESHOLD) / (1.0 - PEAK_THRESHOLD)
        height[peak] = PEAK_THRESHOLD + (1.0 - PEAK_THRESHOLD) * np.power(t, PEAK_EXPONENT)
    shoulder = (height > MOUNTAIN_THRESHOLD) & ~peak
    if np.any(shoulder):
        t = (height[shoulder] - MOUNTAIN_THRESHOLD) / (PEAK_THRESHOLD - MOUNTAIN_THRESHOLD)
        height[shoulder] = MOUNTAIN_THRESHOLD + (PEAK_THRESHOLD - MOUNTAIN_THRESHOLD) * np.power(t, MOUNTAIN_EXPONENT)
    return height


def main() -> None:
    OUTPUT.mkdir(parents=True, exist_ok=True)
    width, height = HEIGHT_SIZE
    land_rgb = load_resampled(SOURCE / "landmask.png", HEIGHT_SIZE, "RGB", Image.Resampling.NEAREST)
    land = land_rgb[:, :, 0] >= 128
    source_height = load_resampled(SOURCE / "land-heightmap.png", HEIGHT_SIZE, "I;16", Image.Resampling.BILINEAR)
    raw = source_height.astype(np.float32) / 65535.0
    raw = smooth_land_heights(raw, land)

    cell_cm = WORLD_WIDTH_CM / (width - 1)
    ramp_width_cm = max(COASTAL_RAMP_WIDTH_CM, cell_cm)
    distance = coast_distance_cm(land, cell_cm, ramp_width_cm)
    t = np.clip(distance / ramp_width_cm, 0.0, 1.0)
    coast_blend = t * t * (3.0 - 2.0 * t)

    relief01 = transform_relief(raw)
    z_cm = np.zeros_like(relief01, dtype=np.float32)
    z_cm[land] = LAND_BASE_HEIGHT_CM + relief01[land] * MAXIMUM_RELIEF_CM * coast_blend[land]

    # Landscape's 16-bit midpoint represents Z=0. Z scale maps +/-256 units
    # to +/-256*ZScale cm; use the entire positive half for the 45 m land range.
    z_scale = (LAND_BASE_HEIGHT_CM + MAXIMUM_RELIEF_CM) * 128.0 / (65535.0 - 32768.0)
    encoded = np.rint(32768.0 + z_cm * 128.0 / z_scale).clip(0, 65535).astype(np.uint16)
    heightmap_path = OUTPUT / "WorldMap_Landscape_4081x2041.png"
    Image.fromarray(encoded).save(heightmap_path)

    x_scale = WORLD_WIDTH_CM / (width - 1)
    y_scale = x_scale
    map_height_cm = WORLD_WIDTH_CM * (height - 1) / (width - 1)
    settings = {
        "heightmap": str(heightmap_path),
        "width_vertices": width,
        "height_vertices": height,
        "components": "16 x 8, 255 quads per component, 1 section per component",
        "landscape_scale_cm": {"x": x_scale, "y": y_scale, "z": z_scale},
        "world_extent_cm": {"x": WORLD_WIDTH_CM, "y": map_height_cm},
        "suggested_actor_location_cm": {"x": -WORLD_WIDTH_CM / 2.0, "y": -map_height_cm / 2.0, "z": 0.0},
        "height_range_cm": {"sea": 0.0, "land_min": LAND_BASE_HEIGHT_CM, "land_max": LAND_BASE_HEIGHT_CM + MAXIMUM_RELIEF_CM},
        "map_orientation": "PNG top row is north; compare the imported preview with the mesh and toggle Flip Y if north/south is inverted",
        "surface_mapping": {
            "satellite": "Map once across full Landscape (UV 0..1)",
            "repeatable_ground_textures": "LandscapeCoords/world-space UVs with a separate explicit tile size; never reuse the map-wide UV",
        },
    }
    (OUTPUT / "LandscapeImportSettings.json").write_text(json.dumps(settings, indent=2), encoding="utf-8")
    print(json.dumps({"heightmap": str(heightmap_path), "resolution": f"{width}x{height}", "z_scale": z_scale, "land_z_cm": [float(z_cm[land].min()), float(z_cm[land].max())]}, indent=2))


if __name__ == "__main__":
    main()
