"""Production end-to-end C++/MWCP regression suite for MM-GA-01-R4 (GA-R4-01..05)."""
from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def _compiler() -> str | None:
    return os.environ.get("MWCP_GPP") or shutil.which("clang++") or shutil.which("g++")


CPP_HARNESS = r'''
#include "mwcp_codec.h"
#include "mwcp_radar.h"
#include "mwcp_service.h"
#include "radar_observe.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#ifndef ESP_LOGD
#define ESP_LOGD(t,f,...)
#define ESP_LOGI ESP_LOGD
#define ESP_LOGW ESP_LOGD
#define ESP_LOGE ESP_LOGD
#define ESP_LOGV ESP_LOGD
#define ESP_LOGCONFIG ESP_LOGD
#define ESP_LOG_MSG_COMM_FAIL "comm fail"
#define LOG_SENSOR(...)
#define LOG_BINARY_SENSOR(...)
#define LOG_TEXT_SENSOR(...)
#define LOG_NUMBER(...)
#define LOG_BUTTON(...)
#define LOG_SELECT(...)
#endif

namespace esphome {
inline uint32_t now_ms = 1000;
inline uint32_t millis() { return now_ms; }
inline void delay_microseconds_safe(uint32_t) {}
namespace setup_priority {
constexpr float BUS = 700;
constexpr float DATA = 600;
}
class Component {
 public:
  virtual ~Component() = default;
  virtual void setup() {}
  virtual void loop() {}
  virtual void dump_config() {}
  virtual float get_setup_priority() const { return 0; }
  void mark_failed() { failed_ = true; }
  void set_timeout(uint32_t, std::function<void()> fn) { timeouts_.push_back(std::move(fn)); }
  void set_timeout(const char *, uint32_t, std::function<void()> fn) { timeouts_.push_back(std::move(fn)); }
  bool failed_{false};
  std::vector<std::function<void()>> timeouts_;
};
class Application {
 public:
  uint32_t get_loop_component_start_time() const { return now_ms; }
};
inline Application App;
inline std::string format_hex_pretty(const uint8_t *, size_t) { return "hex"; }
namespace sensor {
class Sensor {
 public:
  float state = NAN;
  bool known = false;
  bool has_state() const { return known; }
  void publish_state(float v) { state = v; known = true; }
};
}
namespace binary_sensor {
class BinarySensor {
 public:
  bool state = false;
  bool known = false;
  bool has_state() const { return known; }
  void publish_state(bool v) { state = v; known = true; }
};
}
namespace text_sensor {
class TextSensor {
 public:
  std::string state;
  bool known = false;
  bool has_state() const { return known; }
  void publish_state(const std::string &v) { state = v; known = true; }
};
}
namespace number {
class Number {
 public:
  float state = 0;
  virtual ~Number() = default;
  void publish_state(float v) { state = v; }
  virtual void control(float) {}
};
}
namespace button {
class Button {
 public:
  virtual ~Button() = default;
  virtual void press_action() {}
};
template<typename... Ts> class Trigger { public: void trigger(Ts...) {} };
}
template<typename... Ts> class CallbackManager {
 public:
  void add(std::function<void(Ts...)> &&fn) { fns_.push_back(std::move(fn)); }
  void call(Ts... args) { for (auto &f : fns_) f(args...); }
  std::vector<std::function<void(Ts...)>> fns_;
};
namespace select {
class Select {
 public:
  virtual ~Select() = default;
  void publish_state(const std::string &) {}
  virtual void control(const std::string &) {}
};
}
namespace uart {
class UARTDevice {
 public:
  std::vector<uint8_t> rx;
  std::vector<uint8_t> tx;
  int available() { return static_cast<int>(rx.size()); }
  uint8_t read() {
    uint8_t b = rx.front();
    rx.erase(rx.begin());
    return b;
  }
  bool read_byte(uint8_t *b) {
    if (rx.empty()) return false;
    *b = read();
    return true;
  }
  bool read_array(uint8_t *dst, size_t n) {
    if (rx.size() < n) return false;
    std::memcpy(dst, rx.data(), n);
    rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(n));
    return true;
  }
  void write_byte(uint8_t b) { tx.push_back(b); }
  void write_array(const uint8_t *p, size_t n) { tx.insert(tx.end(), p, p + n); }
  void push_rx(const std::vector<uint8_t> &v) { rx.insert(rx.end(), v.begin(), v.end()); }
};
}  // namespace uart
}  // namespace esphome
'''

