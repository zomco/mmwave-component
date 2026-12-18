import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tests.test_ga_r4_gates_and_ops import CPP_HARNESS, TEST_SHARED, _compiler

R5_HELPERS = TEST_SHARED + r'''
static int count_tx_cmd(const std::vector<uint8_t> &tx, uint8_t cmd) {
  int n = 0;
  for (size_t i = 0; i + 7 < tx.size(); i++) {
    if (tx[i] == 0xFD && tx[i + 1] == 0xFC && tx[i + 2] == 0xFB && tx[i + 3] == 0xFA && tx[i + 6] == cmd) {
      n++;
    }
  }
  return n;
}
'''

CASE_R5_LD2410_BODY = R5_HELPERS + r'''
#ifdef USE_LD2410C
#include "ld2410c.h"
using RadarT = esphome::ld2410c::LD2410CComponent;
#else
#include "ld2410b.h"
using RadarT = esphome::ld2410b::LD2410BComponent;
#endif

static std::vector<uint8_t> make_ack61(uint8_t max_m, uint8_t max_s, const uint8_t move[9], const uint8_t still[9], uint16_t dur) {
  std::vector<uint8_t> f{0x61, 0x01, 0x00, 0x00, 0xAA, 0x08, max_m, max_s};
  for (int i = 0; i < 9; i++) f.push_back(move[i]);
  for (int i = 0; i < 9; i++) f.push_back(still[i]);
  f.push_back(static_cast<uint8_t>(dur & 0xFF));
  f.push_back(static_cast<uint8_t>(dur >> 8));
  return f;
}

template <typename CompT>
static void run_ld2410_suite() {
  now_ms = 50000;
  CompT r;
  Bridge br;
  br.attach(&r);
  r.setup();
  r.loop();
  r.push_rx(hilink_frame({0xFF, 0x01, 0x01, 0x00}));
  r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop();
  r.loop();
  r.set_area_split(0.f);
  r.set_area_confirm_ms(0);
  r.set_area_clear_ms(0);
  r.set_area_pass_speed(0.f);
  uint32_t req = 0;
  uint32_t sid = br.open_session(req);
  now_ms += 1000;

  uint8_t mv[9] = {50, 50, 50, 42, 50, 50, 50, 50, 50};
  uint8_t st[9] = {25, 25, 25, 25, 25, 25, 25, 25, 25};

  // Initial read -> 50,50,50,42,...
  assert(br.call(sid, req, 0x0041, "{\"action_id\":\"radar.params_read\",\"op_id\":\"a0000001-0000-4000-8000-000000000001\",\"params\":{},\"confirm\":null}").find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop(); r.loop();
  r.push_rx(hilink_frame(make_ack61(8, 8, mv, st, 5)));
  r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  br.service.poll(now_ms);
  std::string s0 = br.call(sid, req, 0x0012, "{}");
  assert(s0.find("\"state\":\"ready\"") != std::string::npos);
  r.tx.clear();

  // R5-01: User modifies ONLY gate 3 to 40 (exact sparse RadarParamsPanel payload).
  // Preread shows gate 5 changed externally to 77! Must write ONLY gate 3 (40, st[3]=25), NEVER gate 0/5!
  std::string wr_sparse = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"a0000001-0000-4000-8000-000000000002\",\"params\":{"
      "\"move_threshold\":[null,null,null,40,null,null,null,null,null],"
      "\"base\":{\"move_threshold\":[null,null,null,42,null,null,null,null,null]}},\"confirm\":null}");
  assert(wr_sparse.find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop(); r.loop();
  assert(tx_has(r.tx, hilink_frame({0x61, 0x00})));
  r.tx.clear();
  uint8_t mv_ext[9] = {50, 50, 50, 42, 50, 77, 50, 50, 50};
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));
  r.loop(); r.loop();
  assert(count_tx_cmd(r.tx, 0x64) == 1);
  assert(!tx_has(r.tx, {0x64, 0x00, 0x00, 0x00, 0x00}));  // Gate 0 MUST NOT be written!
  assert(tx_has(r.tx, {0x64, 0x00, 0x00, 0x00, 0x03}));   // Only Gate 3!
  assert(tx_has(r.tx, {0x64, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 40, 0x00, 0x00, 0x00, 0x02, 0x00, 25, 0x00, 0x00, 0x00}));
  r.push_rx(hilink_frame({0x64, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  mv_ext[3] = 40;
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));
  r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  br.service.poll(now_ms);
  std::string j_sparse = br.call(sid, req, 0x0042, "{\"op_id\":\"a0000001-0000-4000-8000-000000000002\"}");
  assert(j_sparse.find("\"state\":\"succeeded\"") != std::string::npos);
  std::string st_after = br.call(sid, req, 0x0012, "{}");
  assert(st_after.find("[50,50,50,40,50,77,50,50,50]") != std::string::npos);

  // R5-01 zero threshold + still-only write + conflict rejection
  now_ms += 1100;
  r.tx.clear();
  std::string wr_zero = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"a0000001-0000-4000-8000-000000000003\",\"params\":{"
      "\"move_threshold\":[0,null,null,null,null,null,null,null,null],"
      "\"still_threshold\":[null,15,null,null,null,null,null,null,null]},\"confirm\":null}");
  assert(wr_zero.find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop(); r.loop();
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));
  r.loop(); r.loop();
  assert(count_tx_cmd(r.tx, 0x64) == 1);
  assert(tx_has(r.tx, {0x64, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00}));  // Gate 0 = 0
  r.push_rx(hilink_frame({0x64, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  assert(tx_has(r.tx, {0x64, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 50, 0x00, 0x00, 0x00, 0x02, 0x00, 15}));
  r.push_rx(hilink_frame({0x64, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  mv_ext[0] = 0; st[1] = 15;
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));
  r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"a0000001-0000-4000-8000-000000000003\"}").find("\"state\":\"succeeded\"") != std::string::npos);

  // Conflict when base mismatches preread -> MUST abort with REVISION_CONFLICT & ZERO 0x64 writes
  now_ms += 1100;
  r.tx.clear();
  std::string wr_conf = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"a0000001-0000-4000-8000-000000000004\",\"params\":{"
      "\"move_threshold\":[null,null,null,35,null,null,null,null,null],"
      "\"base\":{\"move_threshold\":[null,null,null,42,null,null,null,null,null]}},\"confirm\":null}");
  assert(wr_conf.find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop(); r.loop();
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));  // preread is 40 != base 42
  r.loop(); r.loop();
  assert(count_tx_cmd(r.tx, 0x64) == 0);
  assert(tx_has(r.tx, hilink_frame({0xFE, 0x00})));
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"a0000001-0000-4000-8000-000000000004\"}").find("REVISION_CONFLICT") != std::string::npos);

  // R5-02: Write ACK timeout MUST NOT resend CMD_SET_SENSITIVITY; auto-readback succeeds if applied!
  now_ms += 1100;
  r.tx.clear();
  std::string wr_lost_ok = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"a0000001-0000-4000-8000-000000000005\",\"params\":{"
      "\"move_threshold\":[null,null,31,null,null,null,null,null,null]},\"confirm\":null}");
  assert(wr_lost_ok.find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop(); r.loop();
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));
  r.loop(); r.loop();
  assert(count_tx_cmd(r.tx, 0x64) == 1);
  // Advance 650ms without sending 0x64 ACK!
  now_ms += 650;
  r.loop();
  assert(count_tx_cmd(r.tx, 0x64) == 1);  // CRITICAL: NOT resent!
  assert(tx_has(r.tx, hilink_frame({0x61, 0x00})));  // Auto-entered readback!
  mv_ext[2] = 31;
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));
  r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  br.service.poll(now_ms);
  std::string jl_ok = br.call(sid, req, 0x0042, "{\"op_id\":\"a0000001-0000-4000-8000-000000000005\"}");
  if (jl_ok.find("\"state\":\"succeeded\"") == std::string::npos) {
    std::fprintf(stderr, "jl_ok=%s\n", jl_ok.c_str());
    assert(false);
  }
  assert(jl_ok.find("\"verified\":true") != std::string::npos);

  // R5-02: Write ACK lost AND NOT applied -> ACK_TIMEOUT
  now_ms += 1100;
  r.tx.clear();
  std::string wr_lost_fail = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"a0000001-0000-4000-8000-000000000006\",\"params\":{"
      "\"move_threshold\":[null,null,32,null,null,null,null,null,null]},\"confirm\":null}");
  assert(wr_lost_fail.find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop(); r.loop();
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));
  r.loop(); r.loop();
  now_ms += 650;
  r.loop();
  assert(count_tx_cmd(r.tx, 0x64) == 1);
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));  // Still 31, not 32
  r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"a0000001-0000-4000-8000-000000000006\"}").find("ACK_TIMEOUT") != std::string::npos);

  // R5-02: Multi-gate partial write NACK on gate 7 after gate 6 ACKed -> PARTIAL_WRITE
  now_ms += 1100;
  r.tx.clear();
  std::string wr_part = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"a0000001-0000-4000-8000-000000000007\",\"params\":{"
      "\"move_threshold\":[null,null,null,null,null,null,11,12,null]},\"confirm\":null}");
  assert(wr_part.find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop(); r.loop();
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));
  r.loop(); r.loop();
  // Wrong ACK cmd (0x65) ignored, then real 0x64 ACK + duplicate 0x64 ACK
  r.push_rx(hilink_frame({0x65, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  r.push_rx(hilink_frame({0x64, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  // Second write fails with NACK status=1
  r.push_rx(hilink_frame({0x64, 0x01, 0x01, 0x00}));
  r.loop(); r.loop();
  mv_ext[6] = 11;
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_ext, st, 5)));
  r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"a0000001-0000-4000-8000-000000000007\"}").find("PARTIAL_WRITE") != std::string::npos);

  // R5-02: Service timeout cancels remaining multi-gate writes cleanly
  r.tx.clear();
  std::string wr_cancel = br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"a0000001-0000-4000-8000-000000000008\",\"params\":{"
      "\"max_moving_gate\":7,\"move_threshold\":[null,null,null,null,null,null,null,13,null]},\"confirm\":null}");
  assert(wr_cancel.find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop(); r.loop();
  now_ms += 10500;
  br.service.poll(now_ms);
  r.loop();
  assert(tx_has(r.tx, hilink_frame({0xFE, 0x00})));
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  assert(count_tx_cmd(r.tx, 0x64) == 0);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"a0000001-0000-4000-8000-000000000008\"}").find("\"state\":\"failed\"") != std::string::npos);

  // Refresh lease or open session cleanly before R5-03
  br.call(sid, req, 0x0002, "{}");

  // R5-03: Truncated 0x61 ACK {0x61, 0x01, 0x00, 0x00} MUST FAIL & NOT update read_ms or reuse stale params!
  br.call(sid, req, 0x0003, "{}");
  now_ms += 605000;
  br.service.poll(now_ms);
  sid = br.open_session(req);
  std::string before_st = br.call(sid, req, 0x0012, "{}");
  std::string rd_t = br.call(sid, req, 0x0041, "{\"action_id\":\"radar.params_read\",\"op_id\":\"a0000001-0000-4000-8000-000000000009\",\"params\":{},\"confirm\":null}");
  if (rd_t.find("\"ok\":true") == std::string::npos) { std::fprintf(stderr, "rd_t=%s\n", rd_t.c_str()); assert(false); }
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop(); r.loop();
  r.push_rx(hilink_frame({0x61, 0x01, 0x00, 0x00}));  // Truncated payload!
  r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  br.service.poll(now_ms);
  std::string j_trunc = br.call(sid, req, 0x0042, "{\"op_id\":\"a0000001-0000-4000-8000-000000000009\"}");
  assert(j_trunc.find("\"state\":\"failed\"") != std::string::npos);
  // Out-of-range payload (sens=120) also rejected
  assert(br.call(sid, req, 0x0041, "{\"action_id\":\"radar.params_read\",\"op_id\":\"a0000001-0000-4000-8000-00000000000a\",\"params\":{},\"confirm\":null}").find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
  r.loop(); r.loop();
  uint8_t mv_bad[9] = {50, 120, 50, 40, 50, 77, 11, 50, 50};
  r.push_rx(hilink_frame(make_ack61(8, 8, mv_bad, st, 5)));
  r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00}));
  r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"a0000001-0000-4000-8000-00000000000a\"}").find("\"state\":\"failed\"") != std::string::npos);

  // R5-07: presence=true + distance=0 with split=0 MUST report areas.configured valid AND areas.occupancy unknown!
  now_ms += 100;
  // Data frame: F4 F3 F2 F1, len=23 (0x17 00), type=0x02, 0xAA, state=0x01, mov_dist=0, mov_en=50, stat_dist=0, stat_en=0, det_dist=0, 0x55, 0x00, F8 F7 F6 F5
  std::vector<uint8_t> d_zero{0xF4, 0xF3, 0xF2, 0xF1, 0x0D, 0x00, 0x02, 0xAA, 0x01, 0, 0, 50, 0, 0, 0, 0, 0, 0x55, 0x00, 0xF8, 0xF7, 0xF6, 0xF5};
  r.push_rx(d_zero);
  r.loop();
  assert(br.view.has_presence && br.view.presence);
  assert(br.view.has_area_ready && br.view.area_ready == 2);
  assert(!br.view.has_areas);
  now_ms += 1100;
  br.service.poll(now_ms);
  auto evz = br.drain_events();
  bool saw_unknown_area = false;
  for (const auto &kv : evz) {
    if (kv.first == 0x8001 && kv.second.find("\"areas.configured\":{\"value\":2,\"quality\":\"valid\"") != std::string::npos &&
        kv.second.find("\"areas.occupancy\":{\"value\":0,\"quality\":\"valid\"") == std::string::npos) {
      saw_unknown_area = true;
    }
  }
  assert(saw_unknown_area);

  // Real distance=200 recovers far occupied (area_bits == 2)
  std::vector<uint8_t> d_200{0xF4, 0xF3, 0xF2, 0xF1, 0x0D, 0x00, 0x02, 0xAA, 0x01, 200, 0, 50, 0, 0, 0, 200, 0, 0x55, 0x00, 0xF8, 0xF7, 0xF6, 0xF5};
  r.push_rx(d_200);
  r.loop();
  if (!(br.view.has_areas && br.view.area_bits == 2)) {
    std::fprintf(stderr, "after d_200: has_pres=%d pres=%d has_dist=%d dist=%u has_areas=%d bits=%u ready=%u\n",
                 br.view.has_presence, br.view.presence, br.view.has_distance, br.view.distance_cm,
                 br.view.has_areas, br.view.area_bits, br.view.area_ready);
    assert(false);
  }
}

int main() {
  run_ld2410_suite<RadarT>();
  std::printf("case_r5_ld2410 PASSED\n");
  return 0;
}
'''

