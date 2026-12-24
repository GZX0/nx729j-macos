"""Exercise pinned source download failures without making network requests."""
import io
from pathlib import Path
import runpy
import unittest
import urllib.error
from unittest.mock import patch

script = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/fetch-sheng-dts.py"))


def error(code, delay=""):
    return urllib.error.HTTPError("test", code, "test", {"Retry-After": delay}, None)


class Download(unittest.TestCase):
    @patch("time.sleep")
    @patch("urllib.request.urlopen")
    def test_rate_limit_and_backoff(self, request, sleep):
        request.side_effect = [error(429, "30"), TimeoutError(), io.BytesIO(b"source")]
        self.assertEqual(script["download"](script["BOARD"]), b"source")
        self.assertEqual([c.args[0] for c in sleep.call_args_list], [30, 10])
        self.assertEqual(request.call_count, 3)
        for call in request.call_args_list:
            self.assertEqual(call.args[0], script["BASE"] + script["BOARD"])

    @patch("time.sleep")
    @patch("urllib.request.urlopen")
    def test_missing_source_and_excessive_wait_stop_immediately(self, request, sleep):
        for exc in (error(404), error(429, "600")):
            self.addCleanup(exc.close)
            request.side_effect = exc
            with self.assertRaises(urllib.error.HTTPError):
                script["download"]("example.dtsi")
        sleep.assert_not_called()

    @patch("time.sleep")
    @patch("urllib.request.urlopen")
    def test_repeated_unavailability_has_a_limit(self, request, sleep):
        errors = [error(503) for _ in range(6)]
        self.addCleanup(errors[-1].close)
        request.side_effect = errors
        with self.assertRaises(urllib.error.HTTPError):
            script["download"]("example.dtsi")
        self.assertEqual(request.call_count, 6)
        self.assertEqual(sleep.call_count, 5)

    @patch("time.time", return_value=0)
    @patch("time.sleep")
    @patch("urllib.request.urlopen")
    def test_http_date(self, request, sleep, now):
        request.side_effect = [error(429, "Thu, 01 Jan 1970 00:01:00 GMT"), io.BytesIO(b"ok")]
        self.assertEqual(script["download"]("example.dtsi"), b"ok")
        sleep.assert_called_once_with(60)
