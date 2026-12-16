"""Offline rejection controls for the optional M5 conformance launch."""
import unittest

from mobile_driver import classify


class DriverChecks(unittest.TestCase):
    def setUp(self):
        self.log = [
            f"LudusM2 event=driver-match pid=21 build=abc first=64 second=0 status=0 detail={case}"
            for case in ("original", "variant", "integer")
        ]
        self.log.append("LudusM2 event=first-present pid=21 build=abc detail=play")

    def test_complete(self):
        self.assertTrue(classify(self.log)["passed"])

    def test_missing_result_or_presentation(self):
        for index in range(len(self.log)):
            self.assertFalse(classify(self.log[:index] + self.log[index + 1:])["passed"])

    def test_failures(self):
        for event, reason in (("mismatch", "wrong-output"), ("pipeline-error", "pipeline-failure"),
                              ("execution-error", "execution-failure"), ("setup-error", "setup-failure")):
            result = classify([self.log[0].replace("driver-match", "driver-" + event), *self.log[1:]])
            self.assertEqual(result["cases"]["original"], reason)
            self.assertFalse(result["passed"])

    def test_mixed_launches_and_partial_matches(self):
        for lines in ([], self.log * 2, [self.log[0].replace("pid=21", "pid=50"), *self.log[1:]],
                      [self.log[0].replace("first=64", "first=4"), *self.log[1:]]):
            with self.assertRaises(ValueError):
                classify(lines)
