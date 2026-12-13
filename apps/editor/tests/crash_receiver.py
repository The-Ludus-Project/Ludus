"""Loopback Crashpad receiver shared by macOS package tests."""

import gzip
import http.server
import queue
import struct


def parse_multipart(content_type, body):
    """Return {field name: bytes} for a multipart/form-data upload, byte for byte."""
    boundary = b"--" + content_type.split("boundary=", 1)[1].strip('"').encode()
    parts = {}
    for chunk in body.split(boundary)[1:]:
        if chunk.startswith(b"--"):
            break
        headers, _separator, payload = chunk.partition(b"\r\n\r\n")
        name = headers.split(b'name="', 1)[1].split(b'"', 1)[0].decode()
        parts[name] = payload[:-2] if payload.endswith(b"\r\n") else payload
    return parts


def unpack(data, offset=0):
    """Decode the MessagePack subset the crash handler writes (maps, arrays, str, uint64, float64)."""
    tag = data[offset]
    if tag <= 0x7F:
        return tag, offset + 1
    if 0x80 <= tag <= 0x8F or tag == 0xDE:
        count, offset = (tag & 0x0F, offset + 1) if tag != 0xDE else (struct.unpack_from(">H", data, offset + 1)[0],
                                                                     offset + 3)
        result = {}
        for _ in range(count):
            key, offset = unpack(data, offset)
            result[key], offset = unpack(data, offset)
        return result, offset
    if 0x90 <= tag <= 0x9F or tag == 0xDC:
        count, offset = (tag & 0x0F, offset + 1) if tag != 0xDC else (struct.unpack_from(">H", data, offset + 1)[0],
                                                                     offset + 3)
        result = []
        for _ in range(count):
            value, offset = unpack(data, offset)
            result.append(value)
        return result, offset
    if 0xA0 <= tag <= 0xBF or tag == 0xDA:
        size, offset = (tag & 0x1F, offset + 1) if tag != 0xDA else (struct.unpack_from(">H", data, offset + 1)[0],
                                                                    offset + 3)
        return data[offset:offset + size].decode("utf-8"), offset + size
    if tag == 0xCF:
        return struct.unpack_from(">Q", data, offset + 1)[0], offset + 9
    if tag == 0xCB:
        return struct.unpack_from(">d", data, offset + 1)[0], offset + 9
    raise ValueError(f"unexpected MessagePack tag {tag:#x}")


class Receiver(http.server.BaseHTTPRequestHandler):
    events: queue.Queue = queue.Queue()
    status_code = 200

    def do_POST(self):
        # NSURLSession streams Crashpad's multipart payload using chunked HTTP.
        if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
            chunks = []
            while True:
                length = int(self.rfile.readline().strip().split(b";", 1)[0], 16)
                if length == 0:
                    self.rfile.readline()
                    break
                chunks.append(self.rfile.read(length))
                self.rfile.read(2)
            body = b"".join(chunks)
        else:
            body = self.rfile.read(int(self.headers["Content-Length"]))
        if self.headers.get("Content-Encoding") == "gzip":
            body = gzip.decompress(body)
        self.events.put((self.path, body, self.headers.get("Content-Type", "")))
        self.send_response(self.status_code)
        self.end_headers()
        self.wfile.write(b"0123456789abcdef0123456789abcdef")

    def log_message(self, *_arguments):
        pass