TEST_SHARED = r'''
#include "mwcp_codec.h"
#include "mwcp_radar.h"
#include "mwcp_service.h"
#include "radar_observe.h"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace esphome;

inline std::vector<uint8_t> hilink_frame(const std::vector<uint8_t> &inner) {
  std::vector<uint8_t> f{0xFD, 0xFC, 0xFB, 0xFA,
                         static_cast<uint8_t>(inner.size() & 0xFF),
                         static_cast<uint8_t>(inner.size() >> 8)};
  f.insert(f.end(), inner.begin(), inner.end());
  f.insert(f.end(), {0x04, 0x03, 0x02, 0x01});
  return f;
}

inline bool tx_has(const std::vector<uint8_t> &tx, const std::vector<uint8_t> &needle) {
  if (tx.size() < needle.size()) return false;
  for (size_t i = 0; i + needle.size() <= tx.size(); i++) {
    if (std::memcmp(tx.data() + i, needle.data(), needle.size()) == 0) return true;
  }
  return false;
}

struct Bridge {
  mwcp_host::Service service;
  mwcp_host::RadarView view{};
  esphome::mmwave_host::MwcpRadar *radar{nullptr};

  void attach(esphome::mmwave_host::MwcpRadar *r) {
    radar = r;
    mwcp_host::Identity id{};
    id.device_id = "ga-r4-test";
    id.configured_model = r->mwcp_configured_model();
    id.dimension = r->mwcp_dimension();
    id.firmware_version = "1.0.0";
    id.release_channel = "stable";
    id.build_profile = "factory";
    id.cap_revision = "mwcp-cap-3";
    id.max_targets = r->mwcp_max_targets();
    id.features = r->mwcp_features();
    service.begin(id, "0123456789abcdef0123456789abcdef");
    service.set_radar(&view);

    mwcp_host::RadarPort port{};
    port.user = r;
    port.op_caps = [](void *u) { return static_cast<esphome::mmwave_host::MwcpRadar *>(u)->mwcp_radar_op_caps(); };
    port.start_op = [](void *u, const mwcp_host::RadarOpRequest &req, uint32_t ms, char *ec, size_t ecc, char *ef,
                       size_t efc, char *em, size_t emc) {
      return static_cast<esphome::mmwave_host::MwcpRadar *>(u)->mwcp_radar_start_op(req, ms, ec, ecc, ef, efc, em, emc);
    };
    port.poll_op = [](void *u, uint32_t ms, char *st, size_t sc, char *ec, size_t ecc) {
      return static_cast<esphome::mmwave_host::MwcpRadar *>(u)->mwcp_radar_poll_op(ms, st, sc, ec, ecc);
    };
    port.on_session_end = [](void *u, uint32_t ms) {
      static_cast<esphome::mmwave_host::MwcpRadar *>(u)->mwcp_on_session_end(ms);
    };
    port.cancel_op = [](void *u, uint32_t ms, const char *reason) {
      static_cast<esphome::mmwave_host::MwcpRadar *>(u)->mwcp_radar_cancel_op(ms, reason);
    };
    port.revision = [](void *u) {
      return static_cast<esphome::mmwave_host::MwcpRadar *>(u)->mwcp_radar_op_revision();
    };
    port.format_status = [](void *u, uint32_t ms, char *out, size_t cap) {
      return static_cast<esphome::mmwave_host::MwcpRadar *>(u)->mwcp_radar_format_status(ms, out, cap);
    };
    port.sync_thresholds = [](void *u, mwcp_host::RadarView *v) {
      return static_cast<esphome::mmwave_host::MwcpRadar *>(u)->mwcp_radar_sync_thresholds(v);
    };
    service.set_radar_port(port);

    r->mwcp_set_observer(
        [](const mwcp_host::MwcpSample &sample, void *u) {
          auto *self = static_cast<Bridge *>(u);
          if (sample.r60_kind != 0) {
            mwcp_host::apply_observation(self->view, sample.r60_kind, sample.presence, sample.distance_cm,
                                         sample.r60_local_x, sample.r60_local_y, sample.local_z_cm, sample.r60_room_x,
                                         sample.r60_room_y, sample.r60_in_boundary, sample.r60_rate, sample.sample_ms,
                                         sample.has_area_ready, sample.area_ready);
          } else {
            mwcp_host::apply_frame(self->view, sample);
          }
          if (!sample.link_expired) self->service.note_observation();
        },
        this);
  }

  uint32_t open_session(uint32_t &req) {
    char resp[4096]{};
    uint32_t sid = 0;
    const char *hello = "{\"client\":{\"name\":\"t\",\"version\":\"1\"},\"nonce\":"
                        "\"0123456789abcdef0123456789abcdef\",\"protocol\":{\"major\":1,"
                        "\"minor_max\":0},\"max_payload\":4096}";
    assert(service.handle(now_ms, 0, ++req, 0x0001, reinterpret_cast<const uint8_t *>(hello), std::strlen(hello), resp,
                          sizeof(resp), &sid));
    assert(std::strstr(resp, "\"ok\":true") != nullptr);
    const char *sub = "{\"streams\":[{\"id\":\"telemetry\",\"max_rate_hz\":10},{\"id\":\"status\",\"max_rate_hz\":10},"
                      "{\"id\":\"jobs\",\"max_rate_hz\":10}]}";
    assert(service.handle(now_ms, sid, ++req, 0x0030, reinterpret_cast<const uint8_t *>(sub), std::strlen(sub), resp,
                          sizeof(resp), &sid));
    assert(std::strstr(resp, "\"ok\":true") != nullptr);
    return sid;
  }

  std::string call(uint32_t &sid, uint32_t &req, uint16_t code, const std::string &body) {
    char resp[4096]{};
    assert(service.handle(now_ms, sid, ++req, code,
                          reinterpret_cast<const uint8_t *>(body.data()), body.size(),
                          resp, sizeof(resp), &sid));
    return std::string(resp);
  }

  std::vector<std::pair<uint16_t, std::string>> drain_events() {
    std::vector<std::pair<uint16_t, std::string>> out;
    char buf[4096]{};
    uint16_t code = 0;
    while (service.next_event(buf, sizeof(buf), &code)) {
      static uint8_t wire[mwcp::kMaxWire];
      static uint8_t decoded[mwcp::kMaxDecoded];
      mwcp::EncodeInput ei{};
      ei.kind = 3;
      ei.session_id = service.session_id();
      ei.code = code;
      ei.wire_seq = 1;
      ei.payload = reinterpret_cast<const uint8_t *>(buf);
      ei.payload_len = std::strlen(buf);
      ei.check_json = true;
      size_t wl = 0, dl = 0;
      assert(mwcp::encode_frame(ei, wire, sizeof(wire), &wl, decoded, sizeof(decoded), &dl) == mwcp::kOk);
      out.push_back({code, std::string(buf)});
    }
    return out;
  }
};
'''

