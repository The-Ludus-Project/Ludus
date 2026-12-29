"""Import metre-grid GeoTIFFs without moving any sample of the fine DTM."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path
import struct
import subprocess
import tempfile
import time

import numpy as np
import rasterio
from rasterio.warp import reproject, Resampling

from region import compare_detail, write_mesh


# Host profile bounds memory before decoding the two source rasters. The native
# worker separately enforces the terrain revision and page limits.
MAX_FINE_SIDE = 1201  # Bounds full-grid comparison arrays separately from the coarse mesh.
MAX_SIDE = 1801
MAX_SOURCE_BYTES = 128 << 20
MAX_BLOCK_SAMPLES = MAX_SIDE**2 * 2
MAX_RECIPE_BYTES = 64 << 10
PREFERRED_PAGE_CELLS = 100
RECIPE_VERSION = 1


@dataclass
class Grid:
    heights: np.ndarray
    transform: rasterio.Affine
    crs: rasterio.CRS
    metadata: dict

    @property
    def spacing(self):
        return self.transform.a

    @property
    def center(self):
        half = len(self.heights) / 2
        return (self.transform.c + self.spacing * half, self.transform.f - self.spacing * half)


def read_source(spec, root, fine):
    if not isinstance(spec, dict) or any(
        not isinstance(spec.get(k), str) or not spec[k].strip()
        for k in ("path", "source", "licence", "attribution")
    ):
        raise ValueError("Supply a path, source, licence and attribution for each crop")
    path = root / spec["path"]
    if not path.is_file() or path.stat().st_size > MAX_SOURCE_BYTES:
        raise ValueError(f"Supply a local GeoTIFF of at most {MAX_SOURCE_BYTES} bytes at {path}")
    with rasterio.open(path, driver="GTiff") as src:
        if (src.count != 1 or src.dtypes != ("float32",) or src.scales != (1.0,)
                or src.offsets != (0.0,) or src.units[0] not in (None, "m", "metre", "meter")):
            raise ValueError(f"{path}: export a single unscaled Float32 elevation band in metres")
        if not src.crs or not src.crs.is_projected or src.crs.linear_units_factor[1] != 1:
            raise ValueError(f"{path}: export a projected CRS in metres")
        transform = src.transform
        spacing = transform.a
        if (not all(map(math.isfinite, transform)) or spacing <= 0 or transform.e != -spacing
                or transform.b != 0 or transform.d != 0
                or float(np.float32(spacing)) != spacing):
            raise ValueError(f"{path}: use a north-up square grid with Float32 spacing in metres")
        if not (0.5 <= spacing <= 1 if fine else 10 <= spacing <= 90):
            raise ValueError(f"{path}: use fine spacing 0.5–1 m or surrounding spacing 10–90 m")
        limit = MAX_FINE_SIDE if fine else MAX_SIDE
        if (src.width != src.height or not 3 <= src.width <= limit or src.width % 2 != 1
                or math.prod(src.block_shapes[0]) > MAX_BLOCK_SAMPLES):
            raise ValueError(f"{path}: crop to an odd square side of 3–{limit} samples with small blocks")
        samples = src.read(1, masked=True)
        invalid = np.ma.getmaskarray(samples) | ~np.isfinite(samples.data)
        if invalid.any():
            raise ValueError(f"{path}: {invalid.sum()} missing or nonfinite samples, choose a fully surveyed crop")
        metadata = {key: spec[key] for key in ("source", "licence", "attribution")}
        if "redistribution" in spec:
            redistribution = spec["redistribution"]
            if redistribution not in ("permitted", "with_notice", "restricted"):
                raise ValueError("Set redistribution to permitted, with_notice or restricted")
            metadata["redistribution"] = redistribution
        if "preparation" in spec:
            if not isinstance(spec["preparation"], str):
                raise ValueError("Describe any prior reprojection in preparation as text")
            metadata["preparation"] = spec["preparation"]
        metadata.update(crs=src.crs.to_string(), spacingMetres=spacing, samplesPerSide=src.width,
                        firstSampleEastNorthMetres=(transform.c + spacing/2, transform.f - spacing/2),
                        sha256=hashlib.sha256(path.read_bytes()).hexdigest())
        return Grid(samples.data, transform, src.crs, metadata)


def align_surroundings(fine, coarse):
    # The first sample is at a pixel centre. Only the surrounding raster may be
    # warped. A missing edge is rejected instead of extrapolating heights.
    half = len(coarse.heights) * coarse.spacing / 2
    x, y = fine.center
    target = rasterio.transform.from_origin(x - half, y + half, coarse.spacing, coarse.spacing)
    if fine.crs == coarse.crs and target == coarse.transform:
        return coarse.heights
    result = np.empty_like(coarse.heights)
    reproject(source=coarse.heights, destination=result,
              src_transform=coarse.transform, src_crs=coarse.crs,
              dst_transform=target, dst_crs=fine.crs, dst_nodata=np.nan,
              resampling=Resampling.bilinear)
    if not np.isfinite(result).all():
        raise ValueError("The surrounding crop misses the centred footprint, supply a larger aligned survey")
    return result


def cook(cooker, output, heights, spacing, datum):
    output.mkdir()
    side = len(heights)
    cells = math.gcd(side - 1, PREFERRED_PAGE_CELLS)
    local = (heights.astype(np.float64) - datum).astype("<f4")
    request = output / "field.bin"
    with request.open("xb") as stream:
        stream.write(struct.pack("<IIf", side, cells, spacing))
        local.tofile(stream)
    start = time.perf_counter()
    result = subprocess.run([cooker], cwd=output, check=False)
    elapsed = time.perf_counter() - start
    if result.returncode:
        raise ValueError(f"Native terrain cook/readback failed ({result.returncode}), check heights, "
                         "the datum offset, page budget and writable storage")
    decoded = output / "decoded.bin"
    field = np.fromfile(decoded, dtype="<f4").reshape(local.shape)
    request.unlink()
    decoded.unlink()
    size = sum((output / name).stat().st_size for name in ("manifest.lutrn", "pages.bin"))
    report = dict(pages=((side - 1) // cells)**2, cellsPerPage=cells, cookedBytes=size,
                  maximumDecodeErrorMetres=float(np.abs(field - local).max()))
    return field, report, elapsed


def read_cliff_texture(spec, root):
    if not isinstance(spec, dict) or any(not isinstance(spec.get(k), str) or not spec[k].strip()
                                         for k in ("path", "source", "licence", "attribution")):
        raise ValueError("Supply a local PNG path, source, licence and attribution for cliffTexture")
    repeat = spec.get("repeatMetres")
    if type(repeat) not in (int, float) or not 0.1 <= repeat <= 100:
        raise ValueError("Set cliffTexture repeatMetres between 0.1 and 100 metres")
    path = (root / spec["path"]).resolve(strict=True)
    if not path.is_relative_to(root.resolve()) or not path.is_file() or path.stat().st_size > 8 << 20:
        raise ValueError("Supply a local PNG of at most 8 MiB under the recipe folder")
    with rasterio.open(path, driver="PNG") as src:
        if (src.width != src.height or not 2 <= src.width <= 1024 or src.dtypes != ("uint8",)*3):
            raise ValueError("Use a square RGB8 PNG of 2–1024 pixels per side")
        tile = np.moveaxis(src.read(), 0, -1)
    metadata = {key: spec[key] for key in ("source", "licence", "attribution", "repeatMetres")}
    if "redistribution" in spec:
        redistribution = spec["redistribution"]
        if redistribution not in ("permitted", "with_notice", "restricted"):
            raise ValueError("Set redistribution to permitted, with_notice or restricted")
        metadata["redistribution"] = redistribution
    metadata["sha256"] = hashlib.sha256(path.read_bytes()).hexdigest()
    return tile, metadata


def import_region(recipe_path, cooker, destination):
    if recipe_path.stat().st_size > MAX_RECIPE_BYTES:
        raise ValueError(f"Reduce the source descriptor to {MAX_RECIPE_BYTES} bytes or fewer")
    recipe = json.loads(recipe_path.read_text(encoding="utf-8"))
    if (not isinstance(recipe, dict) or type(recipe.get("version")) is not int
            or recipe["version"] != RECIPE_VERSION):
        raise ValueError("Supply a version 1 terrain source descriptor")
    datum = recipe.get("datumOffsetMetres")
    if type(datum) not in (int, float) or not math.isfinite(datum):
        raise ValueError("Supply a finite datumOffsetMetres, subtracted from both source elevations")
    if destination.exists():
        raise ValueError(f"{destination} already exists, choose a new directory to preserve this revision")
    root = recipe_path.parent
    with rasterio.Env(GDAL_PAM_ENABLED="NO", GDAL_DISABLE_READDIR_ON_OPEN="EMPTY_DIR",
                      PROJ_NETWORK="OFF", GDAL_CACHEMAX=64 << 20):
        fine = read_source(recipe.get("fine"), root, True)
        coarse = read_source(recipe.get("surroundings"), root, False)
        aligned = align_surroundings(fine, coarse)
        texture = read_cliff_texture(recipe["cliffTexture"], root) if "cliffTexture" in recipe else None
    source = dict(version=RECIPE_VERSION, crs=fine.crs.to_string(), datumOffsetMetres=datum,
                  centreEastNorthMetres=fine.center, axes="east, up, south")
    timings = {}
    with tempfile.TemporaryDirectory(dir=destination.parent) as temp:
        stage = Path(temp) / "region"
        stage.mkdir()
        for name, grid, heights in (("fine", fine, fine.heights), ("surroundings", coarse, aligned)):
            resampled = heights is not grid.heights
            grid.heights, report, timings[name] = cook(cooker.resolve(strict=True), stage / name,
                                                       heights, grid.spacing, datum)
            source[name] = {**grid.metadata, **report,
                            "resampling": "bilinear" if resampled else "none"}
        # The glTF scene importer reads an adjacent LICENSE.txt into its source closure.
        credits = "\n\n".join(
            f"{grid.metadata['attribution']}\n{grid.metadata['licence']}\n{grid.metadata['source']}"
            for grid in (fine, coarse))
        if texture is not None:
            source["cliffTexture"] = material = texture[1]
            credits += f"\n\n{material['attribution']}\n{material['licence']}\n{material['source']}"
        (stage / "LICENSE.txt").write_text(credits + "\n", encoding="utf-8")
        source["transition"] = write_mesh(stage / "region.glb", fine, coarse, credits,
                                          recipe.get("cliffEdgeRiseMetres"), texture)
        comparison = compare_detail(stage, fine.heights, fine.spacing)
        for name, data in (("terrain.source.json", source), ("comparison.json", comparison)):
            (stage / name).write_text(json.dumps(data, indent=2, allow_nan=False) + "\n", encoding="utf-8")
        stage.rename(destination)
    return dict(nativeCookAndReadbackSeconds=timings, source=source, comparison=comparison)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recipe", type=Path)
    parser.add_argument("cooker", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    try:
        result = import_region(args.recipe, args.cooker, args.destination)
    except (ValueError, OSError, OverflowError, rasterio.errors.RasterioError) as error:
        parser.error(str(error))
    print(json.dumps(result, indent=2, allow_nan=False))


if __name__ == "__main__":
    main()