CASE_R5_LD2412 = R5_HELPERS + r'''
#include "ld2412.h"

static std::vector<uint8_t> ld2412_basic(uint8_t state = 0x01, uint16_t mdist = 120, uint16_t sdist = 0) {
  return {0xF4, 0xF3, 0xF2, 0xF1, 0x0B, 0x00, 0x02, 0xAA, state,
          static_cast<uint8_t>(mdist & 0xFF), static_cast<uint8_t>(mdist >> 8), 20,
          static_cast<uint8_t>(sdist & 0xFF), static_cast<uint8_t>(sdist >> 8), 10, 0x55, 0x00, 0xF8, 0xF7, 0xF6, 0xF5};
}
static std::vector<uint8_t> ld2412_eng() {
  std::vector<uint8_t> f{0xF4, 0xF3, 0xF2, 0xF1, 0x2B, 0x00, 0x01, 0xAA, 0x01, 0x78, 0x00, 40, 0x78, 0x00, 30, 13, 13};
  for (int i = 0; i < 14; i++) f.push_back(static_cast<uint8_t>(i + 1));
  for (int i = 0; i < 14; i++) f.push_back(static_cast<uint8_t>(i + 2));
  f.insert(f.end(), {100, 0x00, 0x55, 0x00, 0xF8, 0xF7, 0xF6, 0xF5});
  return f;
}

int main() {
  now_ms = 60000;
  ld2412::ld2412Component r;
  Bridge br;
  br.attach(&r);
  r.set_engineering_mode(false);
  r.set_area_split(0.f);
  r.set_area_confirm_ms(0);
  r.set_area_clear_ms(0);
  r.set_area_pass_speed(0.f);
  r.setup();
  uint32_t req = 0;
  uint32_t sid = br.open_session(req);

  // Finish boot version query cleanly
  r.push_rx(ld2412_basic()); r.loop();
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00})); r.loop();
  r.push_rx(hilink_frame({0xA0, 0x01, 0x00, 0x00, 0x12, 0x24, 0x10, 0x01, 0x10, 0x18, 0x04, 0x24})); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  r.tx.clear();

  auto make_r13_14 = [](uint8_t cmd, const uint8_t arr[14]) {
    std::vector<uint8_t> f{cmd, 0x01, 0x00, 0x00};
    for (int i = 0; i < 14; i++) f.push_back(arr[i]);
    return f;
  };
  uint8_t mv[14], st[14];
  for (int i = 0; i < 14; i++) { mv[i] = 50; st[i] = 30; }

  // R5-01: LD2412 preread merges external gate 7 change when saving gate 3
  assert(br.call(sid, req, 0x0041, "{\"action_id\":\"radar.params_read\",\"op_id\":\"b0000001-0000-4000-8000-000000000001\",\"params\":{},\"confirm\":null}").find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00})); r.loop(); r.loop();
  r.push_rx(hilink_frame({0x12, 0x01, 0x00, 0x00, 1, 13, 30, 0, 0})); r.loop(); r.loop();
  r.push_rx(hilink_frame(make_r13_14(0x13, mv))); r.loop(); r.loop();
  r.push_rx(hilink_frame(make_r13_14(0x14, st))); r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  br.service.poll(now_ms);
  r.tx.clear();

  mv[7] = 90;  // External HA changed gate 7
  assert(br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"b0000001-0000-4000-8000-000000000002\",\"params\":{"
      "\"move_threshold\":[null,null,null,38,null,null,null,null,null,null,null,null,null,null],"
      "\"base\":{\"move_threshold\":[null,null,null,50,null,null,null,null,null,null,null,null,null,null]}},\"confirm\":null}").find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00})); r.loop(); r.loop();
  r.push_rx(hilink_frame({0x12, 0x01, 0x00, 0x00, 1, 13, 30, 0, 0})); r.loop(); r.loop();
  r.push_rx(hilink_frame(make_r13_14(0x13, mv))); r.loop(); r.loop();
  r.push_rx(hilink_frame(make_r13_14(0x14, st))); r.loop(); r.loop();
  // Must write gate 3=38 AND keep gate 7=90 in 14-byte CMD_WRITE_MOVE_SENS (0x03)
  assert(count_tx_cmd(r.tx, 0x03) == 1);
  mv[3] = 38;
  assert(tx_has(r.tx, {0x03, 0x00, 50, 50, 50, 38, 50, 50, 50, 90}));
  r.push_rx(hilink_frame({0x03, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  r.push_rx(hilink_frame({0x12, 0x01, 0x00, 0x00, 1, 13, 30, 0, 0})); r.loop(); r.loop();
  r.push_rx(hilink_frame(make_r13_14(0x13, mv))); r.loop(); r.loop();
  r.push_rx(hilink_frame(make_r13_14(0x14, st))); r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"b0000001-0000-4000-8000-000000000002\"}").find("\"state\":\"succeeded\"") != std::string::npos);

  // R5-02: Write ACK lost on CMD_WRITE_BASIC does NOT resend 0x02; readback verifies
  now_ms += 1100;
  r.tx.clear();
  assert(br.call(sid, req, 0x0041, "{\"action_id\":\"radar.params_set\",\"op_id\":\"b0000001-0000-4000-8000-000000000003\",\"params\":{\"unmanned_duration_s\":45},\"confirm\":null}").find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00})); r.loop(); r.loop();
  r.push_rx(hilink_frame({0x12, 0x01, 0x00, 0x00, 1, 13, 30, 0, 0})); r.loop(); r.loop();
  r.push_rx(hilink_frame(make_r13_14(0x13, mv))); r.loop(); r.loop();
  r.push_rx(hilink_frame(make_r13_14(0x14, st))); r.loop(); r.loop();
  assert(count_tx_cmd(r.tx, 0x02) == 1);
  now_ms += 650;
  r.loop();
  assert(count_tx_cmd(r.tx, 0x02) == 1);  // NOT resent!
  r.push_rx(hilink_frame({0x12, 0x01, 0x00, 0x00, 1, 13, 45, 0, 0})); r.loop(); r.loop();
  r.push_rx(hilink_frame(make_r13_14(0x13, mv))); r.loop(); r.loop();
  r.push_rx(hilink_frame(make_r13_14(0x14, st))); r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"b0000001-0000-4000-8000-000000000003\"}").find("\"state\":\"succeeded\"") != std::string::npos);

  // R5-03: Truncated 0x12 fails safely
  now_ms += 1100;
  assert(br.call(sid, req, 0x0041, "{\"action_id\":\"radar.params_read\",\"op_id\":\"b0000001-0000-4000-8000-000000000004\",\"params\":{},\"confirm\":null}").find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00})); r.loop(); r.loop();
  r.push_rx(hilink_frame({0x12, 0x01, 0x00, 0x00})); r.loop(); r.loop();  // Truncated!
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"b0000001-0000-4000-8000-000000000004\"}").find("\"state\":\"failed\"") != std::string::npos);

  // R5-07: LD2412 presence=true, dist=0 with split=0 -> areas.occupancy unknown
  now_ms += 100;
  r.push_rx(ld2412_basic(0x01, 0, 0)); r.loop();
  assert(br.view.has_presence && br.view.presence && br.view.has_area_ready && !br.view.has_areas);

  // R5-08: Disconnect WHILE kWaitVerifyData (immediately after 0xFE of eng enable, BEFORE eng frame arrives!)
  r.tx.clear();
  assert(br.call(sid, req, 0x0041, "{\"action_id\":\"radar.eng_mode\",\"op_id\":\"b0000001-0000-4000-8000-000000000005\",\"params\":{\"enabled\":true},\"confirm\":null}").find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00})); r.loop(); r.loop();
  r.push_rx(hilink_frame({0x62, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  // Currently in OpStep::kWaitVerifyData! Now disconnect session immediately!
  r.tx.clear();
  br.call(sid, req, 0x0003, "{}");
  assert(tx_has(r.tx, hilink_frame({0xFF, 0x00, 0x01, 0x00})));
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00})); r.loop(); r.loop();
  assert(tx_has(r.tx, hilink_frame({0x63, 0x00})));
  r.push_rx(hilink_frame({0x63, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  assert(tx_has(r.tx, hilink_frame({0xFE, 0x00})));
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  // Feed a still-eng frame first -> MUST fail VERIFY_FAILED (NOT report off!)
  now_ms += 100;
  r.push_rx(ld2412_eng()); r.loop(); r.loop();
  sid = br.open_session(req);
  assert(br.call(sid, req, 0x0012, "{}").find("\"state\":\"failed\"") != std::string::npos);

  // Now test timeout -> stale -> basic frame recovers off
  br.call(sid, req, 0x0003, "{}");
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00})); r.loop(); r.loop();
  r.push_rx(hilink_frame({0x63, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  now_ms += 1500;
  r.loop(); r.loop();
  sid = br.open_session(req);
  assert(br.call(sid, req, 0x0012, "{}").find("\"state\":\"stale\"") != std::string::npos);
  now_ms += 100;
  r.push_rx(ld2412_basic(0x01, 120, 0)); r.loop();
  assert(br.call(sid, req, 0x0012, "{}").find("\"state\":\"off\"") != std::string::npos);

  std::printf("case_r5_ld2412 PASSED\n");
  return 0;
}
'''

