"""Host regression tests for the actual RD03E C++ UART parser (requires g++)."""
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


def compiler():
    return shutil.which("clang++") or shutil.which("g++")


class RD03EProtocolTest(unittest.TestCase):
    @unittest.skipUnless(compiler(), "clang++ or g++ required")
    def test_wire_frames(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            stubs = {
                "core/component.h": """
#pragma once
#include <cstdint>
#include <string>
namespace esphome {
inline uint32_t now = 1000;
inline uint32_t millis() { return now; }
namespace setup_priority { constexpr float DATA = 600; }
class Component { public: virtual void setup() {} virtual void loop() {}
virtual void dump_config() {} virtual float get_setup_priority() const { return 0; } };
}
""",
                "core/log.h": """
#pragma once
#include <cstdio>
#include <string>
inline std::string logs;
#define ESP_LOGD(tag, fmt, ...) do { char b[1024]; snprintf(b, sizeof(b), fmt, ##__VA_ARGS__); logs += std::string(b) + "\\n"; } while (0)
#define ESP_LOGI ESP_LOGD
#define ESP_LOGW ESP_LOGD
#define ESP_LOGE ESP_LOGD
#define ESP_LOGV ESP_LOGD
#define ESP_LOGCONFIG ESP_LOGD
#define LOG_SENSOR(...)
#define LOG_BINARY_SENSOR(...)
""",
                "core/helpers.h": """
#pragma once
#include <string>
#include <cstdint>
namespace esphome { inline std::string format_hex_pretty(const uint8_t *, size_t) { return "hex"; } }
""",
                "components/uart/uart.h": """
#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>
namespace esphome::uart { class UARTDevice { public:
std::vector<uint8_t> tx;
int available() { return 0; } uint8_t read() { return 0; }
void write_byte(uint8_t b) { tx.push_back(b); }
void write_array(const uint8_t *p, size_t n) { tx.insert(tx.end(), p, p + n); } }; }
""",
                "components/sensor/sensor.h": """
#pragma once
namespace esphome::sensor { class Sensor { public: float state = -1; bool known = false;
bool has_state() const { return known; } void publish_state(float v) { state = v; known = true; } }; }
""",
                "components/binary_sensor/binary_sensor.h": """
#pragma once
namespace esphome::binary_sensor { class BinarySensor { public: bool state = false; bool known = false;
bool has_state() const { return known; } void publish_state(bool v) { state = v; known = true; } }; }
""",
            }
            for name, content in stubs.items():
                path = root / "esphome" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content)
            source = root / "test.cpp"
            source.write_text(r'''
#include "rd03e.h"
#include <cassert>
#include <cstring>
#include <vector>
using namespace esphome;
class Radar : public rd03e::RD03EComponent {
 public:
 using BootPhase = rd03e::RD03EComponent::BootPhase;
 void feed(const std::vector<uint8_t> &bytes) { for (auto b : bytes) process_byte_(b); }
 void ack(std::vector<uint8_t> payload) {
   std::vector<uint8_t> bytes{0xfd,0xfc,0xfb,0xfa,static_cast<uint8_t>(payload.size()),0};
   bytes.insert(bytes.end(),payload.begin(),payload.end());
   bytes.insert(bytes.end(),{4,3,2,1}); feed(bytes);
 }
 BootPhase boot_phase() const { return this->boot_phase_; }
 bool is_busy() const { return this->is_config_busy_(); }
};
static bool has_frame(const std::vector<uint8_t> &tx, const std::vector<uint8_t> &payload) {
  std::vector<uint8_t> f{0xfd, 0xfc, 0xfb, 0xfa, static_cast<uint8_t>(payload.size()), 0};
  f.insert(f.end(), payload.begin(), payload.end());
  f.insert(f.end(), {4, 3, 2, 1});
  if (tx.size() < f.size()) return false;
  for (size_t i = 0; i + f.size() <= tx.size(); i++) {
    if (std::equal(f.begin(), f.end(), tx.begin() + i)) return true;
  }
  return false;
}
int main() {
 Radar r; sensor::Sensor distance, motion; binary_sensor::BinarySensor presence;
 r.set_target_timeout(0);
 r.set_distance_sensor(&distance); r.set_motion_state_sensor(&motion); r.set_presence_sensor(&presence);
 r.feed({0xaa,0xaa,1,0x2c,1,0x55,0x55});
 assert(distance.state == 300 && motion.state == 1 && presence.state);
 now += 1000; r.feed({0xaa,0xaa,2,90,0,0x55,0x55});
 assert(distance.state == 90 && motion.state == 2 && presence.state);
 now += 1000; r.feed({0xaa,0xaa,0,0,0,0x55,0x55});
 assert(distance.state == 0 && motion.state == 0 && !presence.state);

 // Refresh detection on frames hidden by the publication throttle.
 r.set_target_timeout(3000); now = 10000;
 r.feed({0xaa,0xaa,1,150,0,0x55,0x55});
 now = 10950; r.feed({0xaa,0xaa,1,151,0,0x55,0x55});
 now = 11000; r.feed({0xaa,0xaa,0,0,0,0x55,0x55});
 assert(presence.state && distance.state == 151 && motion.state == 1);
 now = 13000; r.feed({0xaa,0xaa,0,0,0,0x55,0x55});
 assert(presence.state && distance.state == 151);
 now = 14000; r.feed({0xaa,0xaa,0,0,0,0x55,0x55});
 assert(!presence.state && distance.state == 0 && motion.state == 0);
 // Presence without a fresh range must not reuse a position indefinitely.
 now = 15000; r.feed({0xaa,0xaa,2,0,0,0x55,0x55});
 assert(presence.state && distance.state == 0 && motion.state == 2);
 // UART loss clears held state; the next empty frame cannot resurrect it.
 now = 16000; r.loop();
 assert(!presence.state && distance.state == 0 && motion.state == 0);
 now = 17000; r.feed({0xaa,0xaa,0,0,0,0x55,0x55});
 assert(!presence.state);
 // Compat 8B Enable ACK (status=0 ok, proto=1): Source tests/test_rd03e_protocol.py (commit 7f0d6ba, 2026-09-13).
 logs.clear(); r.ack({0xff,1,0,0,1,0,0,0});
 assert(logs.find("Enable config ACK") != std::string::npos && logs.find("ok=true") != std::string::npos);
 logs.clear(); r.ack({0xff,1,1,0,1,0,0,0});
 assert(logs.find("Enable config ACK") != std::string::npos && logs.find("ok=false") != std::string::npos);
 // Manual 4B Enable ACK (val=1 ok, val=0 fail): Source rd03e-通信协议.pdf V1.0.0 §5.2.2 p11-12.
 logs.clear(); r.ack({0xff,1,1,0});
 assert(logs.find("Enable config ACK") != std::string::npos && logs.find("ok=true") != std::string::npos);
 logs.clear(); r.ack({0xff,1,0,0});
 assert(logs.find("Enable config ACK") != std::string::npos && logs.find("ok=false") != std::string::npos);
 // Manual 8B Firmware Version ACK: Source rd03e-通信协议.pdf V1.0.0 §5.2.1 p11.
 logs.clear(); r.ack({0,1,4,0,2,0,3,0});
 assert(logs.find("Firmware version: 4.2.3") != std::string::npos);
 // Parameters ACK: manual 52B (§5.2.10 p16-17) & device-observed 54B (docs/rd03e/README.md, commit 7f0d6ba).
 for (bool separate_status : {false,true}) {
   std::vector<uint8_t> p{0x73,1};
   if (separate_status) p.insert(p.end(),{0,0});
   p.insert(p.end(),{0xcd,2,30,0,0xa9,1,30,0,20,0});
   p.resize(separate_status ? 54 : 52);
   logs.clear(); r.ack(p);
   assert(logs.find("motion=[30-717] micro=[30-425] vacancy=20") != std::string::npos);
 }
 logs.clear(); std::vector<uint8_t> failed(54); failed[0]=0x73; failed[1]=1; failed[2]=1;
 r.ack(failed); assert(logs.find("Read parameters failed") != std::string::npos);
 assert(logs.find("Params:") == std::string::npos);
 // A truncated ACK must not read beyond the received fields.
 logs.clear(); r.ack({0x73,1,0,0}); assert(logs.find("Params:") == std::string::npos);

 // Full manual boot chain (§5.2.1-§5.2.3): data -> FF 00 01 00 -> FF 01 01 00 -> 00 00 -> 8B ver -> FE 00 -> FE 01 01 00 -> kDone.
 now = 20000;
 Radar boot_r; sensor::Sensor boot_dist; binary_sensor::BinarySensor boot_pres;
 boot_r.set_distance_sensor(&boot_dist); boot_r.set_presence_sensor(&boot_pres);
 boot_r.setup();
 assert(boot_r.mwcp_radar_firmware_version() == nullptr);
 boot_r.feed({0xaa,0xaa,1,0x80,0,0x55,0x55});
 boot_r.loop();
 assert(boot_r.boot_phase() == Radar::BootPhase::kWaitEnable && boot_r.is_busy());
 assert(has_frame(boot_r.tx, {0xff,0,1,0}));
 boot_r.tx.clear();
 // Manual enable success frame FD FC FB FA 04 00 FF 01 01 00 04 03 02 01:
 boot_r.ack({0xff,1,1,0});
 // Unrelated 0x0173 right after 0x01FF in the same loop must not clobber 0x01FF.
 boot_r.ack({0x73,1,0,0});
 boot_r.loop();
 assert(boot_r.boot_phase() == Radar::BootPhase::kWaitFirmware);
 assert(has_frame(boot_r.tx, {0x00,0x00}));
 boot_r.tx.clear();
 // Late 0x01FF and unrelated 0x01FE must not advance kWaitFirmware.
 boot_r.ack({0xff,1,1,0});
 boot_r.ack({0xfe,1,1,0});
 boot_r.loop();
 assert(boot_r.boot_phase() == Radar::BootPhase::kWaitFirmware);
 assert(!has_frame(boot_r.tx, {0xfe,0x00}));
 // Manual firmware response (§5.2.1): 4.2.3
 boot_r.ack({0x00,0x01,0x04,0x00,0x02,0x00,0x03,0x00});
 boot_r.loop();
 assert(boot_r.mwcp_radar_firmware_version() != nullptr);
 assert(std::strcmp(boot_r.mwcp_radar_firmware_version(), "4.2.3") == 0);
 assert(boot_r.boot_phase() == Radar::BootPhase::kWaitEnd);
 assert(has_frame(boot_r.tx, {0xfe,0x00}));
 // Manual end-config success frame FD FC FB FA 04 00 FE 01 01 00 04 03 02 01:
 boot_r.ack({0xfe,1,1,0});
 boot_r.loop();
 assert(boot_r.boot_phase() == Radar::BootPhase::kDone && !boot_r.is_busy());
 // Telemetry continues cleanly after kDone:
 now = 21000;
 boot_r.feed({0xaa,0xaa,1,0x50,0,0x55,0x55});
 assert(boot_pres.state && boot_dist.state == 80);
 // Corrupt tail and unconfirmed 10B 0x0100 cannot pollute cached version:
 boot_r.feed({0xfd,0xfc,0xfb,0xfa,8,0,0,1,9,0,9,0,9,0,4,3,2,0x99});
 boot_r.ack({0,1,0,0,9,0,9,0,9,0});
 assert(std::strcmp(boot_r.mwcp_radar_firmware_version(), "4.2.3") == 0);
 // Manual end-config failure (FE 01 00 00) must fail rather than mark kDone:
 now = 30000;
 Radar end_fail;
 end_fail.setup();
 end_fail.feed({0xaa,0xaa,1,0x80,0,0x55,0x55}); end_fail.loop();
 end_fail.ack({0xff,1,1,0}); end_fail.loop();
 end_fail.ack({0,1,1,0,2,0,3,0}); end_fail.loop();
 end_fail.ack({0xfe,1,0,0}); end_fail.loop();
 assert(end_fail.boot_phase() == Radar::BootPhase::kFailed && !end_fail.is_busy());
}
''')
            binary = root / ("test.exe" if os.name == "nt" else "test")
            component = ROOT / "components" / "rd03e"
            host = ROOT / "components" / "mmwave_host"
            subprocess.run(
                [
                    compiler(),
                    "-std=c++17",
                    "-Wall",
                    "-Wextra",
                    "-D_USE_MATH_DEFINES",
                    "-static-libgcc",
                    "-static-libstdc++",
                    "-I",
                    str(root),
                    "-I",
                    str(component),
                    "-I",
                    str(host),
                    str(source),
                    str(component / "rd03e.cpp"),
                    "-o",
                    str(binary),
                ],
                check=True,
            )
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
