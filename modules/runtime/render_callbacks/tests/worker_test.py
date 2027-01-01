"""Drive the generated preview worker through its pipe protocol, as the Editor does."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import unittest

MAGIC = 0x4243524C
VERSION = 1
HEADER = struct.Struct("<5IQ")
HELLO, EVALUATE, TRACE, RESULT = range(4)
READY, INVALID_INPUT, UNRESOLVED, FAILED = range(4)
FIRST_USE = 0
TIMEOUT_SECONDS = 20


def frame(kind, operation, run, payload, *, magic=MAGIC, version=VERSION):
    return HEADER.pack(magic, version, kind, operation, len(payload), run) + payload


def evaluate(operation, run, inputs):
    return frame(EVALUATE, operation, run, struct.pack("<I3Q", FIRST_USE, 0, 0, 0) + inputs)


def frames(data):
    found = []
    while data:
        magic, version, kind, operation, size, run = HEADER.unpack_from(data)
        if (magic, version) != (MAGIC, VERSION):
            raise ValueError("project output reached the protocol pipe")
        found.append((kind, operation, run, data[HEADER.size:HEADER.size + size]))
        data = data[HEADER.size + size:]
    return found


def status(payload):
    code, line, message, path = struct.unpack_from("<4I", payload)
    text = payload[16:16 + message + path]
    return code, line, text[:message].decode(), text[message:].decode(), payload[16 + message + path:]


class WorkerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.manifest = json.loads(Path(MANIFEST).read_text(encoding="utf-8"))
        cls.position = {row["id"]: index for index, row in enumerate(cls.manifest["operations"])}

    def run_worker(self, data):
        return subprocess.run([WORKER], input=data, capture_output=True, timeout=TIMEOUT_SECONDS)

    def test_hello_results_traces_and_orderly_exit(self):
        sampler, meter = self.position["meter_sampler"], self.position["meter"]
        samples = struct.pack("<I8f", 2, 1.0, 3.0, *[0.0] * 6)
        result = self.run_worker(evaluate(sampler, 7, struct.pack("<f", 2.0)) + evaluate(meter, 8, samples)
                                 + evaluate(meter, 9, bytes(len(samples))))
        self.assertEqual(result.returncode, 0)
        # Project output goes to stderr and cannot corrupt a frame.
        self.assertIn(b"project output", result.stderr)
        received = frames(result.stdout)
        self.assertEqual(received[0], (HELLO, 0, 0, self.manifest["digest"].encode()
                                       + struct.pack("<I", len(self.manifest["operations"]))))
        self.assertEqual([row[:3] for row in received[1:]],
                         [(RESULT, sampler, 7), (TRACE, meter, 8), (RESULT, meter, 8), (RESULT, meter, 9)])
        code, _, _, _, outputs = status(received[1][3])
        self.assertEqual((code, struct.unpack("<I8f", outputs)), (READY, (8, *[2.0 * (i + 1) for i in range(8)])))
        self.assertEqual(status(received[3][3])[4], struct.pack("<f", 2.0))
        code, line, message, path, outputs = status(received[4][3])
        self.assertEqual((code, outputs), (UNRESOLVED, b""))
        self.assertIn("Run its producer first", message)
        self.assertTrue(path.endswith("meter.cpp"))
        self.assertGreater(line, 0)

    def test_malformed_requests_fail_without_publishing(self):
        sampler = self.position["meter_sampler"]
        received = frames(self.run_worker(evaluate(sampler, 1, b"") + evaluate(99, 2, b"")).stdout)
        self.assertEqual([status(row[3])[0] for row in received[1:]], [FAILED, FAILED])
        nonfinite = frames(self.run_worker(evaluate(sampler, 1, struct.pack("<f", float("nan")))).stdout)
        self.assertEqual(status(nonfinite[1][3])[0], FAILED)
        for data in (frame(EVALUATE, 0, 1, bytes(28), version=VERSION + 1), frame(RESULT, 0, 1, bytes(28)),
                     frame(EVALUATE, 0, 1, b""), HEADER.pack(MAGIC, VERSION, EVALUATE, 0, 2**31, 1)):
            self.assertEqual(self.run_worker(data).returncode, 4)
        self.assertEqual(self.run_worker(evaluate(sampler, 1, struct.pack("<f", 1.0))[:-1]).returncode, 3)

    def test_static_replay_uses_the_same_callbacks(self):
        result = subprocess.run([REPLAY], capture_output=True, timeout=TIMEOUT_SECONDS)
        self.assertEqual(result.returncode, 0)
        report = json.loads(result.stdout.splitlines()[-1])
        self.assertEqual(report["digest"], self.manifest["digest"])
        values = dict(zip((slot["id"] for slot in self.manifest["slots"]), map(bytes.fromhex, report["values"])))
        self.assertEqual(struct.unpack("<f", values["meter_average"]), (4.5,))


if __name__ == "__main__":
    WORKER, REPLAY, MANIFEST = sys.argv[1:4]
    unittest.main(argv=sys.argv[:1])