CASE_R5_LD2420 = R5_HELPERS + r'''
#include "ld2420.h"

int main() {
  now_ms = 70000;
  ld2420::LD2420Component r;
  Bridge br;
  br.attach(&r);
  r.set_area_split(0.f);
  r.set_area_confirm_ms(0);
  r.set_area_clear_ms(0);
  r.set_area_pass_speed(0.f);
  uint32_t req = 0;
  uint32_t sid = br.open_session(req);
  now_ms += 1000;

  auto feed_read_all = [&](uint32_t min_g, uint32_t max_g, uint32_t dur, const uint32_t mth[16], const uint32_t sth[16]) {
    r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x02, 0x00})); r.loop(); r.loop();
    r.push_rx(hilink_frame({0x08, 0x01, 0x00, 0x00,
                            static_cast<uint8_t>(min_g), 0, 0, 0,
                            static_cast<uint8_t>(max_g), 0, 0, 0,
                            static_cast<uint8_t>(dur & 0xFF), static_cast<uint8_t>(dur >> 8), 0, 0}));
    r.loop(); r.loop();
    for (int g = 0; g < 16; g++) {
      r.push_rx(hilink_frame({0x08, 0x01, 0x00, 0x00,
                              static_cast<uint8_t>(mth[g] & 0xFF), static_cast<uint8_t>(mth[g] >> 8), 0, 0,
                              static_cast<uint8_t>(sth[g] & 0xFF), static_cast<uint8_t>(sth[g] >> 8), 0, 0}));
      r.loop(); r.loop();
    }
  };

  uint32_t mth[16], sth[16];
  for (int i = 0; i < 16; i++) { mth[i] = 500 + i; sth[i] = 300 + i; }

  // R5-01: Single move_threshold gate 3 write ONLY emits reg 0x0013 (NEVER writes 0x0023 still_threshold!)
  r.tx.clear();
  assert(br.call(
      sid, req, 0x0041,
      "{\"action_id\":\"radar.params_set\",\"op_id\":\"c0000001-0000-4000-8000-000000000001\",\"params\":{"
      "\"move_threshold\":[null,null,null,777,null,null,null,null,null,null,null,null,null,null,null,null]},\"confirm\":null}").find("\"ok\":true") != std::string::npos);
  feed_read_all(1, 12, 60, mth, sth);
  assert(count_tx_cmd(r.tx, 0x07) == 1);
  // Frame with 1 reg pair has len=8 (0x08, 0x00), cmd=0x07, 0x00, reg=0x13, 0x00, val=777 (0x09 0x03 0x00 0x00)
  assert(tx_has(r.tx, {0x08, 0x00, 0x07, 0x00, 0x13, 0x00, 0x09, 0x03, 0x00, 0x00}));
  r.push_rx(hilink_frame({0x07, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  mth[3] = 777;
  r.push_rx(hilink_frame({0x08, 0x01, 0x00, 0x00, 1, 0, 0, 0, 12, 0, 0, 0, 60, 0, 0, 0})); r.loop(); r.loop();
  for (int g = 0; g < 16; g++) {
    r.push_rx(hilink_frame({0x08, 0x01, 0x00, 0x00,
                            static_cast<uint8_t>(mth[g] & 0xFF), static_cast<uint8_t>(mth[g] >> 8), 0, 0,
                            static_cast<uint8_t>(sth[g] & 0xFF), static_cast<uint8_t>(sth[g] >> 8), 0, 0}));
    r.loop(); r.loop();
  }
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"c0000001-0000-4000-8000-000000000001\"}").find("\"state\":\"succeeded\"") != std::string::npos);

  // R5-02: Write ACK timeout on CMD_WRITE_ABD_PARAM does NOT resend 0x07
  now_ms += 1100;
  r.tx.clear();
  assert(br.call(sid, req, 0x0041, "{\"action_id\":\"radar.params_set\",\"op_id\":\"c0000001-0000-4000-8000-000000000002\",\"params\":{\"max_gate\":10},\"confirm\":null}").find("\"ok\":true") != std::string::npos);
  feed_read_all(1, 12, 60, mth, sth);
  assert(count_tx_cmd(r.tx, 0x07) == 1);
  assert(tx_has(r.tx, {0x08, 0x00, 0x07, 0x00, 0x01, 0x00, 10, 0, 0, 0}));
  now_ms += 650;
  r.loop();
  assert(count_tx_cmd(r.tx, 0x07) == 1);  // NOT resent!
  // Feed readback with max_gate still 12 -> fails ACK_TIMEOUT
  r.push_rx(hilink_frame({0x08, 0x01, 0x00, 0x00, 1, 0, 0, 0, 12, 0, 0, 0, 60, 0, 0, 0})); r.loop(); r.loop();
  for (int g = 0; g < 16; g++) {
    r.push_rx(hilink_frame({0x08, 0x01, 0x00, 0x00,
                            static_cast<uint8_t>(mth[g] & 0xFF), static_cast<uint8_t>(mth[g] >> 8), 0, 0,
                            static_cast<uint8_t>(sth[g] & 0xFF), static_cast<uint8_t>(sth[g] >> 8), 0, 0}));
    r.loop(); r.loop();
  }
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"c0000001-0000-4000-8000-000000000002\"}").find("ACK_TIMEOUT") != std::string::npos);

  // R5-03: Truncated 0x08 ACK {0x08, 0x01, 0x00, 0x00} after previous read MUST FAIL ACK_INVALID / never reuse stale data[]!
  now_ms += 1100;
  assert(br.call(sid, req, 0x0041, "{\"action_id\":\"radar.params_read\",\"op_id\":\"c0000001-0000-4000-8000-000000000003\",\"params\":{},\"confirm\":null}").find("\"ok\":true") != std::string::npos);
  r.push_rx(hilink_frame({0xFF, 0x01, 0x00, 0x00, 0x02, 0x00})); r.loop(); r.loop();
  r.push_rx(hilink_frame({0x08, 0x01, 0x00, 0x00})); r.loop(); r.loop();  // Missing 3-word payload!
  r.push_rx(hilink_frame({0xFE, 0x01, 0x00, 0x00})); r.loop(); r.loop();
  br.service.poll(now_ms);
  assert(br.call(sid, req, 0x0042, "{\"op_id\":\"c0000001-0000-4000-8000-000000000003\"}").find("\"state\":\"failed\"") != std::string::npos);

  // R5-07: LD2420 simple mode Range 0 (and ON) keeps areas.configured valid and areas.occupancy unknown
  now_ms += 100;
  r.push_rx(hilink_frame({0x12, 0x01, 0x00, 0x00}));
  r.set_system_mode(0x0064);
  std::string msg = "ON\r\nRange 0\r\n";
  r.push_rx(std::vector<uint8_t>(msg.begin(), msg.end()));
  r.loop();
  assert(br.view.has_presence && br.view.presence && br.view.has_area_ready && !br.view.has_areas);

  std::printf("case_r5_ld2420 PASSED\n");
  return 0;
}
'''