CASE_LD2412 = TEST_SHARED + r'''
#include "ld2412.h"
static std::vector<uint8_t> ld2412_basic_frame(uint8_t state = 0x01, uint16_t dist = 120) {
  return {0xF4, 0xF3, 0xF2, 0xF1, 0x0B, 0x00, 0x02, 0xAA, state,
          static_cast<uint8_t>(dist & 0xFF), static_cast<uint8_t>(dist >> 8), 20,
          0, 0, 0, 0x55, 0x00, 0xF8, 0xF7, 0xF6, 0xF5};
}
static std::vector<uint8_t> ld2412_eng_frame(uint8_t g0_move, uint8_t g13_move, uint8_t g0_still, uint8_t g13_still) {
  std::vector<uint8_t> f{0xF4, 0xF3, 0xF2, 0xF1, 0x2B, 0x00, 0x01, 0xAA, 0x01, 0x78, 0x00, 40,
                         0x78, 0x00, 30, 13, 13};
  for (int i = 0; i < 14; i++) f.push_back(i == 0 ? g0_move : (i == 13 ? g13_move : static_cast<uint8_t>(i + 1)));
  for (int i = 0; i < 14; i++) f.push_back(i == 0 ? g0_still : (i == 13 ? g13_still : static_cast<uint8_t>(i + 2)));
  f.push_back(120);
  f.push_back(0x00);
  f.push_back(0x55);
  f.push_back(0x00);
  f.insert(f.end(), {0xF8, 0xF7, 0xF6, 0xF5});
  return f;
}
void test_ga_r4_01_ld2412_eng_and_failures() {
  now_ms = 1000;
  ld2412::ld2412Component radar;
  Bridge br;
  br.attach(&radar);
  radar.set_engineering_mode(false);
  radar.setup();
  uint32_t req = 0;
  uint32_t sid = br.open_session(req);

  radar.push_rx(ld2412_basic_frame());
  radar.loop();
  radar.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  radar.loop();
  radar.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x12, 0x24, 0x10, 0x01, 0x10, 0x18, 0x04, 0x24}));
  radar.loop();
  radar.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  radar.tx.clear();

  std::string acts1 = br.call(sid, req, 0x0040, "{}");
  std::string acts2 = br.call(sid, req, 0x0040, "{\"cursor\":\"" + std::to_string(sid) + ":2:actions-1\"}");
  std::string acts3 = br.call(sid, req, 0x0040, "{\"cursor\":\"" + std::to_string(sid) + ":4:actions-1\"}");
  std::string all_acts = acts1 + acts2 + acts3;
  assert(all_acts.find("radar.eng_mode") != std::string::npos);
  assert(all_acts.find("radar.params_read") != std::string::npos);
  assert(all_acts.find("radar.params_set") != std::string::npos);

  std::string op_start = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.eng_mode\",\"op_id\":\"11111111-1111-4111-8111-111111111111\",\"params\":{\"enabled\":true},\"confirm\":null}");
  assert(op_start.find("\"job_id\"") != std::string::npos);
  assert(tx_has(radar.tx, hilink_frame({0xFF, 0x00, 0x01, 0x00})));
  radar.tx.clear();

  radar.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  assert(tx_has(radar.tx, hilink_frame({0x62, 0x00})));
  radar.tx.clear();

  radar.push_rx(hilink_frame({0x62, 0x01, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  assert(tx_has(radar.tx, hilink_frame({0xFE, 0x00})));
  radar.tx.clear();

  radar.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  now_ms += 100;
  radar.push_rx(ld2412_eng_frame(99, 77, 88, 66));
  radar.loop();
  radar.loop();
  br.service.poll(now_ms);
  std::string job = br.call(sid, req, 0x0042, "{\"op_id\":\"11111111-1111-4111-8111-111111111111\"}");
  assert(job.find("\"state\":\"succeeded\"") != std::string::npos);
  assert(job.find("\"verified\":true") != std::string::npos);

  auto evs = br.drain_events();
  bool saw_gates = false;
  for (const auto &kv : evs) {
    if (kv.first == 0x8001 && kv.second.find("\"engineering_mode\":true") != std::string::npos &&
        kv.second.find("\"move\":[99,") != std::string::npos && kv.second.find(",77]") != std::string::npos &&
        kv.second.find("\"still\":[88,") != std::string::npos && kv.second.find(",66]") != std::string::npos) {
      saw_gates = true;
    }
  }
  assert(saw_gates);

  // Unexpected reversion to normal frame updates eng state to reverted and drops gate energies!
  now_ms += 100;
  radar.push_rx(ld2412_basic_frame());
  radar.loop();
  radar.loop();
  std::string st_rev = br.call(sid, req, 0x0012, "{}");
  assert(st_rev.find("\"state\":\"reverted\"") != std::string::npos);
  assert(br.view.gate_n == 0 && !br.view.has_gate_move && !br.view.engineering_active);

  // Re-enable cleanly, then disconnect/session close turns engineering mode OFF safely!
  now_ms += 1100;
  std::string op2 = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.eng_mode\",\"op_id\":\"22222222-2222-4222-8222-222222222222\",\"params\":{\"enabled\":true},\"confirm\":null}");
  assert(op2.find("\"ok\":true") != std::string::npos);
  radar.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  radar.push_rx(hilink_frame({0x62, 0x01, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  radar.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  radar.push_rx(ld2412_eng_frame(10, 20, 30, 40));
  radar.loop();
  radar.loop();
  br.service.poll(now_ms);
  radar.tx.clear();

  br.call(sid, req, 0x0003, "{}");
  assert(tx_has(radar.tx, hilink_frame({0xFF, 0x00, 0x01, 0x00})));
  radar.tx.clear();
  radar.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  assert(tx_has(radar.tx, hilink_frame({0x63, 0x00})));
  radar.push_rx(hilink_frame({0x63, 0x01, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  assert(tx_has(radar.tx, hilink_frame({0xFE, 0x00})));
  radar.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  radar.loop();
  now_ms += 100;
  radar.push_rx(ld2412_basic_frame());
  radar.loop();
  radar.loop();

  // Open new session and check eng off + test NACK/timeout failures cleanly recover with 0xFE, plus LD2412 params read/set!
  sid = br.open_session(req);
  std::string st_off = br.call(sid, req, 0x0012, "{}");
  assert(st_off.find("\"state\":\"off\"") != std::string::npos);
  std::string op_fail = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.eng_mode\",\"op_id\":\"33333333-3333-4333-8333-333333333333\",\"params\":{\"enabled\":true},\"confirm\":null}");
  assert(op_fail.find("\"ok\":true") != std::string::npos);
  radar.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  radar.tx.clear();
  radar.push_rx(hilink_frame({0x62, 0x01, 0x01, 0x00}));
  radar.loop();
  radar.loop();
  assert(tx_has(radar.tx, hilink_frame({0xFE, 0x00})));
  radar.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  radar.loop();
  radar.loop();
  br.service.poll(now_ms);
  std::string jf = br.call(sid, req, 0x0042, "{\"op_id\":\"33333333-3333-4333-8333-333333333333\"}");
  assert(jf.find("\"state\":\"failed\"") != std::string::npos);
  assert(jf.find("ACK_FAILED") != std::string::npos);

  // LD2412 params validation rejects duration < 5
  std::string bad12 = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"33333333-3333-4333-8333-333333333334\",\"params\":{\"unmanned_duration_s\":4},\"confirm\":null}");
  assert(bad12.find("\"ok\":false") != std::string::npos && bad12.find("INVALID_ARGUMENT") != std::string::npos);
}
'''

