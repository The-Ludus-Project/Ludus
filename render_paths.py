"""Display three raw RGB path buffers (clear, moved, removed) with a common sRGB transfer."""
from pathlib import Path
import struct
import zlib

def chunk(name, data):
    return struct.pack(">I",len(data)) + name + data + struct.pack(">I",zlib.crc32(name + data))

def encode(value):
    channel = max(0,min(1,value))
    return round(255*(12.92*channel if channel <= .0031308 else 1.055*channel**(1/2.4)-.055))

pixels = list(struct.iter_unpack("<8f2If2If2I",Path("comparison/hybrid/paths.bin").read_bytes()))
rows = []
for y in range(64):
    row = b"\0"
    for frame in range(3):
        if frame:
            row += bytes([25,25,25])*8
        for x in range(64):
            row += bytes(map(encode,pixels[frame*4096+y*64+x][:3]))*5
    rows.extend([row]*5)
header = struct.pack(">2I5B",976,320,8,2,0,0,0)
Path("paths.png").write_bytes(b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR",header)+chunk(b"IDAT",zlib.compress(b"".join(rows)))+chunk(b"IEND",b""))
