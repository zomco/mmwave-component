#include "ld2411s.h"
#include "radar_observe.h"

#include <cstdio>
#include <cstring>

extern "C" int mwcp_ld2411s_probe_json(char *out, size_t cap);

namespace {

int g_failed = 0;

void expect(bool ok, const char *name) {
  if (!ok) {
    std::fprintf(stderr, "FAIL %s\n", name);
    g_failed++;
  }
}

struct Host {
  mwcp_host::RadarView view{};
};

void production_observer(const mwcp_host::MwcpSample &sample, void *user) {
  auto *host = static_cast<Host *>(user);
  if (sample.r60_kind != 0) {
    mwcp_host::apply_observation(host->view, sample.r60_kind, sample.presence, sample.distance_cm, sample.r60_local_x,
                                 sample.r60_local_y, sample.local_z_cm, sample.r60_room_x, sample.r60_room_y,
                                 sample.r60_in_boundary, sample.r60_rate, sample.sample_ms);
  } else {
    mwcp_host::apply_frame(host->view, sample);
  }
  host->view.source_seq++;
}

void feed(esphome::ld2411s::LD2411SComponent &radar, const uint8_t *frame, size_t count) {
  radar.test_supply(frame, count);
  radar.loop();
}

void test_silence() {
  esphome::host_test_millis() = 8000;
  esphome::ld2411s::LD2411SComponent radar;
  Host host;
  radar.mwcp_set_observer(production_observer, &host);
  radar.loop();
  const auto shape = mwcp_host::telemetry_shape(host.view, 8000);
  expect(host.view.frames == 0 && host.view.source_seq == 0 && !host.view.has_presence &&
             std::strcmp(shape.presence_value, "null") == 0 && std::strcmp(shape.presence_quality, "unknown") == 0,
         "no input stays unknown");
  expect(radar.probe_rx_bytes() == 0 && radar.probe_accepted() == 0 && radar.probe_rejected() == 0,
         "no input has no uart counts");
}

void test_absence() {
  esphome::host_test_millis() = 9000;
  esphome::ld2411s::LD2411SComponent radar;
  Host host;
  radar.mwcp_set_observer(production_observer, &host);
  const uint8_t frame[] = {0xAA, 0xAA, 0x00, 0x00, 0x00, 0x55, 0x55};
  feed(radar, frame, sizeof(frame));
  const auto shape = mwcp_host::telemetry_shape(host.view, 9000);
  expect(host.view.frames == 1 && host.view.source_seq == 1 && host.view.has_presence && !host.view.presence &&
             !host.view.has_distance && std::strcmp(shape.presence_value, "false") == 0 &&
             std::strcmp(shape.presence_quality, "valid") == 0 && std::strcmp(shape.targets_quality, "valid") == 0,
         "legal nobody is valid absence");
  expect(radar.probe_rx_bytes() == 7 && radar.probe_accepted() == 1 && radar.probe_rejected() == 0,
         "legal nobody counts one accepted frame");
  expect(radar.probe_observer_bound() && radar.probe_emits() == 1, "accepted frame emits once");
  char probe[192];
  const int pn = mwcp_ld2411s_probe_json(probe, sizeof(probe));
  expect(pn > 0 && std::strstr(probe, "\"uart_bytes\":7") != nullptr &&
             std::strstr(probe, "\"valid_frames\":1") != nullptr &&
             std::strstr(probe, "\"observer_bound\":1") != nullptr &&
             std::strstr(probe, "\"emitted\":1") != nullptr,
         "probe json reports the accepted frame");
  char status[320];
  std::snprintf(status, sizeof(status), "{\"ok\":true,\"result\":{\"counters\":{}}}");
  const int unchanged = mwcp_host::mwcp_append_probe(status, static_cast<int>(std::strlen(status)), sizeof(status), "");
  expect(unchanged > 0 && std::strstr(status, "ld2411s_probe") == nullptr, "empty probe leaves status unchanged");
  const int inserted =
      mwcp_host::mwcp_append_probe(status, static_cast<int>(std::strlen(status)), sizeof(status), probe);
  expect(inserted > unchanged && std::strstr(status, "\"radar_probe\"") != nullptr &&
             status[std::strlen(status) - 1] == '}' && status[std::strlen(status) - 2] == '}',
         "status keeps valid json with the probe");
}

void test_moving_and_micro() {
  esphome::host_test_millis() = 10000;
  esphome::ld2411s::LD2411SComponent radar;
  Host host;
  radar.mwcp_set_observer(production_observer, &host);
  const uint8_t moving[] = {0xAA, 0xAA, 0x01, 0x2C, 0x01, 0x55, 0x55};
  feed(radar, moving, sizeof(moving));
  expect(host.view.presence && host.view.has_distance && host.view.distance_cm == 300 && host.view.target_n == 1 &&
             host.view.targets[0].range && host.view.targets[0].range_cm == 300 && host.view.source_seq == 1,
         "moving target is 300 cm");
  const uint8_t micro[] = {0xAA, 0xAA, 0x02, 0x3F, 0x00, 0x55, 0x55};
  feed(radar, micro, sizeof(micro));
  const auto shape = mwcp_host::telemetry_shape(host.view, 10000);
  expect(host.view.presence && host.view.distance_cm == 63 && host.view.motion_state == 0x02 && host.view.source_seq == 2 &&
             std::strcmp(shape.presence_value, "true") == 0 && std::strcmp(shape.presence_quality, "valid") == 0,
         "manual micro example is 63 cm");
}

void test_split_and_noise() {
  esphome::host_test_millis() = 11000;
  esphome::ld2411s::LD2411SComponent radar;
  Host host;
  radar.mwcp_set_observer(production_observer, &host);
  const uint8_t head[] = {0x11, 0xAA, 0xAA, 0x00};
  feed(radar, head, sizeof(head));
  expect(host.view.frames == 0, "a partial frame emits nothing");
  const uint8_t tail[] = {0x00, 0x00, 0x55, 0x55};
  feed(radar, tail, sizeof(tail));
  expect(host.view.frames == 1 && host.view.has_presence && !host.view.presence, "split nobody frame recovers");
  const uint8_t bad[] = {0xAA, 0xAA, 0x01, 0x01, 0x00, 0x00, 0x00};
  feed(radar, bad, sizeof(bad));
  expect(host.view.frames == 1 && host.view.source_seq == 1 && radar.probe_rejected() == 1,
         "bad tail does not invent a sample");
  const uint8_t next[] = {0xAA, 0xAA, 0x01, 0x0A, 0x00, 0x55, 0x55};
  feed(radar, next, sizeof(next));
  expect(host.view.frames == 2 && host.view.presence && host.view.distance_cm == 10, "a later legal frame still counts");
}

}

int main() {
  test_silence();
  test_absence();
  test_moving_and_micro();
  test_split_and_noise();
  if (g_failed != 0) {
    std::fprintf(stderr, "%d failed\n", g_failed);
    return 1;
  }
  std::printf("ld2411s loop passed\n");
  return 0;
}
