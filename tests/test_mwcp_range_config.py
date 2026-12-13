"""Run the production MWCP configuration/persistence regression without devices."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
COMPILER = os.environ.get("MWCP_GPP") or shutil.which("clang++") or shutil.which("g++")


class RangeConfigTest(unittest.TestCase):
    def test_merged_ha_actions_do_not_replay_legacy_setters(self):
        try:
            from esphome import config
            from esphome.core import CORE
        except ImportError:
            self.skipTest("ESPHome required for actual package merge")
        keys = {
            "num_radar_x": "install.x_cm", "num_radar_y": "install.y_cm",
            "num_radar_z": "install.z_cm", "num_yaw": "install.yaw_deg",
            "num_pitch": "install.pitch_deg", "num_roll": "install.roll_deg",
            "num_distance_min": "range.min_cm", "num_distance_max": "range.max_cm",
            "num_area_split": "areas.split_cm", "num_area_confirm": "areas.confirm_s",
            "num_area_clear": "areas.clear_s", "num_area_pass_speed": "areas.pass_speed_cm_s",
        }
        try:
            for model in ("ld2410b", "ld2410c", "ld2411s", "ld2412", "ld2420", "rd03e"):
                with self.subTest(model=model):
                    CORE.reset()
                    CORE.config_path = ROOT / f"tests/{model}-esp32c3.factory.yaml"
                    CORE.dashboard = None
                    merged = config.load_config(command_line_substitutions={})
                    numbers = {str(item["id"]): item for item in merged["number"]}
                    for name, key in keys.items():
                        actions = numbers[name]["set_action"]
                        if isinstance(actions, dict) and "then" in actions:
                            actions = actions["then"]
                        if isinstance(actions, dict):
                            actions = [actions]
                        if len(actions) == 1 and "then" in actions[0]:
                            actions = actions[0]["then"]
                        self.assertEqual(len(actions), 1, f"{model}/{name}: appended legacy write")
                        body = str(actions[0]["lambda"])
                        self.assertIn(f'submit_number("{key}", x)', body)
                        self.assertNotIn(" = x", body)
                        self.assertNotIn("publish_state(x)", body)
                    self.assertEqual(numbers["num_radar_z"]["max_value"], 600)
        finally:
            CORE.reset()

    @unittest.skipUnless(COMPILER, "C++ compiler required")
    def test_production_transactions(self):
        with tempfile.TemporaryDirectory() as output:
            exe = Path(output) / "service-test.exe"
            command = [
                COMPILER, "-std=c++14",
                "-I", "components/mmwave_host", "-I", "protocol/cpp",
                "protocol/cpp/mwcp_service_test.cpp",
                "components/mmwave_host/mwcp_service.cpp",
                "protocol/cpp/mwcp_codec.cpp", "protocol/cpp/mwcp_json.cpp",
                "-o", str(exe),
            ]
            built = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stderr[-4000:])
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