CASE_R5_LD2411S = R5_HELPERS + r'''
#include "ld2411s.h"

int main() {
  now_ms = 80000;
  ld2411s::LD2411SComponent r11;
  Bridge br;
  br.attach(&r11);
  r11.setup();
  r11.set_area_split(0.f);
  r11.set_area_confirm_ms(0);
  r11.set_area_clear_ms(0);
  r11.set_area_pass_speed(0.f);
  uint32_t req = 0, sid = br.open_session(req);
  (void)sid;
  r11.push_rx({0xAA, 0xAA, 0x01, 0x00, 0x00, 0x55, 0x55});
  r11.loop();
  assert(br.view.has_presence && br.view.presence && br.view.has_area_ready && br.view.area_ready == 2);
  assert(!br.view.has_areas);
  r11.push_rx({0xAA, 0xAA, 0x01, 150, 0x00, 0x55, 0x55});
  r11.loop();
  assert(br.view.has_areas && br.view.area_bits == 2);
  std::printf("case_r5_ld2411s PASSED\n");
  return 0;
}
'''

CASE_R5_RD03E = R5_HELPERS + r'''
#include "rd03e.h"

int main() {
  now_ms = 82000;
  rd03e::RD03EComponent r03;
  Bridge br;
  br.attach(&r03);
  r03.setup();
  r03.set_area_split(0.f);
  r03.set_area_confirm_ms(0);
  r03.set_area_clear_ms(0);
  r03.set_area_pass_speed(0.f);
  uint32_t req = 0;
  br.open_session(req);
  r03.push_rx({0xAA, 0xAA, 0x01, 0x00, 0x00, 0x55, 0x55});
  r03.loop();
  assert(br.view.has_presence && br.view.presence && br.view.has_area_ready && br.view.area_ready == 2);
  assert(!br.view.has_areas);
  r03.push_rx({0xAA, 0xAA, 0x01, 150, 0x00, 0x55, 0x55});
  r03.loop();
  assert(br.view.has_areas && br.view.area_bits == 2);
  std::printf("case_r5_rd03e PASSED\n");
  return 0;
}
'''