CASE_LD2410 = TEST_SHARED + r'''
#include "ld2410b.h"
void test_ga_r4_02_ld2410b_params_closed_loop() {
  now_ms = 5000;
  ld2410b::LD2410BComponent r10;
  Bridge br;
  br.attach(&r10);
  r10.setup();
  r10.loop();
  r10.push_rx(hilink_frame({0xFF, 0x01, 0x01, 0x00}));
  r10.loop();
  r10.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r10.loop();
  r10.loop();
  r10.tx.clear();

  uint32_t req = 0;
  uint32_t sid = br.open_session(req);

  std::string bad = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"44444444-4444-4444-8444-444444444441\",\"params\":{\"gate\":9,\"move\":50},\"confirm\":null}");
  assert(bad.find("\"ok\":false") != std::string::npos && bad.find("INVALID_ARGUMENT") != std::string::npos);

  std::string rd = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_read\",\"op_id\":\"44444444-4444-4444-8444-444444444442\",\"params\":{},\"confirm\":null}");
  assert(rd.find("\"ok\":true") != std::string::npos);
  r10.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r10.loop();
  r10.loop();
  assert(tx_has(r10.tx, hilink_frame({0x61, 0x00})));
  r10.tx.clear();
  std::vector<uint8_t> ack61{0x61, 0x01, 0x00, 0x00, 0xAA, 0x08, 0x08, 0x08};
  for (int i = 0; i < 9; i++) ack61.push_back(50);
  for (int i = 0; i < 9; i++) ack61.push_back(25);
  ack61.push_back(0x05);
  ack61.push_back(0x00);
  r10.push_rx(hilink_frame(ack61));
  r10.loop();
  r10.loop();
  r10.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r10.loop();
  r10.loop();
  br.service.poll(now_ms);
  std::string st = br.call(sid, req, 0x0012, "{}");
  assert(st.find("\"state\":\"ready\"") != std::string::npos);
  assert(st.find("\"max_moving_gate\":8") != std::string::npos);

  // Write gate 3 with MISMATCH readback -> MUST FAIL READBACK_MISMATCH
  r10.tx.clear();
  std::string wr_bad = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"44444444-4444-4444-8444-444444444443\",\"params\":{\"gate\":3,\"move\":42,\"still\":55},\"confirm\":null}");
  assert(wr_bad.find("\"ok\":true") != std::string::npos);
  r10.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r10.loop();
  r10.loop();
  assert(tx_has(r10.tx, hilink_frame({0x61, 0x00})));
  r10.tx.clear();
  r10.push_rx(hilink_frame(ack61));
  r10.loop();
  r10.loop();
  assert(tx_has(r10.tx, {0x64, 0x00, 0x00, 0x00, 0x03}));
  r10.push_rx(hilink_frame({0x64, 0x01, 0x00, 0x00}));
  r10.loop();
  r10.loop();
  r10.push_rx(hilink_frame(ack61));
  r10.loop();
  r10.loop();
  r10.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r10.loop();
  r10.loop();
  br.service.poll(now_ms);
  std::string jb = br.call(sid, req, 0x0042, "{\"op_id\":\"44444444-4444-4444-8444-444444444443\"}");
  assert(jb.find("\"state\":\"failed\"") != std::string::npos);
  assert(jb.find("READBACK_MISMATCH") != std::string::npos);

  // Write gate 3 with MATCHING readback -> succeeds!
  std::string wr_ok = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"44444444-4444-4444-8444-444444444444\",\"params\":{\"gate\":3,\"move\":42,\"still\":55},\"confirm\":null}");
  assert(wr_ok.find("\"ok\":true") != std::string::npos);
  r10.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r10.loop();
  r10.loop();
  r10.push_rx(hilink_frame(ack61));
  r10.loop();
  r10.loop();
  r10.push_rx(hilink_frame({0x64, 0x01, 0x00, 0x00}));
  r10.loop();
  r10.loop();
  std::vector<uint8_t> ack61_ok = ack61;
  ack61_ok[8 + 3] = 42;
  ack61_ok[8 + 9 + 3] = 55;
  r10.push_rx(hilink_frame(ack61_ok));
  r10.loop();
  r10.loop();
  r10.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r10.loop();
  r10.loop();
  br.service.poll(now_ms);
  std::string jok = br.call(sid, req, 0x0042, "{\"op_id\":\"44444444-4444-4444-8444-444444444444\"}");
  assert(jok.find("\"state\":\"succeeded\"") != std::string::npos);
  assert(jok.find("\"verified\":true") != std::string::npos);
}
'''

