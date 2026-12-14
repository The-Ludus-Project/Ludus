"""Fetch a small GLO-30 crop. Only the public AWS Float32 COG profile is admitted."""
import hashlib
import http.client
import json
import math
import struct
import sys
import zlib

HOST = "copernicus-dem-30m.s3.eu-central-1.amazonaws.com"
BLOCK = 1024
MAX_BLOCK_BYTES = 5 * 1024 * 1024
MAX_FILE_BYTES = 96 * 1024 * 1024
HALF = 16
STEP = 32
SCALE = 8
NOTICE = ("produced using Copernicus WorldDEM-30 © DLR e.V. 2010-2014 and © Airbus Defence and Space GmbH "
          "2014-2018 provided under COPERNICUS by the European Union and ESA; all rights reserved.")
LICENSE = ("https://dataspace.copernicus.eu/explore-data/data-collections/"
           "copernicus-contributing-missions/collections-description/COP-DEM")


def tile_name(north, east):
    return (f"Copernicus_DSM_COG_10_{'N' if north >= 0 else 'S'}{abs(north):02}_00_"
            f"{'E' if east >= 0 else 'W'}{abs(east):03}_00_DEM")


def fetch(name, start, size):
    if start < 0 or not 0 < size <= MAX_BLOCK_BYTES or start + size > MAX_FILE_BYTES:
        raise ValueError("Unexpected tile byte range")
    # No cookies, user URLs, redirects, credentials or automatic retries.
    connection = http.client.HTTPSConnection(HOST, timeout=12)
    try:
        end = start + size - 1
        connection.request("GET", f"/{name}/{name}.tif", headers={"Range": f"bytes={start}-{end}"})
        response = connection.getresponse()
        if (response.status != 206 or
                not response.getheader("Content-Range", "").startswith(f"bytes {start}-{end}/") or
                response.getheader("Content-Length") != str(size)):
            raise ValueError(f"Public tile unavailable or range request declined (HTTP {response.status})")
        payload = response.read(size)
        if len(payload) != size:
            raise ValueError("Incomplete tile response")
        return payload
    finally:
        connection.close()


def read_layout(header, north, east):
    # TIFF 6.0 §§2, 15 and GeoTIFF 1.1 §§7.3, 7.4. Read only the first
    # directory in the bounded header, never follow embedded pointers off it.
    if header[:4] != b"II*\0":
        raise ValueError("Expected a little-endian TIFF")
    offset, = struct.unpack_from("<I", header, 4)
    count, = struct.unpack_from("<H", header, offset)
    if count > 64:
        raise ValueError("Unexpected tile directory")
    fields = {}
    for i in range(count):
        entry = offset + 2 + 12 * i
        tag, kind, length, value = struct.unpack_from("<HHII", header, entry)
        if tag in fields:
            raise ValueError("Repeated tile field")
        fields[tag] = kind, length, value, entry + 8

    def values(tag, expected, length):
        kind, count, value, inline = fields[tag]
        if kind != expected or count != length:
            raise ValueError("Unexpected tile field")
        layout = "<" + str(length) + {3: "H", 4: "I", 12: "d"}[kind]
        return struct.unpack_from(layout, header, inline if struct.calcsize(layout) <= 4 else value)

    width, = values(256, 3, 1)
    fixed = {257: 3600, 258: 32, 259: 8, 262: 1, 277: 1, 284: 1, 317: 3,
             322: BLOCK, 323: BLOCK, 339: 3}
    if (width not in (3600, 2400, 1800, 1200, 720, 360) or
            any(values(tag, 3, 1)[0] != value for tag, value in fixed.items()) or 42113 in fields):
        raise ValueError("Unsupported GLO-30 storage profile")
    keys = values(34735, 3, 32)
    if (values(33922, 12, 6) != (0, 0, 0, east, north + 1, 0) or
            values(33550, 12, 3)[:2] != (1 / width, 1 / 3600) or
            keys[4:16] != (1024, 0, 1, 2, 1025, 0, 1, 2, 2048, 0, 1, 4326)):
        raise ValueError("Tile origin, spacing or geographic reference changed")
    count = math.ceil(width / BLOCK) * 4
    return width, values(324, 4, count), values(325, 4, count)


