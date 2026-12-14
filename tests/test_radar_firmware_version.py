"""Host C++ regression tests for all 11 accepted radar firmware version adapters -> MWCP Service."""
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]


def _compiler() -> str | None:
    return shutil.which("clang++") or shutil.which("g++")


class RadarFirmwareVersionTest(unittest.TestCase):
    @unittest.skipUnless(_compiler(), "C++ compiler required for native 11-model firmware regression")
    def test_all_11_models_and_mwcp_service(self):
        compiler = _compiler()
        assert compiler is not None
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            stubs = {
                "core/component.h": """
#pragma once
#include "esphome/core/log.h"
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>
using std::strtol;
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
namespace esphome {
inline uint32_t now_ms = 1000;
inline uint32_t millis() { return now_ms; }
inline void delay(uint32_t ms) { now_ms += ms; }
inline void delay_microseconds_safe(uint32_t) {}
namespace setup_priority {
constexpr float DATA = 600;
constexpr float BUS = 700;
}  // namespace setup_priority
struct ScheduledTimeout {
  std::string name;
  uint32_t due_ms;
  std::function<void()> cb;
};
inline std::vector<ScheduledTimeout> g_timeouts;
inline void clear_timeouts() { g_timeouts.clear(); }
class Component {
 public:
  virtual ~Component() = default;
  virtual void setup() {}
  virtual void loop() {}
  virtual void dump_config() {}
  virtual float get_setup_priority() const { return 0; }
  void mark_failed() { failed_ = true; }
  bool is_failed() const { return failed_; }
  void set_timeout(const std::string &name, uint32_t ms, std::function<void()> cb) {
    for (auto it = g_timeouts.begin(); it != g_timeouts.end();) {
      if (!name.empty() && it->name == name)
        it = g_timeouts.erase(it);
      else
        ++it;
    }
    g_timeouts.push_back({name, now_ms + ms, std::move(cb)});
  }
  void set_timeout(uint32_t ms, std::function<void()> cb) { set_timeout("", ms, std::move(cb)); }
 protected:
  bool failed_{false};
};
inline void advance_to(uint32_t target_ms) {
  while (true) {
    int best = -1;
    for (size_t i = 0; i < g_timeouts.size(); i++) {
      if (g_timeouts[i].due_ms <= target_ms &&
          (best < 0 || g_timeouts[i].due_ms < g_timeouts[static_cast<size_t>(best)].due_ms)) {
        best = static_cast<int>(i);
      }
    }
    if (best < 0) break;
    auto item = g_timeouts[static_cast<size_t>(best)];
    g_timeouts.erase(g_timeouts.begin() + best);
    if (item.due_ms > now_ms) now_ms = item.due_ms;
    item.cb();
  }
  if (target_ms > now_ms) now_ms = target_ms;
}
}
""",
                "core/log.h": """
#pragma once
#include <cstdio>
#define ESP_LOGD(...)
#define ESP_LOGI(...)
#define ESP_LOGW(...)
#define ESP_LOGE(...)
#define ESP_LOGV(...)
#define ESP_LOGCONFIG(...)
#define ESP_LOG_MSG_COMM_FAIL "comm failed"
#define LOG_SENSOR(...)
#define LOG_BINARY_SENSOR(...)
#define LOG_TEXT_SENSOR(...)
#define LOG_SWITCH(...)
#define LOG_SELECT(...)
#define LOG_NUMBER(...)
#define LOG_BUTTON(...)
""",
                "core/application.h": """
#pragma once
#include "esphome/core/component.h"
namespace esphome {
class Application {
 public:
  uint32_t get_loop_component_start_time() const { return millis(); }
};
inline Application App;
}
""",
                "core/automation.h": """
#pragma once
namespace esphome {
template<typename... Ts> class Trigger {
 public:
  void trigger(Ts...) {}
};
template<typename... Ts> class Action {};
template<typename T> class Parented {
 public:
  void set_parent(T *p) { parent_ = p; }
 protected:
  T *parent_{nullptr};
};
}
""",
                "core/helpers.h": """
#pragma once
#include <cstdint>
#include <string>
namespace esphome {
inline std::string format_hex_pretty(const uint8_t *, size_t) { return "hex"; }
}
""",
                "components/uart/uart.h": """
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>
namespace esphome::uart {
class UARTDevice {
 public:
  std::vector<uint8_t> rx;
  size_t rx_pos = 0;
  std::vector<uint8_t> tx;
  std::function<void(const uint8_t *, size_t)> on_tx;
  void push_rx(const std::vector<uint8_t> &bytes) { rx.insert(rx.end(), bytes.begin(), bytes.end()); }
  int available() const { return rx_pos < rx.size() ? static_cast<int>(rx.size() - rx_pos) : 0; }
  uint8_t read() { return rx_pos < rx.size() ? rx[rx_pos++] : 0; }
  bool read_byte(uint8_t *b) {
    if (rx_pos >= rx.size()) return false;
    *b = rx[rx_pos++];
    return true;
  }
  bool read_array(uint8_t *dst, size_t len) {
    if (static_cast<size_t>(available()) < len) return false;
    std::memcpy(dst, rx.data() + rx_pos, len);
    rx_pos += len;
    return true;
  }
  void write_byte(uint8_t b) {
    tx.push_back(b);
    if (on_tx) on_tx(&b, 1);
  }
  void write_array(const uint8_t *p, size_t n) {
    tx.insert(tx.end(), p, p + n);
    if (on_tx) on_tx(p, n);
  }
  void write_str(const char *) {}
};
}
""",
                "components/sensor/sensor.h": """
#pragma once
#include <cmath>
namespace esphome::sensor {
class Sensor {
 public:
  float state = NAN;
  bool known = false;
  bool has_state() const { return known; }
  void publish_state(float v) { state = v; known = true; }
};
}
""",
                "components/binary_sensor/binary_sensor.h": """
#pragma once
namespace esphome::binary_sensor {
class BinarySensor {
 public:
  bool state = false;
  bool known = false;
  bool has_state() const { return known; }
  void publish_state(bool v) { state = v; known = true; }
};
}
""",
                "components/text_sensor/text_sensor.h": """
#pragma once
#include <string>
namespace esphome::text_sensor {
class TextSensor {
 public:
  std::string state;
  int publishes = 0;
  void publish_state(const std::string &v) { state = v; publishes++; }
};
}
""",
                "components/button/button.h": """
#pragma once
namespace esphome::button {
class Button { public: virtual ~Button() = default; virtual void press_action() {} };
}
""",
                "components/switch/switch.h": """
#pragma once
namespace esphome::switch_ {
class Switch {
 public:
  virtual ~Switch() = default;
  bool state = false;
  virtual void write_state(bool) {}
  void publish_state(bool v) { state = v; }
};
}
""",
            }
            for name, content in stubs.items():
                path = root / "esphome" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content, encoding="utf-8")

            common_h = root / "test_common.h"
            common_h.write_text(r'''
#pragma once
#include "mwcp_service.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace esphome;

inline mwcp_host::Identity make_ident(const char *model, const char *dim) {
  mwcp_host::Identity id{};
  id.device_id = "dev-fw-test";
  id.configured_model = model;
  id.dimension = dim;
  id.firmware_version = "0.1.0-alpha.15";
  id.git_sha = "deadbeef";
  id.release_channel = "development";
  id.build_profile = "baseline";
  id.cap_revision = "cap-v1";
  id.max_targets = 1;
  return id;
}

inline bool rpc(mwcp_host::Service &svc, uint32_t now, uint32_t sid, uint32_t req_id, uint16_t code,
                const char *json, char *out, size_t out_cap, uint32_t *out_sid = nullptr) {
  uint32_t next_sid = sid;
  const bool sent = svc.handle(now, sid, req_id, code,
                               reinterpret_cast<const uint8_t *>(json), std::strlen(json),
                               out, out_cap, &next_sid);
  if (out_sid) *out_sid = next_sid;
  return sent;
}

inline std::vector<uint8_t> r60_frame(uint8_t ctrl, uint8_t cmd, const std::vector<uint8_t> &payload,
                                      bool bad_sum = false) {
  std::vector<uint8_t> f{0x53, 0x59, ctrl, cmd,
                         static_cast<uint8_t>(payload.size() >> 8),
                         static_cast<uint8_t>(payload.size() & 0xFF)};
  f.insert(f.end(), payload.begin(), payload.end());
  uint8_t sum = 0;
  for (uint8_t b : f) sum = static_cast<uint8_t>(sum + b);
  f.push_back(bad_sum ? static_cast<uint8_t>(sum ^ 0xFF) : sum);
  f.push_back(0x54);
  f.push_back(0x43);
  return f;
}

inline std::vector<uint8_t> hilink_frame(const std::vector<uint8_t> &inner) {
  std::vector<uint8_t> f{0xFD, 0xFC, 0xFB, 0xFA,
                         static_cast<uint8_t>(inner.size() & 0xFF),
                         static_cast<uint8_t>(inner.size() >> 8)};
  f.insert(f.end(), inner.begin(), inner.end());
  f.insert(f.end(), {0x04, 0x03, 0x02, 0x01});
  return f;
}

inline bool tx_contains(const std::vector<uint8_t> &tx, const std::vector<uint8_t> &pat) {
  if (tx.size() < pat.size()) return false;
  for (size_t i = 0; i + pat.size() <= tx.size(); i++) {
    if (std::memcmp(tx.data() + i, pat.data(), pat.size()) == 0) return true;
  }
  return false;
}

inline void sync_host_fw(esphome::mmwave_host::MwcpRadar &r, mwcp_host::Service &svc, uint32_t &last_rev) {
  const uint32_t rev = r.mwcp_radar_firmware_revision();
  if (rev != last_rev) {
    last_rev = rev;
    svc.set_radar_firmware_version(r.mwcp_radar_firmware_version());
  }
}
''', encoding="utf-8")

            cases = {
                "r60abd1": (["r60abd1/r60abd1.cpp"], r'''
#include "r60abd1.h"
#include "test_common.h"
int main() {
  clear_timeouts();
  now_ms = 1000;
  r60abd1::R60ABD1Component r;
  r.setup();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(r60_frame(0x02, 0x01, {'R', '6', '0', 'A', 'B', 'D', '1'}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(r60_frame(0x02, 0xA4, {'B', 'A', 'D'}, true));
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(r60_frame(0x02, 0x04, {'G', '6', 0x01, '1'}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(r60_frame(0x05, 0x01, {0x0F}));
  r.loop();
  r.tx.clear();
  advance_to(now_ms + 700);
  const std::vector<uint8_t> fw_q = r60_frame(0x02, 0xA4, {0x0F});
  assert(tx_contains(r.tx, fw_q));
  r.push_rx(r60_frame(0x02, 0xA4, {' ', 'G', '6', '0', 'S', 'M', '1', 'S', 'Y', 'v', '0', '1', '0', '1', '0', '7', 0x00}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(r.mwcp_radar_firmware_version(), "G60SM1SYv010107") == 0);
  bool saw_present = false;
  r.mwcp_set_observer([](const mwcp_host::MwcpSample &s, void *u) {
    if (s.r60_kind == 1 && s.presence) *static_cast<bool *>(u) = true;
  }, &saw_present);
  r.push_rx(r60_frame(0x80, 0x01, {0x01}));
  r.loop();
  assert(saw_present);
  r.reset_module();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  clear_timeouts();
  r.tx.clear();
  now_ms = 5000;
  r.setup();
  r.tx.clear();
  for (uint32_t t = 5500; t <= 20000; t += 500) {
    now_ms = t;
    r.loop();
  }
  size_t hits = 0;
  for (size_t i = 0; i + fw_q.size() <= r.tx.size(); i++) {
    if (std::memcmp(r.tx.data() + i, fw_q.data(), fw_q.size()) == 0) hits++;
  }
  assert(hits == 3);
  return 0;
}
'''),
                "ld2410b": (["ld2410b/ld2410b.cpp"], r'''
#include "ld2410b.h"
#include "test_common.h"
int main() {
  ld2410b::LD2410BComponent r;
  text_sensor::TextSensor fw_ts;
  r.set_firmware_version_sensor(&fw_ts);
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x00, 0x01, 0x02, 0x01}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(hilink_frame({0xA0, 0x01, 0x01, 0x00, 0x00, 0x01, 0x02, 0x01, 0x16, 0x24, 0x06, 0x22}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x00, 0x01, 0x02, 0x01, 0x16, 0x24, 0x06, 0x22}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(r.mwcp_radar_firmware_version(), "V1.02.22062416") == 0);
  assert(fw_ts.state == "V1.02.22062416");
  r.restart_module();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  return 0;
}
'''),
                "ld2410c": (["ld2410c/ld2410c.cpp"], r'''
#include "ld2410c.h"
#include "test_common.h"
int main() {
  ld2410c::LD2410CComponent r;
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x00, 0x01, 0x10, 0x02, 0x10, 0x09, 0x04, 0x24}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(r.mwcp_radar_firmware_version(), "V2.10.24040910") == 0);
  r.restart_module();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  return 0;
}
'''),
                "ld2411s": (["ld2411s/ld2411s.cpp"], r'''
#include "ld2411s.h"
#include "test_common.h"
class TestLD2411S : public ld2411s::LD2411SComponent {
 public:
  bool is_busy() const { return this->is_config_busy_(); }
};
int main() {
  clear_timeouts();
  now_ms = 1000;
  TestLD2411S r;
  binary_sensor::BinarySensor pres;
  r.set_presence_sensor(&pres);
  bool saw_presence = false;
  r.mwcp_set_observer([](const mwcp_host::MwcpSample &s, void *u) {
    if (s.has_presence && s.presence) *static_cast<bool *>(u) = true;
  }, &saw_presence);
  r.setup();
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  assert(r.tx.empty());
  r.push_rx({0xAA, 0xAA, 0x01, 0x50, 0x00, 0x55, 0x55});
  r.loop();
  assert(saw_presence && r.is_busy());
  assert(tx_contains(r.tx, hilink_frame({0xFF, 0x00, 0x01, 0x00})));
  r.tx.clear();
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x02, 0x00, 0x20, 0x00}));
  r.loop();
  assert(tx_contains(r.tx, hilink_frame({0xA0, 0x00})));
  r.tx.clear();
  r.push_rx(hilink_frame({0xA0, 0x01, 0x01, 0x00, 0x00, 0x01, 0x07, 0x01, 0x16, 0x15, 0x09, 0x22}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  assert(tx_contains(r.tx, hilink_frame({0xFE, 0x00})));

  now_ms = 5000;
  TestLD2411S ok_r;
  binary_sensor::BinarySensor ok_pres;
  ok_r.set_presence_sensor(&ok_pres);
  ok_r.setup();
  ok_r.push_rx({0xAA, 0xAA, 0x01, 0x50, 0x00, 0x55, 0x55});
  ok_r.loop();
  now_ms = 5200;
  ok_r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x02, 0x00, 0x20, 0x00}));
  ok_r.loop();
  now_ms = 6500;
  ok_r.loop();
  assert(ok_pres.state == true);
  ok_r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x00, 0x01, 0x07, 0x01, 0x16, 0x15, 0x09, 0x22}));
  ok_r.loop();
  assert(ok_r.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(ok_r.mwcp_radar_firmware_version(), "V1.07.22091516") == 0);
  assert(tx_contains(ok_r.tx, hilink_frame({0xFE, 0x00})));
  ok_r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  ok_r.loop();
  assert(!ok_r.is_busy());
  ok_r.push_rx({0xAA, 0xAA, 0x00, 0x00, 0x00, 0x55, 0x55});
  ok_r.loop();
  assert(ok_pres.state == false);
  return 0;
}
'''),
                "ld2412": (["ld2412/ld2412.cpp"], r'''
#include "ld2412.h"
#include "test_common.h"
int main() {
  clear_timeouts();
  now_ms = 1000;
  ld2412::ld2412Component r;
  mwcp_host::Service svc;
  svc.begin(make_ident("ld2412", "1D"), "abcdef0123456789abcdef0123456789");
  uint32_t last_rev = r.mwcp_radar_firmware_revision();
  r.setup();
  r.loop();

  char out[2048];
  uint32_t sid = 0;
  assert(rpc(svc, 1000, 0, 1, 0x0001,
             "{\"client\":{\"name\":\"c\",\"version\":\"1\"},\"nonce\":\"00000000000000000000000000000000\","
             "\"protocol\":{\"major\":1,\"minor_max\":0},\"max_payload\":4096}",
             out, sizeof(out), &sid));
  assert(rpc(svc, 1010, sid, 2, 0x0030, "{\"streams\":[{\"id\":\"status\",\"max_rate_hz\":10}]}", out, sizeof(out)));
  assert(rpc(svc, 1020, sid, 3, 0x0010, "{}", out, sizeof(out)));
  assert(std::strstr(out, "\"radar_firmware_version\":null") != nullptr);

  r.push_rx({0xF4, 0xF3, 0xF2, 0xF1, 0x0D, 0x00, 0x02, 0xAA, 0x01, 0x51, 0x00,
             0x14, 0x64, 0x00, 0x0A, 0x3C, 0x00, 0x55, 0x00, 0xF8, 0xF7, 0xF6, 0xF5});
  r.loop();
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop();
  r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x12, 0x24, 0x10, 0x01, 0x10, 0x18, 0x04, 0x24}));
  r.loop();
  sync_host_fw(r, svc, last_rev);
  svc.poll(1200);

  char ev[2048];
  uint16_t ev_code = 0;
  assert(svc.next_event(ev, sizeof(ev), &ev_code) && ev_code == 0x8002);
  assert(std::strstr(ev, "\"radar_firmware_version\":\"V1.10.24041810\"") != nullptr);
  assert(rpc(svc, 1250, sid, 4, 0x0010, "{}", out, sizeof(out)));
  assert(std::strstr(out, "\"radar_firmware_version\":\"V1.10.24041810\"") != nullptr);
  assert(std::strstr(out, "\"firmware_version\":\"0.1.0-alpha.15\"") != nullptr);
  return 0;
}
'''),
                "ld2420": (["ld2420/ld2420.cpp"], r'''
#include "ld2420.h"
#include "test_common.h"
int main() {
  now_ms = 1000;
  ld2420::LD2420Component r;
  assert(r.mwcp_radar_firmware_version() == nullptr);
  std::vector<uint8_t> req_buf;
  r.on_tx = [&](const uint8_t *p, size_t n) {
    req_buf.insert(req_buf.end(), p, p + n);
    if (req_buf.size() >= 10) {
      const uint16_t flen = static_cast<uint16_t>(req_buf[4]) | (static_cast<uint16_t>(req_buf[5]) << 8);
      if (req_buf.size() >= static_cast<size_t>(6 + flen + 4)) {
        const uint16_t cmd = static_cast<uint16_t>(req_buf[6]) | (static_cast<uint16_t>(req_buf[7]) << 8);
        if (cmd == 0x00FF) {
          r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x01}));
        } else if (cmd == 0x0000 && flen == 2) {
          r.push_rx(hilink_frame({0x00, 0x01, 0x00, 0x00, 0x06, 0x00, 'v', '1', '.', '5', '.', '5'}));
        } else if (cmd == 0x0008) {
          r.push_rx(hilink_frame({0x08, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}));
        } else {
          r.push_rx(hilink_frame({static_cast<uint8_t>(cmd & 0xFF), 0x01, 0x00, 0x00}));
        }
        req_buf.clear();
      }
    }
  };
  r.setup();
  assert(r.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(r.mwcp_radar_firmware_version(), "v1.5.5") == 0);
  r.ld2420_restart();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.on_tx = nullptr;
  r.rx.clear();
  r.rx_pos = 0;
  r.push_rx(hilink_frame({0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 'v', '1', '.', '5', '.', '5'}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(hilink_frame({0x00, 0x01, 0x00, 0x00, 0x20, 0x00, 'v', '1', '.', '5'}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(hilink_frame({0x00, 0x01, 0x00, 0x00, 0x04, 0x00, 'v', '1', 0x07, '5'}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  return 0;
}
'''),
                "ld2450": (["ld2450/ld2450.cpp"], r'''
#include "ld2450.h"
#include "test_common.h"
int main() {
  clear_timeouts();
  now_ms = 1000;
  ld2450::LD2450Component r;
  r.setup();
  advance_to(2500);
  assert(tx_contains(r.tx, hilink_frame({0xA0, 0x00})));
  r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x00, 0x00, 0x0A, 0x01, 0x17, 0x20, 0x06, 0x23}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(r.mwcp_radar_firmware_version(), "V1.0A.23062017") == 0);
  r.restart_module();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  return 0;
}
'''),
                "ld2452": (["ld2452/ld2452.cpp"], r'''
#include "ld2452.h"
#include "test_common.h"
int main() {
  clear_timeouts();
  now_ms = 1000;
  ld2452::LD2452Component r;
  r.setup();
  advance_to(5000);
  assert(!tx_contains(r.tx, hilink_frame({0xA0, 0x00})));
  assert(tx_contains(r.tx, hilink_frame({0x91, 0x00})));
  r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x00, 0x00, 0x02, 0x01, 0x16, 0x24, 0x06, 0x22}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  return 0;
}
'''),
                "ld2453": (["ld2453/ld2453.cpp"], r'''
#include "ld2453.h"
#include "test_common.h"
int main() {
  clear_timeouts();
  now_ms = 1000;
  ld2453::LD2453Component r;
  r.setup();
  now_ms = 1600;
  r.loop();
  assert(tx_contains(r.tx, hilink_frame({0xFF, 0x00, 0x01, 0x00})));
  r.tx.clear();
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00}));
  r.loop();
  assert(tx_contains(r.tx, hilink_frame({0xA0, 0x00})));
  r.tx.clear();
  r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(r.mwcp_radar_firmware_version(), "V1.1.0") == 0);
  assert(tx_contains(r.tx, hilink_frame({0xFE, 0x00})));
  r.restart_module();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x00, 0x01, 0x02, 0x01, 0x01, 0x02, 0x03, 0x04}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(r.mwcp_radar_firmware_version(), "V1.02.04030201") == 0);
  return 0;
}
'''),
                "ld2454": (["ld2454/ld2454.cpp"], r'''
#include "ld2454.h"
#include "test_common.h"
int main() {
  clear_timeouts();
  now_ms = 1000;
  ld2454::LD2454Component r;
  r.setup();
  r.tx.clear();
  now_ms = 1600;
  r.loop();
  assert(tx_contains(r.tx, hilink_frame({0xFF, 0x00, 0x01, 0x00})));
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00}));
  r.loop();
  assert(tx_contains(r.tx, hilink_frame({0xA0, 0x00})));
  r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop();
  assert(r.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(r.mwcp_radar_firmware_version(), "V1.1.0") == 0);
  assert(tx_contains(r.tx, hilink_frame({0xFE, 0x00})));
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop();
  r.restart_module();
  assert(r.mwcp_radar_firmware_version() == nullptr);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00}));
  r.loop();
  r.push_rx(hilink_frame({0xA3, 0x01, 0x00, 0x00}));
  r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop();
  r.tx.clear();
  now_ms = 3700;
  r.loop();
  assert(tx_contains(r.tx, hilink_frame({0xFF, 0x00, 0x01, 0x00})));
  r.tx.clear();
  now_ms = 5300;
  r.loop();
  assert(tx_contains(r.tx, hilink_frame({0xFE, 0x00})));
  return 0;
}
'''),
                "rd03e": (["rd03e/rd03e.cpp"], r'''
#include "rd03e.h"
#include "test_common.h"
class TestRD03E : public rd03e::RD03EComponent {
 public:
  using RD03EComponent::BootPhase;
  bool is_busy() const { return this->is_config_busy_(); }
  BootPhase phase() const { return this->boot_phase_; }
};

static size_t count_frame(const std::vector<uint8_t> &tx, const std::vector<uint8_t> &inner) {
  const std::vector<uint8_t> f = hilink_frame(inner);
  if (tx.size() < f.size()) return 0;
  size_t hits = 0;
  for (size_t i = 0; i + f.size() <= tx.size();) {
    if (std::equal(f.begin(), f.end(), tx.begin() + i)) {
      hits++;
      i += f.size();
    } else {
      i++;
    }
  }
  return hits;
}

int main() {
  // A. Manual V1.0.0 (§5.2.1-§5.2.3, p11-12) full success chain + MWCP bridge + telemetry continuity.
  clear_timeouts();
  now_ms = 1000;
  TestRD03E manual_r;
  binary_sensor::BinarySensor pres;
  sensor::Sensor dist;
  manual_r.set_target_timeout(0);
  manual_r.set_presence_sensor(&pres);
  manual_r.set_distance_sensor(&dist);
  mwcp_host::Service svc;
  svc.begin(make_ident("rd03e", "1D"), "abcdef0123456789abcdef0123456789");
  uint32_t last_rev = manual_r.mwcp_radar_firmware_revision();
  manual_r.setup();
  manual_r.loop();

  char out[2048];
  uint32_t sid = 0;
  assert(rpc(svc, 1000, 0, 1, 0x0001,
             "{\"client\":{\"name\":\"c\",\"version\":\"1\"},\"nonce\":\"00000000000000000000000000000000\","
             "\"protocol\":{\"major\":1,\"minor_max\":0},\"max_payload\":4096}",
             out, sizeof(out), &sid));
  assert(rpc(svc, 1010, sid, 2, 0x0030, "{\"streams\":[{\"id\":\"status\",\"max_rate_hz\":10}]}", out, sizeof(out)));
  assert(rpc(svc, 1020, sid, 3, 0x0010, "{}", out, sizeof(out)));
  assert(std::strstr(out, "\"radar_firmware_version\":null") != nullptr);

  manual_r.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  manual_r.loop();
  assert(manual_r.is_busy() && manual_r.phase() == TestRD03E::BootPhase::kWaitEnable);
  assert(tx_contains(manual_r.tx, hilink_frame({0xFF, 0x00, 0x01, 0x00})));
  assert(pres.state && dist.state == 128);
  manual_r.tx.clear();

  // Manual enable success frame FD FC FB FA 04 00 FF 01 01 00 04 03 02 01 (§5.2.2):
  manual_r.push_rx(hilink_frame({0xFF, 0x01, 0x01, 0x00}));
  manual_r.loop();
  assert(manual_r.phase() == TestRD03E::BootPhase::kWaitFirmware);
  assert(tx_contains(manual_r.tx, hilink_frame({0x00, 0x00})));
  manual_r.tx.clear();

  // Late duplicate 0x01FF & unrelated 0x0167/0x01FE must NOT advance kWaitFirmware:
  manual_r.push_rx(hilink_frame({0xFF, 0x01, 0x01, 0x00}));
  manual_r.push_rx(hilink_frame({0x67, 0x01, 0x01, 0x00}));
  manual_r.push_rx(hilink_frame({0xFE, 0x01, 0x01, 0x00}));
  manual_r.loop();
  assert(manual_r.phase() == TestRD03E::BootPhase::kWaitFirmware);
  assert(!tx_contains(manual_r.tx, hilink_frame({0xFE, 0x00})));

  // Manual 8B version reply (§5.2.1): 4.2.3
  manual_r.push_rx(hilink_frame({0x00, 0x01, 0x04, 0x00, 0x02, 0x00, 0x03, 0x00}));
  manual_r.loop();
  assert(manual_r.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(manual_r.mwcp_radar_firmware_version(), "4.2.3") == 0);
  assert(manual_r.phase() == TestRD03E::BootPhase::kWaitEnd);
  assert(tx_contains(manual_r.tx, hilink_frame({0xFE, 0x00})));
  // Bad tail / unsupported length / invalid ACK word cannot overwrite "4.2.3":
  manual_r.push_rx({0xFD, 0xFC, 0xFB, 0xFA, 0x08, 0x00, 0x00, 0x01, 0x09, 0x00, 0x09, 0x00, 0x09, 0x00, 4, 3, 2, 0x99});
  manual_r.push_rx(hilink_frame({0x00, 0x00, 0x09, 0x00, 0x09, 0x00, 0x09, 0x00}));
  manual_r.push_rx(hilink_frame({0x00, 0x01, 0x00, 0x00, 0x09, 0x00, 0x09, 0x00, 0x09, 0x00}));
  // Manual end-config success frame FD FC FB FA 04 00 FE 01 01 00 04 03 02 01 (§5.2.3):
  manual_r.push_rx(hilink_frame({0xFE, 0x01, 0x01, 0x00}));
  manual_r.loop();
  assert(!manual_r.is_busy() && manual_r.phase() == TestRD03E::BootPhase::kDone);
  assert(std::strcmp(manual_r.mwcp_radar_firmware_version(), "4.2.3") == 0);

  // Sync to MWCP Service and verify DEVICE_INFO, STATUS_GET, STATUS_CHANGED:
  sync_host_fw(manual_r, svc, last_rev);
  svc.poll(1200);
  char ev[2048];
  uint16_t ev_code = 0;
  assert(svc.next_event(ev, sizeof(ev), &ev_code) && ev_code == 0x8002);
  assert(std::strstr(ev, "\"radar_firmware_version\":\"4.2.3\"") != nullptr);
  assert(rpc(svc, 1250, sid, 4, 0x0010, "{}", out, sizeof(out)));
  assert(std::strstr(out, "\"radar_firmware_version\":\"4.2.3\"") != nullptr);
  assert(rpc(svc, 1260, sid, 5, 0x0012, "{}", out, sizeof(out)));
  assert(std::strstr(out, "\"radar_firmware_version\":\"4.2.3\"") != nullptr);

  // Telemetry keeps parsing cleanly after boot completes:
  now_ms = 2100;
  manual_r.push_rx({0xAA, 0xAA, 0x02, 0x5A, 0x00, 0x55, 0x55});
  manual_r.loop();
  assert(pres.state && dist.state == 90);
  now_ms = 3200;
  manual_r.push_rx({0xAA, 0xAA, 0x00, 0x00, 0x00, 0x55, 0x55});
  manual_r.loop();
  assert(!pres.state && dist.state == 0);

  // B1. Manual 4B enable failure (FF 01 00 00) must NOT send 0x0000 and must send cleanup FE 00:
  now_ms = 5000;
  TestRD03E man_en_fail;
  man_en_fail.setup();
  man_en_fail.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  man_en_fail.loop();
  man_en_fail.tx.clear();
  man_en_fail.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00}));
  man_en_fail.loop();
  assert(!tx_contains(man_en_fail.tx, hilink_frame({0x00, 0x00})));
  assert(tx_contains(man_en_fail.tx, hilink_frame({0xFE, 0x00})));
  assert(man_en_fail.phase() == TestRD03E::BootPhase::kWaitCleanup);
  man_en_fail.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  man_en_fail.loop();
  assert(!man_en_fail.is_busy() && man_en_fail.phase() == TestRD03E::BootPhase::kFailed);
  assert(man_en_fail.mwcp_radar_firmware_version() == nullptr);

  // D. Evidenced compat 8B 0x01FF (Source: tests/test_rd03e_protocol.py commit 7f0d6ba, 2026-09-13):
  // D1 negative: 8B with status != 0 ({FF 01 01 00 01 00 00 00}) must fail & cleanup without querying 0x0000:
  now_ms = 7000;
  TestRD03E compat_neg;
  compat_neg.setup();
  compat_neg.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  compat_neg.loop();
  compat_neg.tx.clear();
  compat_neg.push_rx(hilink_frame({0xFF, 0x01, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00}));
  compat_neg.loop();
  assert(!tx_contains(compat_neg.tx, hilink_frame({0x00, 0x00})));
  assert(tx_contains(compat_neg.tx, hilink_frame({0xFE, 0x00})));
  assert(compat_neg.phase() == TestRD03E::BootPhase::kWaitCleanup);

  // D2 positive: 8B with status=0 ({FF 01 00 00 01 00 00 00}) + manual 8B version 0.2.3 (major=0 allowed!):
  now_ms = 9000;
  TestRD03E compat_pos;
  compat_pos.setup();
  compat_pos.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  compat_pos.loop();
  compat_pos.tx.clear();
  compat_pos.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  compat_pos.loop();
  assert(tx_contains(compat_pos.tx, hilink_frame({0x00, 0x00})));
  // First verify unsupported lengths for 0x0100 fail safely; retry path isn't entered since bad ACK triggers cleanup.
  compat_pos.push_rx(hilink_frame({0x00, 0x01, 0x00, 0x00, 0x02, 0x00, 0x03, 0x00}));
  compat_pos.loop();
  assert(compat_pos.mwcp_radar_firmware_version() != nullptr);
  assert(std::strcmp(compat_pos.mwcp_radar_firmware_version(), "0.2.3") == 0);
  compat_pos.push_rx(hilink_frame({0xFE, 0x01, 0x01, 0x00}));
  compat_pos.loop();
  assert(!compat_pos.is_busy() && compat_pos.phase() == TestRD03E::BootPhase::kDone);

  // B2. Unconfirmed ACK lengths & failed 0x0100:
  now_ms = 11000;
  TestRD03E fw_bad;
  fw_bad.setup();
  fw_bad.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  fw_bad.loop();
  // Unconfirmed 6B 0x01FF must NOT advance kWaitEnable:
  fw_bad.tx.clear();
  fw_bad.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00}));
  fw_bad.loop();
  assert(!tx_contains(fw_bad.tx, hilink_frame({0x00, 0x00})));
  assert(fw_bad.phase() == TestRD03E::BootPhase::kWaitCleanup);
  // Reset cleanly and check unconfirmed 10B 0x0100 does NOT set version:
  fw_bad.setup();
  fw_bad.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  fw_bad.loop();
  fw_bad.push_rx(hilink_frame({0xFF, 0x01, 0x01, 0x00}));
  fw_bad.loop();
  fw_bad.tx.clear();
  fw_bad.push_rx(hilink_frame({0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00}));
  fw_bad.loop();
  assert(fw_bad.mwcp_radar_firmware_version() == nullptr);
  assert(tx_contains(fw_bad.tx, hilink_frame({0xFE, 0x00})));
  assert(fw_bad.phase() == TestRD03E::BootPhase::kWaitCleanup);
  // Check 4B fail 0x0100 ({0x00, 0x01, 0x00, 0x00}) also cleans up safely:
  fw_bad.setup();
  fw_bad.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  fw_bad.loop();
  fw_bad.push_rx(hilink_frame({0xFF, 0x01, 0x01, 0x00}));
  fw_bad.loop();
  fw_bad.tx.clear();
  fw_bad.push_rx(hilink_frame({0x00, 0x01, 0x00, 0x00}));
  fw_bad.loop();
  assert(fw_bad.mwcp_radar_firmware_version() == nullptr);
  assert(tx_contains(fw_bad.tx, hilink_frame({0xFE, 0x00})));
  assert(fw_bad.phase() == TestRD03E::BootPhase::kWaitCleanup);

  // B3. Manual End Config failure (FE 01 00 00) finishes kFailed without infinite retries:
  now_ms = 13000;
  TestRD03E end_fail;
  end_fail.setup();
  end_fail.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  end_fail.loop();
  end_fail.push_rx(hilink_frame({0xFF, 0x01, 0x01, 0x00}));
  end_fail.loop();
  end_fail.push_rx(hilink_frame({0x00, 0x01, 0x04, 0x00, 0x02, 0x00, 0x03, 0x00}));
  end_fail.loop();
  end_fail.tx.clear();
  end_fail.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  end_fail.loop();
  assert(!end_fail.is_busy() && end_fail.phase() == TestRD03E::BootPhase::kFailed);
  now_ms += 2000;
  end_fail.loop();
  assert(end_fail.tx.empty());

  // C1. Enable timeout bounded (<= 3 tries) -> sends FE 00 -> cleanup timeout -> kFailed & telemetry recovers:
  now_ms = 20000;
  TestRD03E to_en;
  binary_sensor::BinarySensor to_pres;
  to_en.set_presence_sensor(&to_pres);
  to_en.setup();
  to_en.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  to_en.loop();  // try 1 (deadline 20800)
  now_ms = 20800; to_en.loop();  // try 2 (deadline 21600)
  now_ms = 21600; to_en.loop();  // try 3 (deadline 22400)
  now_ms = 22400; to_en.loop();  // triggers cleanup FE 00 (deadline 23000)
  assert(count_frame(to_en.tx, {0xFF, 0x00, 0x01, 0x00}) == 3);
  assert(count_frame(to_en.tx, {0x00, 0x00}) == 0);
  assert(count_frame(to_en.tx, {0xFE, 0x00}) == 1);
  assert(to_en.phase() == TestRD03E::BootPhase::kWaitCleanup);
  now_ms = 23000; to_en.loop();
  assert(!to_en.is_busy() && to_en.phase() == TestRD03E::BootPhase::kFailed);
  assert(to_en.mwcp_radar_firmware_version() == nullptr);
  to_en.tx.clear();
  now_ms = 25000; to_en.loop();
  assert(to_en.tx.empty());
  now_ms = 26000;
  to_en.push_rx({0xAA, 0xAA, 0x01, 0x78, 0x00, 0x55, 0x55});
  to_en.loop();
  assert(to_pres.state);

  // C2. Firmware timeout bounded (<= 3 tries) -> sends FE 00 -> settles cleanly:
  now_ms = 30000;
  TestRD03E to_fw;
  to_fw.setup();
  to_fw.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  to_fw.loop();
  to_fw.push_rx(hilink_frame({0xFF, 0x01, 0x01, 0x00}));
  to_fw.loop();  // fw try 1 (deadline 30800)
  now_ms = 30800; to_fw.loop();  // try 2
  now_ms = 31600; to_fw.loop();  // try 3
  now_ms = 32400; to_fw.loop();  // cleanup FE 00
  assert(count_frame(to_fw.tx, {0x00, 0x00}) == 3);
  assert(count_frame(to_fw.tx, {0xFE, 0x00}) == 1);
  now_ms = 33000; to_fw.loop();
  assert(!to_fw.is_busy() && to_fw.phase() == TestRD03E::BootPhase::kFailed);
  assert(to_fw.mwcp_radar_firmware_version() == nullptr);

  // C3. End-config timeout bounded (1 try) -> settles kFailed & no infinite retry:
  now_ms = 40000;
  TestRD03E to_end;
  to_end.setup();
  to_end.push_rx({0xAA, 0xAA, 0x01, 0x80, 0x00, 0x55, 0x55});
  to_end.loop();
  to_end.push_rx(hilink_frame({0xFF, 0x01, 0x01, 0x00}));
  to_end.loop();
  to_end.push_rx(hilink_frame({0x00, 0x01, 0x04, 0x00, 0x02, 0x00, 0x03, 0x00}));
  to_end.loop();  // end try 1 (deadline 40800)
  now_ms = 40800; to_end.loop();
  assert(count_frame(to_end.tx, {0xFE, 0x00}) == 1);
  assert(!to_end.is_busy() && to_end.phase() == TestRD03E::BootPhase::kFailed);
  assert(std::strcmp(to_end.mwcp_radar_firmware_version(), "4.2.3") == 0);
  to_end.tx.clear();
  now_ms = 43000; to_end.loop();
  assert(to_end.tx.empty());
  return 0;
}
'''),
            }

            comp_root = ROOT / "components"
            host_dir = comp_root / "mmwave_host"
            proto_cpp = ROOT / "protocol" / "cpp"
            base_flags = [
                compiler, "-std=c++20", "-Wall", "-Wextra", "-D_USE_MATH_DEFINES",
                "-I", str(root), "-I", str(host_dir), "-I", str(proto_cpp),
            ]
            shared_objs = []
            for src in (host_dir / "mwcp_service.cpp", proto_cpp / "mwcp_codec.cpp", proto_cpp / "mwcp_json.cpp"):
                obj = root / f"{src.stem}.o"
                built = subprocess.run([*base_flags, "-c", str(src), "-o", str(obj)], capture_output=True, text=True)
                err_lines = "\n".join(line for line in built.stderr.splitlines() if "error:" in line)
                self.assertEqual(built.returncode, 0, (err_lines or built.stderr)[:4000])
                shared_objs.append(str(obj))

            for model, (rel_srcs, code) in cases.items():
                unit_cpp = root / f"unit_{model}.cpp"
                unit_cpp.write_text(code, encoding="utf-8")
                binary = root / (f"test_{model}.exe" if os.name == "nt" else f"test_{model}")
                cmd = [
                    *base_flags, "-I", str(comp_root / model),
                    "-static-libgcc", "-static-libstdc++",
                    str(unit_cpp), *[str(comp_root / s) for s in rel_srcs], *shared_objs,
                    "-o", str(binary),
                ]
                built = subprocess.run(cmd, capture_output=True, text=True)
                err_lines = "\n".join(line for line in built.stderr.splitlines() if "error:" in line or "undefined reference" in line)
                self.assertEqual(built.returncode, 0, f"{model}: {(err_lines or built.stderr)[:4000]}")
                ran = subprocess.run([str(binary)], capture_output=True, text=True)
                self.assertEqual(ran.returncode, 0, f"{model}: {ran.stdout + ran.stderr}")


if __name__ == "__main__":
    unittest.main()
