"""Compile the actual patched WiFiComponent gate against state/ownership cases."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ScanComponentGateTest(unittest.TestCase):
    def test_scan_lifecycle_clock_order_and_ownership(self):
        patch = (ROOT / "patches/esphome-2026.9.1-wifi-scan-ownership.patch").read_text(encoding="utf-8")
        start = patch.index("+++ b/esphome/components/wifi/wifi_scan_ownership.h")
        header = []
        for line in patch[start:].splitlines()[1:]:
            if line.startswith("diff --git"):
                break
            if line.startswith("+"):
                header.append(line[1:])
        compiler = os.environ.get("MWCP_GPP") or shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++ compiler required for the scan lifecycle regression")
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            (directory / "wifi_scan_ownership.h").write_text("\n".join(header) + "\n", encoding="utf-8")
            executable = directory / ("lifecycle.exe" if os.name == "nt" else "lifecycle")
            subprocess.run([
                compiler, "-std=c++14", "-Wall", "-Wextra", "-Werror",
                "-I" + str(directory), "-I" + str(ROOT / "components/mmwave_host"),
                "-I" + str(ROOT / "protocol/cpp"),
                str(ROOT / "protocol/cpp/mwcp_scan_lifecycle_test.cpp"),
                str(ROOT / "components/mmwave_host/mwcp_wifi_adapter.cpp"),
                "-o", str(executable),
            ], check=True, timeout=60)
            subprocess.run([str(executable)], check=True, timeout=10)

    def test_ap_only_stale_state_and_real_radio_ownership(self):
        patch = (ROOT / "patches/esphome-2026.9.1-wifi-scan-ownership.patch").read_text(encoding="utf-8")
        added = "\n".join(line[1:] for line in patch.splitlines() if line.startswith("+") and not line.startswith("+++"))
        start = added.index("bool WiFiComponent::scan_component_allowed_(void *self)")
        function = added[start:added.index("\n}", start) + 2]
        header_start = patch.index("+++ b/esphome/components/wifi/wifi_scan_ownership.h")
        header = []
        for line in patch[header_start:].splitlines()[1:]:
            if line.startswith("diff --git"):
                break
            if line.startswith("+"):
                header.append(line[1:])
        compiler = os.environ.get("MWCP_GPP") or shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++ compiler required for the scan state regression")
        source = """
#include "wifi_scan_ownership.h"
enum { WIFI_COMPONENT_STATE_STA_SCANNING, WIFI_COMPONENT_STATE_STA_CONNECTING, CONNECTED, AP };
struct WiFiComponent {
  int state_ = WIFI_COMPONENT_STATE_STA_SCANNING;
  bool station = false, disabled = false, roaming = false;
  int driver_calls = 0;
  bool has_sta() { return station; }
  bool is_disabled() { return disabled; }
  bool is_roaming() { return roaming; }
  static bool scan_component_allowed_(void *);
};
""" + function + """
static bool driver(void *p, bool) { ++static_cast<WiFiComponent *>(p)->driver_calls; return true; }
int main() {
  using namespace esphome::wifi;
  WiFiComponent wifi;
  ScanCoordinator coordinator;
  ScanHost host{WiFiComponent::scan_component_allowed_, driver, &wifi};
  uint32_t generation = 0;
  // The AP-only bootstrap scan is still in flight: stale public state must
  // not bypass actual ownership.
  if (coordinator.start_background(host, false) != ScanStartResult::kStarted) return 1;
  if (coordinator.start_component(host, false, &generation) == ScanStartResult::kStarted) return 2;
  if (wifi.driver_calls != 1) return 3;
  // Completion releases ownership; public STA_SCANNING remains unchanged.
  coordinator.take_completion(&generation);
  if (coordinator.start_component(host, false, &generation) != ScanStartResult::kStarted) return 4;
  coordinator.take_completion(&generation);
  wifi.station = true;
  if (WiFiComponent::scan_component_allowed_(&wifi)) return 5;
  wifi.state_ = WIFI_COMPONENT_STATE_STA_CONNECTING;
  if (WiFiComponent::scan_component_allowed_(&wifi)) return 6;
  wifi.state_ = CONNECTED;
  if (!WiFiComponent::scan_component_allowed_(&wifi)) return 7;
  wifi.disabled = true;
  if (WiFiComponent::scan_component_allowed_(&wifi)) return 8;
  wifi.disabled = false; wifi.roaming = true;
  if (WiFiComponent::scan_component_allowed_(&wifi)) return 9;
  return 0;
}
"""
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            (directory / "wifi_scan_ownership.h").write_text("\n".join(header) + "\n", encoding="utf-8")
            (directory / "test.cpp").write_text(source, encoding="utf-8")
            executable = directory / ("test.exe" if os.name == "nt" else "test")
            subprocess.run([compiler, "-std=c++14", "-Wall", "-Wextra", "-Werror", str(directory / "test.cpp"), "-o", str(executable)], check=True, timeout=60)
            subprocess.run([str(executable)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
