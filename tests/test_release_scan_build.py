"""The publisher must reject the stock fallback before invoking compilation."""
import importlib.util
from pathlib import Path
import sys
import tempfile
import types
import unittest
from unittest.mock import patch

SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
spec = importlib.util.spec_from_file_location("release_build_entry", SCRIPTS / "release_build_entry.py")
entry = importlib.util.module_from_spec(spec)
spec.loader.exec_module(entry)
patch_spec = importlib.util.spec_from_file_location("scan_patch", SCRIPTS / "apply_esphome_patch.py")
applicator = importlib.util.module_from_spec(patch_spec)
patch_spec.loader.exec_module(applicator)


class ReleaseScanBuildTest(unittest.TestCase):
    def run_entry(self, state="patched", version="2026.9.1", compile_result=0):
        fake_patch = types.SimpleNamespace(
            PINNED_VERSION="2026.9.1", read_version=lambda _: version, classify=lambda _: state)
        with (
            patch.dict(sys.modules, {
                "esphome": types.SimpleNamespace(__file__="/test/esphome/__init__.py"),
                "apply_esphome_patch": fake_patch,
            }),
            patch.object(sys, "argv", ["wrapper", "tests/r60.yaml", "--complete-manifest"]),
            patch.object(entry.subprocess, "call", return_value=compile_result) as run,
        ):
            try:
                result = entry.main()
            except SystemExit:
                run.assert_not_called()
                raise
            run.assert_called_once_with([sys.executable, "/entrypoint.py", "tests/r60.yaml", "--complete-manifest"])
            return result

    def test_pristine_and_wrong_version_never_compile(self):
        with self.assertRaises(SystemExit):
            self.run_entry(state="pristine")
        with self.assertRaises(SystemExit):
            self.run_entry(version="2026.10.0")

    def test_verified_build_preserves_upstream_arguments_and_failure(self):
        self.assertEqual(self.run_entry(), 0)
        self.assertEqual(self.run_entry(compile_result=9), 9)

    def test_windows_patch_is_normalized_without_rewriting_tracked_file(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            package = directory / "esphome"
            package.mkdir()
            (package / "const.py").write_text("", encoding="utf-8")
            source = directory / "ownership.patch"
            source.write_bytes(b"first\r\nsecond\r\n")

            def check_command(command, **kwargs):
                self.assertIn("--check", command)
                self.assertEqual(Path(command[-1]).read_bytes(), b"first\nsecond\n")
                self.assertEqual(source.read_bytes(), b"first\r\nsecond\r\n")
                self.assertEqual(kwargs["cwd"], directory)
                return types.SimpleNamespace(returncode=0, stderr="")

            with (
                patch.object(applicator, "PATCH_PATH", source),
                patch.object(applicator, "read_version", return_value="2026.9.1"),
                patch.object(applicator, "classify", return_value="pristine"),
                patch.object(applicator.subprocess, "run", side_effect=check_command) as run,
                patch.object(sys, "argv", ["apply", "--esphome-package", str(package), "--check"]),
            ):
                self.assertEqual(applicator.main(), 0)
                run.assert_called_once()


if __name__ == "__main__":
    unittest.main()