class GaR5SafetyAndRecoveryTest(unittest.TestCase):
    @unittest.skipUnless(_compiler(), "clang++ or g++ required")
    def test_r5_production_drivers_and_service(self):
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

            base_flags = [
                _compiler(), "-std=c++20", "-D_USE_MATH_DEFINES",
                "-DUSE_NUMBER", "-DUSE_BUTTON", "-DUSE_SELECT",
                "-include", str(harness_hdr), "-I", str(root),
                "-I", str(ROOT / "components" / "mmwave_host"),
                "-I", str(ROOT / "protocol" / "cpp"),
            ]
            # Precompile shared host & protocol objects once (protocol C++ without ESPHome harness stubs)
            shared_objs = []
            svc_obj = root / "mwcp_service.o"
            r_svc = subprocess.run(
                base_flags + ["-c", str(ROOT / "components" / "mmwave_host" / "mwcp_service.cpp"), "-o", str(svc_obj)],
                cwd=ROOT, capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(r_svc.returncode, 0, r_svc.stderr[-4000:])
            shared_objs.append(str(svc_obj))
            for cpp in [
                ROOT / "protocol" / "cpp" / "mwcp_codec.cpp",
                ROOT / "protocol" / "cpp" / "mwcp_json.cpp",
            ]:
                out = root / (cpp.stem + ".o")
                r = subprocess.run(
                    [_compiler(), "-std=c++20", "-I", str(ROOT / "protocol" / "cpp"), "-c", str(cpp), "-o", str(out)],
                    cwd=ROOT, capture_output=True, text=True, timeout=120,
                )
                self.assertEqual(r.returncode, 0, f"{cpp}: {r.stderr[-4000:]}")
                shared_objs.append(str(out))

            executables = [
                ("r5_ld2410b", CASE_R5_LD2410_BODY, "ld2410b", "ld2410b/ld2410b.cpp", []),
                ("r5_ld2410c", CASE_R5_LD2410_BODY, "ld2410c", "ld2410c/ld2410c.cpp", ["-DUSE_LD2410C"]),
                ("r5_ld2412", CASE_R5_LD2412, "ld2412", "ld2412/ld2412.cpp", []),
                ("r5_ld2420", CASE_R5_LD2420, "ld2420", "ld2420/ld2420.cpp", []),
                ("r5_ld2411s", CASE_R5_LD2411S, "ld2411s", "ld2411s/ld2411s.cpp", []),
                ("r5_rd03e", CASE_R5_RD03E, "rd03e", "rd03e/rd03e.cpp", []),
            ]
            for name, code, comp_dir, comp_cpp, extra_flags in executables:
                src = root / f"{name}.cpp"
                src.write_text(code, encoding="utf-8")
                c_obj = root / f"{comp_dir}.o"
                rc = subprocess.run(
                    base_flags + extra_flags + ["-I", str(ROOT / "components" / comp_dir), "-c", str(ROOT / "components" / comp_cpp), "-o", str(c_obj)],
                    cwd=ROOT, capture_output=True, text=True, timeout=120,
                )
                self.assertEqual(rc.returncode, 0, f"{comp_cpp}: {rc.stderr[-4000:]}")
                s_obj = root / f"{name}.o"
                rs = subprocess.run(
                    base_flags + extra_flags + ["-I", str(ROOT / "components" / comp_dir), "-c", str(src), "-o", str(s_obj)],
                    cwd=ROOT, capture_output=True, text=True, timeout=120,
                )
                self.assertEqual(rs.returncode, 0, f"{src}: {rs.stderr[-4000:]}")
                objs = [*shared_objs, str(c_obj), str(s_obj)]
                exe = root / (f"{name}.exe" if os.name == "nt" else name)
                link = subprocess.run(
                    [_compiler(), "-std=c++20", "-static-libgcc", "-static-libstdc++", *objs, "-o", str(exe)],
                    cwd=ROOT, capture_output=True, text=True, timeout=120,
                )
                self.assertEqual(link.returncode, 0, link.stderr[-4000:])
                ran = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True, timeout=30)
                self.assertEqual(ran.returncode, 0, f"{name}: {ran.stdout}\n{ran.stderr}")


if __name__ == "__main__":
    unittest.main()