def unpack_block(payload):
    # TIFF Technical Note 3, floating-point predictor. Byte planes run
    # most-significant first, with horizontal differencing over the whole row.
    expected = BLOCK * BLOCK * 4
    decoder = zlib.decompressobj()
    data = decoder.decompress(payload, expected + 1)
    if len(data) != expected or not decoder.eof or decoder.unused_data:
        raise ValueError("Invalid compressed elevation block")
    return data


def crop(latitude, longitude, read=fetch):
    if not (-85 <= latitude <= 85 and -180 <= longitude < 180):
        raise ValueError("Choose a latitude within ±85° and longitude in [-180°, 180°)")
    north, east = math.floor(latitude), math.floor(longitude)
    name = tile_name(north, east)
    header = read(name, 0, 4096)
    width, offsets, sizes = read_layout(header, north, east)
    blocks = {}
    lines = {}
    digest = hashlib.sha256(header)

    def sample(x, y):
        index = (y // BLOCK) * math.ceil(width / BLOCK) + x // BLOCK
        if index not in blocks:
            if len(blocks) >= 4:
                raise ValueError("Crop exceeds four blocks")
            payload = read(name, offsets[index], sizes[index])
            digest.update(payload)
            blocks[index] = unpack_block(payload)
        key = index, y
        if key not in lines:
            start = (y % BLOCK) * BLOCK * 4
            line = bytearray(blocks[index][start:start + BLOCK * 4])
            for i in range(1, len(line)):
                line[i] = (line[i] + line[i-1]) & 255
            lines[key] = line
        line = lines[key]
        height, = struct.unpack(">f", line[x % BLOCK::BLOCK])
        if not -500 <= height <= 9000:
            raise ValueError("Missing or invalid surface elevation")
        return height

    # Local tangent-plane approximation over a 1,024 m preview, north at -Z.
    lat_step = math.degrees(STEP / 6378137)
    lon_step = lat_step / math.cos(math.radians(latitude))
    rows = []
    for z in range(-HALF, HALF + 1):
        row = []
        for x in range(-HALF, HALF + 1):
            u = (longitude - east + x * lon_step) * width
            v = (north + 1 - latitude + z * lat_step) * 3600
            i, j = math.floor(u), math.floor(v)
            if not (0 <= i < width - 1 and 0 <= j < 3599):
                raise ValueError("Move the centre at least 600 m inside a one-degree tile")
            a, b = u - i, v - j
            row.append((1-a)*((1-b)*sample(i,j) + b*sample(i,j+1)) +
                       a*((1-b)*sample(i+1,j) + b*sample(i+1,j+1)))
        rows.append(row)
    datum = round(rows[HALF][HALF], 3)
    if any(abs(value - datum) > 128 * SCALE for row in rows for value in row):
        raise ValueError("Choose a gentler area with less than 1,024 m of relief from its centre")
    return dict(spacingMetres=STEP // SCALE, quantumMetres=1/1024, cellsPerPage=8,
                rows=[[round((value - datum) * 128) / 1024 for value in row] for row in rows],
                copernicus=dict(latitude=latitude, longitude=longitude, datumMetres=datum,
                                tile=name, sourceDigest=digest.hexdigest(), notice=NOTICE, terms=LICENSE))


if __name__ == "__main__":
    try:
        print(json.dumps(crop(float(sys.argv[1]), float(sys.argv[2])), allow_nan=False))
    except (KeyError, ValueError, OSError, http.client.HTTPException, struct.error, zlib.error) as error:
        sys.exit(str(error))