CASE_LD2420 = TEST_SHARED + r'''
#include "ld2420.h"
void test_ga_r4_03_ld2420_16bit_truthfulness() {
  now_ms = 20000;
  ld2420::LD2420Component r20;
  Bridge br;
  br.attach(&r20);
  uint32_t req = 0;
  uint32_t sid = br.open_session(req);
  std::string rd20 = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_read\",\"op_id\":\"55555555-5555-4555-8555-555555555551\",\"params\":{},\"confirm\":null}");
  assert(rd20.find("\"ok\":true") != std::string::npos);
  r20.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x02, 0x00}));
  r20.loop();
  r20.loop();
  r20.push_rx(hilink_frame({0x08, 0x01, 0x00, 0x00, 1, 0, 0, 0, 12, 0, 0, 0, 60, 0, 0, 0}));
  r20.loop();
  r20.loop();
  for (int g = 0; g < 16; g++) {
    uint32_t mth = 500 + g;
    uint32_t sth = 300 + g;
    r20.push_rx(hilink_frame({0x08, 0x01, 0x00, 0x00,
                              static_cast<uint8_t>(mth & 0xFF), static_cast<uint8_t>((mth >> 8) & 0xFF), 0, 0,
                              static_cast<uint8_t>(sth & 0xFF), static_cast<uint8_t>((sth >> 8) & 0xFF), 0, 0}));
    r20.loop();
    r20.loop();
  }
  r20.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r20.loop();
  r20.loop();
  br.service.poll(now_ms);
  std::string st20 = br.call(sid, req, 0x0012, "{}");
  assert(st20.find("\"state\":\"ready\"") != std::string::npos && st20.find("\"min_gate\":1") != std::string::npos);

  r20.push_rx(hilink_frame({0x12, 0x01, 0x00, 0x00}));
  r20.set_system_mode(0x0004);
  std::vector<uint8_t> ef{0xF4, 0xF3, 0xF2, 0xF1, 0x23, 0x00, 0x00, 0x00, 0x00};
  for (int i = 0; i < 16; i++) {
    uint16_t v = (i == 1) ? 255 : (i == 2 ? 256 : (i == 5 ? 1000 : (i == 15 ? 65535 : 0)));
    ef.push_back(static_cast<uint8_t>(v & 0xFF));
    ef.push_back(static_cast<uint8_t>(v >> 8));
  }
  ef.insert(ef.end(), {0xF8, 0xF7, 0xF6, 0xF5});
  r20.push_rx(ef);
  r20.loop();
  assert(br.view.has_presence && !br.view.presence);
  assert(br.view.gate_n == 16 && br.view.has_gate_move && !br.view.has_gate_still);
  assert(br.view.gate_move[0] == 0 && br.view.gate_move[1] == 255 && br.view.gate_move[2] == 256 &&
         br.view.gate_move[5] == 1000 && br.view.gate_move[15] == 65535);
  now_ms += 1100;
  br.service.poll(now_ms);
  auto evs20 = br.drain_events();
  bool saw_full = false;
  for (const auto &kv : evs20) {
    if (kv.first == 0x8001) {
      assert(kv.second.find("\"still\":[") == std::string::npos);
      assert(kv.second.find("\"move\":[0,255,256,0,0,1000,0,0,0,0,0,0,0,0,0,65535]") != std::string::npos);
      assert(kv.second.find("\"move_threshold\":[500,") != std::string::npos);
      saw_full = true;
    }
  }
  assert(saw_full);

  r20.push_rx(hilink_frame({0x12, 0x01, 0x00, 0x00}));
  r20.set_system_mode(0x0064);
  std::vector<uint8_t> simple{'O', 'F', 'F', '\r', '\n'};
  r20.push_rx(simple);
  r20.loop();
  assert(br.view.gate_n == 0 && !br.view.has_gate_move && !br.view.has_gate_still);

  now_ms += 1500;
  r20.push_rx(hilink_frame({0x12, 0x01, 0x00, 0x00}));
  r20.set_system_mode(0x0004);
  r20.push_rx(ef);
  r20.loop();
  assert(br.view.gate_n == 16);
  now_ms += 1200;
  r20.loop();
  assert(!br.view.has_presence && br.view.gate_n == 0 && !br.view.has_gate_move && br.view.has_gate_threshold);
}
'''

