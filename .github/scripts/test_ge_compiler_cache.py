"""Offline checks for hash-pinned Windows sccache provisioning and build concurrency."""

import hashlib
import io
from pathlib import Path
import tempfile
import unittest
from unittest import mock
from unittest.mock import patch
import zipfile

import compiler_cache as cache


def make_zip(entries):
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w") as bundle:
        for name, content in entries.items():
            bundle.writestr(name, content)
    return buffer.getvalue()


class ParallelismTests(unittest.TestCase):
    def test_uses_default_or_valid_env_and_rejects_invalid_values(self):
        self.assertEqual(cache.build_parallelism({}), cache.DEFAULT_BUILD_PARALLEL)
        self.assertEqual(cache.build_parallelism({"CMAKE_BUILD_PARALLEL_LEVEL": "  "}), 4)
        self.assertEqual(cache.build_parallelism({"CMAKE_BUILD_PARALLEL_LEVEL": "6"}), 6)
        for bad in ("0", "-2", "abc", "2.5"):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "positive integer"):
                cache.build_parallelism({"CMAKE_BUILD_PARALLEL_LEVEL": bad})


class ProvisionAndEnvTests(unittest.TestCase):
    def test_pinned_sha256_is_valid_hex(self):
        self.assertRegex(cache.SCCACHE_WINDOWS_SHA256, r"^[0-9a-f]{64}$")
        self.assertIn(cache.SCCACHE_VERSION, cache.SCCACHE_WINDOWS_URL)

    def test_provision_verifies_sha256_and_extracts_single_binary(self):
        payload = make_zip({"sccache-v0.21.0/sccache.exe": b"binary-bytes"})
        digest = hashlib.sha256(payload).hexdigest()

        class FakeResponse(io.BytesIO):
            def __enter__(self):
                return self

            def __exit__(self, *args):
                self.close()

        with tempfile.TemporaryDirectory() as directory:
            dest = Path(directory)
            with patch.object(cache, "SCCACHE_WINDOWS_SHA256", digest):
                binary = cache.provision_windows_sccache(
                    dest, opener=lambda url, timeout=60: FakeResponse(payload),
                )
            self.assertEqual(binary, dest / "sccache.exe")
            self.assertEqual(binary.read_bytes(), b"binary-bytes")
            # Temporary download directory is cleaned up.
            self.assertEqual([path.name for path in dest.iterdir()], ["sccache.exe"])

            with self.assertRaisesRegex(ValueError, "Unexpected SHA-256"):
                cache.provision_windows_sccache(
                    dest / "mismatch", opener=lambda url, timeout=60: FakeResponse(payload),
                )

    def test_extract_refuses_missing_or_duplicate_sccache_entries(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name, entries in (
                ("empty.zip", {"sccache/readme.txt": b"no exe"}),
                ("dup.zip", {"a/sccache.exe": b"1", "b/sccache.exe": b"2"}),
            ):
                archive = root / name
                archive.write_bytes(make_zip(entries))
                with self.subTest(name=name), self.assertRaisesRegex(ValueError, "exactly one"):
                    cache.extract_windows_sccache(archive, root / "out")

    def test_sccache_env_and_cmake_launcher_args(self):
        with tempfile.TemporaryDirectory() as directory:
            cache_dir = Path(directory) / "disk-cache"
            env = cache.sccache_env({"PATH": "C:\\Tools"}, cache_dir=cache_dir, cache_size="2G")
            self.assertTrue(cache_dir.is_dir())
            self.assertEqual(env["SCCACHE_DIR"], str(cache_dir))
            self.assertEqual(env["SCCACHE_CACHE_SIZE"], "2G")
            self.assertEqual(env["SCCACHE_DIRECT"], "0")
            self.assertEqual(env["SCCACHE_IGNORE_SERVER_IO_ERROR"], "1")
            self.assertEqual(env["SCCACHE_IDLE_TIMEOUT"], "1800")

        self.assertEqual(cache.cmake_launcher_args(None), ())
        self.assertEqual(
            cache.cmake_launcher_args(Path("/tmp/bin/sccache.exe")),
            (
                "-DCMAKE_C_COMPILER_LAUNCHER=/tmp/bin/sccache.exe",
                "-DCMAKE_CXX_COMPILER_LAUNCHER=/tmp/bin/sccache.exe",
            ),
        )

    def test_setup_best_effort_falls_back_cleanly_on_error(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            base = {"PATH": "/usr/bin"}

            def failing_opener(url, timeout=60):
                raise OSError("network unreachable")

            with patch("builtins.print") as printer:
                binary, env = cache.setup_best_effort(
                    root / "cache", base, bin_dir=root / "bin", opener=failing_opener,
                )
            self.assertIsNone(binary)
            self.assertEqual(env, base)
            self.assertIsNot(env, base)
            self.assertTrue(any("::warning::" in str(call) for call in printer.call_args_list))

    def test_report_and_stop_records_summary_and_always_stops_server(self):
        with tempfile.TemporaryDirectory() as directory:
            summary = Path(directory) / "summary.md"
            calls = []

            def fake_run(cmd, **kwargs):
                calls.append(cmd)
                if "--show-stats" in cmd:
                    return mock.Mock(stdout="Compile requests  10\nCache hits  8\n")
                return mock.Mock(stdout="")

            with patch("builtins.print"):
                cache.report_and_stop(
                    Path("/tmp/sccache.exe"),
                    {"GITHUB_STEP_SUMMARY": str(summary)},
                    label="Windows RHI",
                    runner=fake_run,
                )
            self.assertEqual(calls, [
                ("/tmp/sccache.exe", "--show-stats"),
                ("/tmp/sccache.exe", "--stop-server"),
            ])
            text = summary.read_text(encoding="utf-8")
            self.assertIn("## sccache statistics (Windows RHI)", text)
            self.assertIn("Cache hits  8", text)


if __name__ == "__main__":
    unittest.main()