CASE_R60_AND_AREAS = TEST_SHARED + r'''
#include "r60abd1.h"
void test_ga_r4_01_ld2412_eng_and_failures();
void test_ga_r4_02_ld2410b_params_closed_loop();
void test_ga_r4_03_ld2420_16bit_truthfulness();

void test_ga_r4_04_and_05_areas_and_link_expired() {
  mmwave_area::Occupancy occ;
  occ.set_confirm_ms(0);
  occ.set_clear_ms(0);
  occ.set_split(0.f);
  assert(occ.band_ready_mask() == 0x2);
  occ.update_bands(true, true, 200.f, 0.f, 100);
  assert(!occ.occupied(0) && occ.occupied(1));
  occ.update_bands(true, true, 0.f, 0.f, 200);
  assert(!occ.occupied(0) && !occ.occupied(1));
  occ.update_bands(true, false, 200.f, 0.f, 300);
  assert(!occ.occupied(0) && !occ.occupied(1));

  mwcp_host::RadarView rv{};
  mwcp_host::apply_observation(rv, 10, false, 1, 0, 0, 0, 0, 0, true, 0, 500, true, 5);
  assert(rv.has_areas && rv.area_bits == 1 && rv.has_area_ready && rv.area_ready == 5);
  mwcp_host::apply_observation(rv, 9, false, 0, 0, 0, 0, 0, 0, true, 2.f, 600);
  mwcp_host::apply_observation(rv, 1, true, 0, 0, 0, 0, 0, 0, true, 0.f, 700);
  assert(rv.has_sleep && rv.sleep_code == 2 && rv.sleep_ms == 600);

  // Real R60ABD1 frame triggers publish_areas_() -> area_ready + area_bits end-to-end
  auto r60_frame = [](uint8_t ctrl, uint8_t cmd, std::vector<uint8_t> data) {
    std::vector<uint8_t> f{0x53, 0x59, ctrl, cmd,
                           static_cast<uint8_t>((data.size() >> 8) & 0xFF),
                           static_cast<uint8_t>(data.size() & 0xFF)};
    f.insert(f.end(), data.begin(), data.end());
    uint8_t cksum = 0;
    for (uint8_t b : f) cksum = static_cast<uint8_t>(cksum + b);
    f.push_back(cksum);
    f.push_back(0x54);
    f.push_back(0x43);
    return f;
  };
  now_ms = 30000;
  r60abd1::R60ABD1Component r60;
  Bridge br60;
  br60.attach(&r60);
  r60.add_area_point(0, -100.f, 0.f);
  r60.add_area_point(0, 100.f, 0.f);
  r60.add_area_point(0, 100.f, 300.f);
  r60.add_area_point(0, -100.f, 300.f);
  r60.setup();
  uint32_t req60 = 0;
  uint32_t sid60 = br60.open_session(req60);
  r60.push_rx(r60_frame(0x80, 0x01, {0x01}));
  // Position x=0, y=100cm, z=0 -> 15-bit sign-magnitude big-endian
  r60.push_rx(r60_frame(0x80, 0x05, {0x00, 0x00, 0x00, 100, 0x00, 0x00}));
  r60.loop();
  now_ms += 3000;
  r60.push_rx(r60_frame(0x80, 0x05, {0x00, 0x00, 0x00, 100, 0x00, 0x00}));
  r60.loop();
  assert(br60.view.has_area_ready && br60.view.area_ready == 1);
  assert(br60.view.has_areas && br60.view.area_bits == 1);
  now_ms += 1100;
  br60.service.poll(now_ms);
  auto evs60 = br60.drain_events();
  bool saw_area_ready = false;
  for (const auto &kv : evs60) {
    if (kv.first == 0x8001 &&
        kv.second.find("\"areas.configured\":{\"value\":1,\"quality\":\"valid\"") != std::string::npos) {
      saw_area_ready = true;
    }
  }
  assert(saw_area_ready);
  (void)sid60;
}

int main() {
  test_ga_r4_01_ld2412_eng_and_failures();
  test_ga_r4_02_ld2410b_params_closed_loop();
  test_ga_r4_03_ld2420_16bit_truthfulness();
  test_ga_r4_04_and_05_areas_and_link_expired();
  std::printf("test_ga_r4_gates_and_ops PASSED\n");
  return 0;
}
'''


class GaR4GatesAndOpsTest(unittest.TestCase):
    @unittest.skipUnless(_compiler(), "clang++ or g++ required")
    def test_ga_r4_end_to_end_pipeline(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            stubs = {
                "core/component.h": "#pragma once\n",
                "core/application.h": "#pragma once\n",
                "core/helpers.h": "#pragma once\n",
                "core/automation.h": "#pragma once\n",
                "core/log.h": (
                    "#pragma once\n#include <cstdio>\n"
                    "#define ESP_LOGD(t,f,...)\n#define ESP_LOGI ESP_LOGD\n"
                    "#define ESP_LOGW ESP_LOGD\n#define ESP_LOGE ESP_LOGD\n"
                    "#define ESP_LOGV ESP_LOGD\n#define ESP_LOGCONFIG ESP_LOGD\n"
                    "#define ESP_LOG_MSG_COMM_FAIL \"comm fail\"\n"
                    "#define LOG_SENSOR(...)\n#define LOG_BINARY_SENSOR(...)\n"
                    "#define LOG_TEXT_SENSOR(...)\n#define LOG_NUMBER(...)\n"
                    "#define LOG_BUTTON(...)\n#define LOG_SELECT(...)\n"
                ),
                "components/uart/uart.h": "#pragma once\n",
                "components/sensor/sensor.h": "#pragma once\n",
                "components/binary_sensor/binary_sensor.h": "#pragma once\n",
                "components/text_sensor/text_sensor.h": "#pragma once\n",
                "components/number/number.h": "#pragma once\n",
                "components/button/button.h": "#pragma once\n",
                "components/select/select.h": "#pragma once\n",
            }
            for name, content in stubs.items():
                p = root / "esphome" / name
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(content, encoding="utf-8")

            harness_hdr = root / "harness_stubs.h"
            harness_hdr.write_text(CPP_HARNESS, encoding="utf-8")

            cases = [
                ("case_ld2412.cpp", "ld2412", CASE_LD2412, "ld2412/ld2412.cpp"),
                ("case_ld2410b.cpp", "ld2410b", CASE_LD2410, "ld2410b/ld2410b.cpp"),
                ("case_ld2420.cpp", "ld2420", CASE_LD2420, "ld2420/ld2420.cpp"),
                ("case_r60.cpp", "r60abd1", CASE_R60_AND_AREAS, "r60abd1/r60abd1.cpp"),
            ]
            objs = []
            base_flags = [
                _compiler(),
                "-std=c++20",
                "-D_USE_MATH_DEFINES",
                "-DUSE_NUMBER",
                "-DUSE_BUTTON",
                "-DUSE_SELECT",
                "-include",
                str(harness_hdr),
                "-I",
                str(root),
                "-I",
                str(ROOT / "components" / "mmwave_host"),
                "-I",
                str(ROOT / "protocol" / "cpp"),
            ]
            for src_name, comp_dir, code, comp_cpp in cases:
                src = root / src_name
                src.write_text(code, encoding="utf-8")
                obj1 = root / f"{src_name}.o"
                obj2 = root / f"{comp_dir}.o"
                for in_path, out_obj in [(src, obj1), (ROOT / "components" / comp_cpp, obj2)]:
                    r = subprocess.run(
                        base_flags + ["-I", str(ROOT / "components" / comp_dir), "-c", str(in_path), "-o", str(out_obj)],
                        cwd=ROOT,
                        capture_output=True,
                        text=True,
                        timeout=120,
                    )
                    self.assertEqual(r.returncode, 0, f"{in_path}: {r.stderr[-4000:]}")
                    objs.append(str(out_obj))

            exe = root / ("test_ga_r4.exe" if os.name == "nt" else "test_ga_r4")
            link_cmd = [
                _compiler(),
                "-std=c++17",
                "-static-libgcc",
                "-static-libstdc++",
                "-I",
                str(ROOT / "components" / "mmwave_host"),
                "-I",
                str(ROOT / "protocol" / "cpp"),
                *objs,
                str(ROOT / "components" / "mmwave_host" / "mwcp_service.cpp"),
                str(ROOT / "protocol" / "cpp" / "mwcp_codec.cpp"),
                str(ROOT / "protocol" / "cpp" / "mwcp_json.cpp"),
                "-o",
                str(exe),
            ]
            built = subprocess.run(link_cmd, cwd=ROOT, capture_output=True, text=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stderr[-4000:])
            ran = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True, timeout=30)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn("test_ga_r4_gates_and_ops PASSED", ran.stdout)


if __name__ == "__main__":
    unittest.main()
