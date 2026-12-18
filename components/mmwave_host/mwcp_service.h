#pragma once
#ifndef MWCP_HOST_MWCP_SERVICE_H
#define MWCP_HOST_MWCP_SERVICE_H

#include <stddef.h>
#include <stdint.h>

namespace mwcp_host {

static const int kJobCap = 8;
static const uint32_t kJobKeepMs = 300000;
static const int kReplay = 4;
static const int kPage = 2;
static const int kScanCap = 64;
static const int kTokenCap = 32;
static const int kCommitRing = 4;
static const uint32_t kSessionTtlMs = 15000;
static const int kMaxEventJson = 3072;
static const int kRadarTargetCap = 8;

static const uint32_t MWCP_CAP_PRESENCE = 1u << 0;
static const uint32_t MWCP_CAP_DISTANCE = 1u << 1;
static const uint32_t MWCP_CAP_XY = 1u << 2;
static const uint32_t MWCP_CAP_Z = 1u << 3;
static const uint32_t MWCP_CAP_SPEED = 1u << 4;
static const uint32_t MWCP_CAP_MOTION = 1u << 5;
static const uint32_t MWCP_CAP_BODY = 1u << 6;
static const uint32_t MWCP_CAP_BREATH = 1u << 7;
static const uint32_t MWCP_CAP_HEART = 1u << 8;
static const uint32_t MWCP_CAP_SLEEP = 1u << 9;
static const uint32_t MWCP_CAP_AREAS = 1u << 10;
static const uint32_t MWCP_CAP_INSTALL = 1u << 11;
static const uint32_t MWCP_CAP_BOUNDARY = 1u << 12;
static const uint32_t MWCP_CAP_RESET = 1u << 13;
static const uint32_t MWCP_CAP_RANGE_CONFIG = 1u << 14;
// Every capability the historical R60 catalog marks supported. Speed stays off.
static const uint32_t MWCP_CAP_R60 = MWCP_CAP_PRESENCE | MWCP_CAP_DISTANCE | MWCP_CAP_XY | MWCP_CAP_Z |
                                     MWCP_CAP_MOTION | MWCP_CAP_BODY | MWCP_CAP_BREATH | MWCP_CAP_HEART |
                                     MWCP_CAP_SLEEP | MWCP_CAP_AREAS | MWCP_CAP_INSTALL | MWCP_CAP_BOUNDARY |
                                     MWCP_CAP_RESET;

struct RadarTarget {
  uint8_t slot = 0;
  bool xy = false;
  float local_x = 0;
  float local_y = 0;
  bool has_room = false;
  float room_x = 0;
  float room_y = 0;
  bool in_boundary = false;
  bool has_speed = false;
  float speed_cm_s = 0;
  bool range = false;
  uint16_t range_cm = 0;
};

struct RadarView {
  bool seen_frame = false;
  uint32_t last_frame_ms = 0;
  uint32_t frames = 0;
  uint32_t errors = 0;
  bool has_presence = false;
  bool presence = false;
  uint32_t presence_ms = 0;
  bool has_xy = false;
  int16_t local_x = 0;
  int16_t local_y = 0;
  int16_t local_z = 0;
  float room_x = 0;
  float room_y = 0;
  bool in_boundary = true;
  uint32_t position_ms = 0;
  bool has_distance = false;
  uint16_t distance_cm = 0;
  uint32_t distance_ms = 0;
  bool has_breath = false;
  float breath = 0;
  uint32_t breath_ms = 0;
  bool has_heart = false;
  float heart = 0;
  uint32_t heart_ms = 0;
  uint32_t source_seq = 0;
  bool has_speed = false;
  float speed_cm_s = 0;
  bool has_z = false;
  bool has_motion = false;
  uint8_t motion_state = 0;
  uint32_t motion_ms = 0;
  bool has_moving_energy = false;
  uint16_t moving_energy = 0;
  bool has_still_energy = false;
  uint16_t still_energy = 0;
  uint32_t energy_ms = 0;
  bool has_body = false;
  uint8_t body = 0;
  uint32_t body_ms = 0;
  bool has_sleep = false;
  uint8_t sleep_code = 0;
  uint32_t sleep_ms = 0;
  bool has_areas = false;
  uint8_t area_bits = 0;
  bool has_area_ready = false;
  uint8_t area_ready = 0;
  uint32_t area_ms = 0;
  bool has_enhanced = false;
  bool enhanced_presence = false;
  bool has_engineering_mode = false;
  bool engineering_active = false;
  uint8_t gate_n = 0;
  bool has_gate_move = false;
  bool has_gate_still = false;
  uint32_t gate_ms = 0;
  uint32_t gate_move[16]{};
  uint32_t gate_still[16]{};
  bool has_gate_threshold = false;
  uint8_t threshold_n = 0;
  uint32_t threshold_ms = 0;
  uint32_t gate_move_th[16]{};
  uint32_t gate_still_th[16]{};
  int target_n = 0;
  RadarTarget targets[kRadarTargetCap]{};
};

struct MwcpTarget {
  uint8_t slot = 0;
  bool xy = false;
  float local_x_cm = 0;
  float local_y_cm = 0;
  bool has_room = false;
  float room_x_cm = 0;
  float room_y_cm = 0;
  bool in_boundary = false;
  bool has_speed = false;
  float speed_cm_s = 0;
  bool range = false;
  uint16_t range_cm = 0;
};

/// One complete legal radar frame. Absent fields stay unset; a missing
/// distance is not reported as zero.
struct MwcpSample {
  uint32_t sample_ms = 0;
  bool has_presence = false;
  bool presence = false;
  // The UART stopped. This is not a measured absence and must not keep the
  // previous target. Default false so other models are unchanged.
  bool link_expired = false;
  bool has_distance = false;
  uint16_t distance_cm = 0;
  bool has_z = false;
  int16_t local_z_cm = 0;
  bool has_motion = false;
  uint8_t motion_state = 0;
  bool has_moving_energy = false;
  uint16_t moving_energy = 0;
  bool has_still_energy = false;
  uint16_t still_energy = 0;
  int target_count = 0;
  MwcpTarget targets[kRadarTargetCap]{};
  bool has_areas = false;
  uint8_t area_bits = 0;
  bool has_area_ready = false;
  uint8_t area_ready = 0;
  bool has_enhanced = false;
  bool enhanced_presence = false;
  bool has_engineering_mode = false;
  bool engineering_active = false;
  uint8_t gate_n = 0;
  bool has_gate_move = false;
  bool has_gate_still = false;
  uint32_t gate_move[16]{};
  uint32_t gate_still[16]{};
  bool has_gate_threshold = false;
  uint8_t threshold_n = 0;
  uint32_t gate_move_th[16]{};
  uint32_t gate_still_th[16]{};
  // Nonzero selects the historical R60 kind path. Zero uses one same-frame sample.
  uint8_t r60_kind = 0;
  int16_t r60_local_x = 0;
  int16_t r60_local_y = 0;
  float r60_room_x = 0;
  float r60_room_y = 0;
  bool r60_in_boundary = false;
  float r60_rate = 0;
};

typedef void (*MwcpObserver)(const MwcpSample &sample, void *user);

template<typename Areas> inline void note_areas(MwcpSample &sample, const Areas &areas) {
  sample.has_areas = true;
  uint8_t bits = 0;
  constexpr uint8_t limit = Areas::kAreas < 8 ? Areas::kAreas : 8;
  for (uint8_t i = 0; i < limit; i++) {
    if (areas.occupied(i))
      bits = static_cast<uint8_t>(bits | (1u << i));
  }
  sample.area_bits = bits;
  sample.has_area_ready = true;
  uint8_t ready = 0;
  for (uint8_t i = 0; i < limit; i++) {
    if (areas.defined(i))
      ready = static_cast<uint8_t>(ready | (1u << i));
  }
  sample.area_ready = ready;
}

// Near and far radial bands are the two configured 1D slots. The third polygon
// slot is not a band and must not be reported as an empty area.
template<typename Areas> inline void note_band_areas(MwcpSample &sample, const Areas &areas) {
  note_areas(sample, areas);
  sample.area_ready = areas.band_ready_mask();
}

template<typename Areas> inline void note_band_areas_unknown(MwcpSample &sample, const Areas &areas) {
  sample.has_areas = false;
  sample.area_bits = 0;
  sample.has_area_ready = true;
  sample.area_ready = areas.band_ready_mask();
}

inline void apply_frame(RadarView &view, const MwcpSample &sample) {
  if (sample.link_expired) {
    view.has_presence = false;
    view.presence = false;
    view.has_enhanced = false;
    view.enhanced_presence = false;
    view.engineering_active = false;
    view.has_distance = false;
    view.target_n = 0;
    view.has_xy = false;
    view.has_z = false;
    view.has_speed = false;
    view.has_motion = false;
    view.has_moving_energy = false;
    view.has_still_energy = false;
    view.has_body = false;
    view.has_breath = false;
    view.has_heart = false;
    view.has_sleep = false;
    view.has_areas = false;
    view.area_bits = 0;
    view.has_area_ready = false;
    view.area_ready = 0;
    view.gate_n = 0;
    view.has_gate_move = false;
    view.has_gate_still = false;
    return;
  }
  view.seen_frame = true;
  view.last_frame_ms = sample.sample_ms;
  view.frames++;
  view.target_n = 0;
  view.has_xy = false;
  view.has_speed = false;
  view.has_z = false;
  view.has_distance = sample.has_distance;
  view.has_motion = sample.has_motion;
  if (sample.has_motion) {
    view.motion_state = sample.motion_state;
    view.motion_ms = sample.sample_ms;
  }
  view.has_moving_energy = sample.has_moving_energy;
  if (sample.has_moving_energy) {
    view.moving_energy = sample.moving_energy;
    view.energy_ms = sample.sample_ms;
  }
  view.has_still_energy = sample.has_still_energy;
  if (sample.has_still_energy) {
    view.still_energy = sample.still_energy;
    view.energy_ms = sample.sample_ms;
  }
  view.has_areas = sample.has_areas;
  if (sample.has_areas) {
    view.area_bits = sample.area_bits;
    view.area_ms = sample.sample_ms;
  } else {
    view.area_bits = 0;
  }
  view.has_area_ready = sample.has_area_ready;
  if (sample.has_area_ready) {
    view.area_ready = sample.area_ready;
    if (!sample.has_areas)
      view.area_ms = sample.sample_ms;
  } else {
    view.area_ready = 0;
  }
  view.has_enhanced = sample.has_enhanced;
  view.enhanced_presence = sample.has_enhanced ? sample.enhanced_presence : false;
  view.has_engineering_mode = sample.has_engineering_mode;
  view.engineering_active = sample.has_engineering_mode ? sample.engineering_active : false;
  view.gate_n = sample.gate_n;
  view.has_gate_move = sample.has_gate_move && sample.gate_n > 0 && sample.gate_n <= 16;
  view.has_gate_still = sample.has_gate_still && sample.gate_n > 0 && sample.gate_n <= 16;
  if (view.has_gate_move || view.has_gate_still) {
    view.gate_ms = sample.sample_ms;
    for (uint8_t i = 0; i < sample.gate_n && i < 16; i++) {
      view.gate_move[i] = sample.gate_move[i];
      view.gate_still[i] = sample.gate_still[i];
    }
  }
  if (sample.has_gate_threshold && sample.threshold_n > 0 && sample.threshold_n <= 16) {
    view.has_gate_threshold = true;
    view.threshold_n = sample.threshold_n;
    view.threshold_ms = sample.sample_ms;
    for (uint8_t i = 0; i < sample.threshold_n; i++) {
      view.gate_move_th[i] = sample.gate_move_th[i];
      view.gate_still_th[i] = sample.gate_still_th[i];
    }
  }
  view.has_presence = sample.has_presence;
  if (sample.has_presence) {
    view.presence = sample.presence;
    view.presence_ms = sample.sample_ms;
  }
  if (sample.has_distance) {
    view.has_distance = true;
    view.distance_cm = sample.distance_cm;
    view.distance_ms = sample.sample_ms;
  } else if (sample.has_presence) {
    // A same-frame sample that omits distance does not keep the previous
    // measurement. Absence and unknown distance are different presence values.
    view.has_distance = false;
  }
  if (sample.has_z) {
    view.has_z = true;
    view.local_z = sample.local_z_cm;
  }
  const int n = sample.target_count < kRadarTargetCap ? sample.target_count : kRadarTargetCap;
  for (int i = 0; i < n; i++) {
    const MwcpTarget &src = sample.targets[i];
    if (!src.xy && !src.range)
      continue;
    if (view.target_n >= kRadarTargetCap)
      break;
    RadarTarget &dst = view.targets[view.target_n++];
    dst = RadarTarget{};
    dst.slot = src.slot;
    dst.xy = src.xy;
    dst.local_x = src.local_x_cm;
    dst.local_y = src.local_y_cm;
    dst.has_room = src.has_room;
    dst.room_x = src.room_x_cm;
    dst.room_y = src.room_y_cm;
    dst.in_boundary = src.in_boundary;
    dst.has_speed = src.has_speed;
    dst.speed_cm_s = src.speed_cm_s;
    dst.range = src.range;
    dst.range_cm = src.range_cm;
  }
  if (view.target_n > 0)
    view.position_ms = sample.sample_ms;
  if (view.target_n > 0 && view.targets[0].xy) {
    view.has_xy = true;
    view.local_x = static_cast<int16_t>(view.targets[0].local_x);
    view.local_y = static_cast<int16_t>(view.targets[0].local_y);
    if (view.targets[0].has_room) {
      view.room_x = view.targets[0].room_x;
      view.room_y = view.targets[0].room_y;
    }
    view.in_boundary = view.targets[0].in_boundary;
  }
  if (view.target_n > 0 && view.targets[0].has_speed) {
    view.has_speed = true;
    view.speed_cm_s = view.targets[0].speed_cm_s;
  }
  if (view.target_n > 0 && view.targets[0].range) {
    view.has_distance = true;
    view.distance_cm = view.targets[0].range_cm;
    view.distance_ms = sample.sample_ms;
  }
}

struct WifiAp {
  char ssid[33];
  int8_t rssi;
  char auth[12];
  bool hidden;
};

struct StoragePort {
  bool (*load)(void *user, int slot, uint8_t *dst, size_t len);
  bool (*store)(void *user, int slot, const uint8_t *src, size_t len);
  void *user;
  bool (*sync)(void *user) = nullptr;
  bool (*readback)(void *user, int slot, uint8_t *dst, size_t len) = nullptr;
};

/// Outcome of a Wi-Fi scan start request.
enum class ScanStart : uint8_t {
  kStarted = 0,  ///< The dependency accepted the scan and owns the radio.
  kUnsupported,  ///< This build cannot attribute scan completions; never guess.
  kBusy,         ///< The radio is already scanning (ours, a roam, or a driver refusal).
  kRefused,      ///< Scanning is not allowed right now (WiFi disabled or not connected).
};

struct WifiPort {
  ScanStart (*start_scan)(void *user);
  int (*poll_scan)(void *user, WifiAp *out, int cap, bool *truncated);
  bool (*start_connect)(void *user, const char *ssid, const char *password, const char *auth);
  int (*poll_connect)(void *user, char *ip, size_t ip_cap, int *rssi);
  bool (*persist)(void *user, const char *ssid, const char *password);
  bool (*rollback)(void *user);
  void *user;
};

enum class RadarOpKind : uint8_t {
  kNone = 0,
  kEngMode = 1,
  kParamsRead = 2,
  kParamsSet = 3,
};

enum class RadarOpPoll : uint8_t {
  kIdle = 0,
  kRunning = 1,
  kSucceeded = 2,
  kFailed = 3,
};

static const uint32_t kRadarOpEngMode = 1u << 0;
static const uint32_t kRadarOpParamsRead = 1u << 1;
static const uint32_t kRadarOpParamsSet = 1u << 2;

struct RadarOpRequest {
  RadarOpKind kind = RadarOpKind::kNone;
  bool eng_enabled = false;
  bool has_min_gate = false;
  uint16_t min_gate = 0;
  bool has_max_gate = false;
  uint16_t max_gate = 0;
  bool has_max_moving_gate = false;
  uint16_t max_moving_gate = 0;
  bool has_max_still_gate = false;
  uint16_t max_still_gate = 0;
  bool has_unmanned_duration_s = false;
  uint32_t unmanned_duration_s = 0;
  bool has_out_polarity = false;
  uint8_t out_polarity = 0;
  uint16_t gate_move_mask = 0;
  uint32_t gate_move_val[16]{};
  uint16_t gate_still_mask = 0;
  uint32_t gate_still_val[16]{};
  bool has_base_min_gate = false;
  uint16_t base_min_gate = 0;
  bool has_base_max_gate = false;
  uint16_t base_max_gate = 0;
  bool has_base_max_moving_gate = false;
  uint16_t base_max_moving_gate = 0;
  bool has_base_max_still_gate = false;
  uint16_t base_max_still_gate = 0;
  bool has_base_unmanned_duration_s = false;
  uint32_t base_unmanned_duration_s = 0;
  bool has_base_out_polarity = false;
  uint8_t base_out_polarity = 0;
  uint16_t base_move_mask = 0;
  uint32_t base_move_val[16]{};
  uint16_t base_still_mask = 0;
  uint32_t base_still_val[16]{};
};

struct RadarPort {
  void *user = nullptr;
  uint32_t (*op_caps)(void *user) = nullptr;
  bool (*start_op)(void *user, const RadarOpRequest &req, uint32_t now_ms, char *err_code, size_t err_code_cap,
                   char *err_field, size_t err_field_cap, char *err_msg, size_t err_msg_cap) = nullptr;
  RadarOpPoll (*poll_op)(void *user, uint32_t now_ms, char *stage, size_t stage_cap, char *err_code,
                         size_t err_code_cap) = nullptr;
  void (*on_session_end)(void *user, uint32_t now_ms) = nullptr;
  void (*cancel_op)(void *user, uint32_t now_ms, const char *reason) = nullptr;
  uint32_t (*revision)(void *user) = nullptr;
  int (*format_status)(void *user, uint32_t now_ms, char *out, size_t cap) = nullptr;
  bool (*sync_thresholds)(void *user, RadarView *view) = nullptr;
};

struct Identity {
  const char *device_id;
  const char *configured_model;
  const char *dimension;
  const char *firmware_version;
  const char *git_sha;
  const char *release_channel;
  const char *build_profile;
  const char *cap_revision;
  int max_targets;
  // 0 keeps the historical 19-entry R60 catalog byte-for-byte.
  uint32_t features = 0;
  const char *chip_model = nullptr;
  const char *mac_address = nullptr;
  const char *wifi_band = nullptr;
};

// Range-only host settings. Distances are radial, never measured XY.
struct RangeConfig {
  float min = 0;
  float max = 0;  // 0 disables the upper gate, matching the model transforms.
  float split_cm = 150;
  float confirm_s = 0.4f;
  float clear_s = 2;
  float pass_speed_cm_s = 80;
};

struct LegacyInstall {
  float x;
  float y;
  float z;
  float yaw;
  float pitch;
  float roll;
  bool has_polygon;
  int polygon_n;
  int16_t polygon_xy[128];
  // Restored area globals. Null or empty means that slot had no area.
  // Parsed only when no durable host record exists; never written back here.
  const char *area_text[3]{};
  RangeConfig range{};
};

class Service {
 public:
  void begin(const Identity &id, const char *boot_id);
  void set_storage(const StoragePort &port);
  void set_wifi(const WifiPort &port);
  void set_radar(RadarView *radar);
  void note_observation();
  void load_storage();
  bool migrate_legacy(const LegacyInstall &legacy);
  // Durable host state wins. Otherwise migrate staged sources once.
  // False means the caller must not publish empty areas over old globals.
  bool adopt_boot_sources(const LegacyInstall *staged);
  bool handle(uint32_t now_ms, uint32_t session, uint32_t request, uint16_t code, const uint8_t *payload, size_t len,
              char *out, size_t cap, uint32_t *out_session);
  void poll(uint32_t now_ms);
  bool next_event(char *out, size_t cap, uint16_t *code);
  const char *boot_id() const { return boot_id_; }
  const char *revision() const { return revision_; }
  const char *storage_state() const { return storage_; }
  bool has_durable() const { return durable_; }
  bool configuration_ready() const { return !(id_.features & MWCP_CAP_RANGE_CONFIG) || range_loaded_; }
  int record_count() const;
  bool restart_pending() const { return restart_pending_; }
  void ack_restart() { restart_pending_ = false; }
  uint32_t session_id() const { return session_id_; }
  int write_tokens() const { return tokens_; }
  bool config_z(int *out) const;
  void export_boundary(int16_t *xy, int *n) const;
  bool export_boundary_text(char *out, size_t cap) const;
  // On success and on rejection, published receives the committed canonical text.
  bool commit_polygon_text(const char *text, uint32_t now_ms, char *published, size_t cap);
  void export_install(float *x, float *y, float *z, float *yaw, float *pitch, float *roll) const;
  bool apply_ha_number(const char *key, float value, uint32_t now_ms);
  bool export_number(const char *key, float *value) const;
  const RangeConfig &range_config() const { return range_; }
  bool apply_ha_changes(const char *changes, uint32_t now_ms);
  void set_publish_hook(void (*fn)(void *user), void *user) {
    publish_hook_ = fn;
    publish_user_ = user;
  }
  int area_count() const;
  bool has_commit(const char *op_id) const;
  bool area_slot(int index, int *slot, bool *enabled, int *points) const;
  bool area_point(int index, int point, int *x, int *y) const;
  uint64_t revision_u64() const;
  int reset_sends() const { return reset_sends_; }
  void push_log(const char *message);
  void push_log_at(const char *message, uint32_t sample_ms, const char *level);
  uint32_t logs_dropped() const { return logs_dropped_; }
  uint32_t unsent_events() const { return tx_overflow_; }
  void note_unsent_event() { tx_overflow_++; }
  bool export_area_text(uint8_t slot, char *out, size_t cap) const;
  uint32_t admitted_wire() const { return admitted_wire_; }
  int stream_hz(int index) const { return index >= 0 && index < 5 ? stream_rate_[index] : 0; }
  bool apply_area_text(uint8_t slot, const char *text, uint32_t now_ms);
  const char *area_name(int index) const;
  void set_radar_action(int (*reset_module)(void *user), void *user) {
    reset_module_ = reset_module;
    reset_user_ = user;
  }
  void set_radar_port(const RadarPort &port) {
    radar_port_ = port;
    have_radar_port_ = true;
  }
  void set_radar_firmware_version(const char *ver);
  const char *radar_firmware_version() const { return radar_firmware_version_[0] ? radar_firmware_version_ : nullptr; }
  const char *wifi_state() const { return wifi_state_; }
  const char *wifi_ssid() const { return wifi_ssid_; }
  /// True while a wifi.scan job owns the radio. The host component must not
  /// touch blocking esp_wifi getters in this window (G2 bench finding: the
  /// main loop stalled for the whole scan duration, freezing the TX pump).
  bool scan_pending() const { return scan_pending_; }
  /// Push the live Wi-Fi link truth (the host component calls this when it
  /// changes). WIFI_STATUS renders these fields; without it a YAML-connected
  /// device reported "disconnected" forever because only the provision flow
  /// ever updated them (G2 hardware finding F-8). Skipped while a provision
  /// job or a component scan owns the transitional state.
  void note_wifi_state(bool connected, const char *ssid, const char *ip, bool rssi_known, int rssi, int channel = 0);

 private:
  bool config_key_ok(const char *key) const;
  const char *catalog_item(uint16_t code, int index) const;
  int catalog_count(uint16_t code) const;
  struct Replay {
    bool used;
    uint32_t request_id;
    uint16_t code;
    uint8_t sha[32];
    uint16_t len;
    char body[2048];
  };
  struct Commit {
    bool used;
    char op_id[40];
    uint8_t sha[32];
    char revision[24];
  };
  struct Job {
    bool used;
    bool active;
    char id[16];
    char op_id[40];
    char action_id[32];
    uint8_t sha[32];
    char resource[12];
    char state[12];
    char stage[16];
    uint32_t started_ms;
    uint32_t finished_ms;
    bool has_finished;
    char error_code[32];
  };
  struct Point {
    int16_t x;
    int16_t y;
  };
  struct Area {
    bool used;
    uint8_t slot;
    bool enabled;
    char name[33];
    uint8_t n;
    Point points[12];
  };

  bool session_ok(uint32_t session, uint32_t now_ms);
  void expire_session();
  int find_replay(uint32_t request, uint16_t code, const uint8_t sha[32]) const;
  void store_replay(uint32_t request, uint16_t code, const uint8_t sha[32], const char *body);
  bool admit_job(uint32_t now_ms, const char *op_id, const uint8_t sha[32], const char *action, const char *resource,
                 bool confirm_required, const char *confirm, char *out, size_t cap, bool *created);
  void reclaim(uint32_t now_ms);
  bool resource_busy(const char *resource, char *active_id, size_t cap) const;
  int count_records() const;
  bool same_op(const char *op_id, const uint8_t sha[32], char *job_id, size_t cap, bool *reuse) const;
  void finish_job(Job *job, uint32_t now_ms, bool ok, const char *error);
  void restore_wifi_state_after_scan();
  void write_job(const Job &job, char *out, size_t cap) const;
  bool apply_changes(const uint8_t *payload, size_t len, char *err, size_t err_cap, const char **field,
                     const char **code, bool publish);
  bool persist_config();
  void fill_blob(void *blob) const;
  void read_blob(const void *blob);
  void bump_revision();
  bool emit_event(uint16_t code, const char *json);
  int format_status_body(uint32_t now_ms, char *out, size_t cap) const;
  void redact(char *text) const;

  Identity id_{};
  char boot_id_[33]{};
  uint32_t session_id_ = 0;
  uint32_t next_session_ = 0x1000;
  uint32_t touched_ms_ = 0;
  uint32_t seen_max_ = 0;
  char nonce_[33]{};
  bool session_live_ = false;
  bool sub_telemetry_ = false;
  bool sub_status_ = false;
  bool sub_config_ = false;
  bool sub_jobs_ = false;
  bool sub_logs_ = false;
  // Diagnostic log-pressure source state (only compiled with
  // MWCP_LOG_PRESSURE_HZ; see Service::poll in mwcp_service.cpp).
  uint32_t log_pressure_ms_ = 0;
  uint32_t log_pressure_seq_ = 0;
  int event_budget_ = 8000;
  uint32_t rpc_window_ms_ = 0;
  int rpc_count_ = 0;
  int tokens_ = kTokenCap;
  uint32_t token_ms_ = 0;
  Replay replay_[kReplay]{};
  int replay_next_ = 0;
  Commit commits_[kCommitRing]{};
  int commit_next_ = 0;
  Job jobs_[kJobCap]{};
  uint32_t next_job_ = 1;
  char revision_[24] = "1";
  char storage_[24] = "healthy";
  int32_t x_cm_ = 0;
  int32_t y_cm_ = 0;
  int32_t z_cm_ = 220;
  int16_t yaw_tenth_ = 0;
  int16_t pitch_half_ = 0;
  int16_t roll_half_ = 0;
  bool boundary_set_ = false;
  uint8_t boundary_n_ = 0;
  Point boundary_[64]{};
  Area areas_[3]{};
  RangeConfig range_{};
  bool range_loaded_ = false;
  StoragePort storage_port_{};
  bool have_storage_ = false;
  bool durable_ = false;
  WifiPort wifi_port_{};
  bool have_wifi_ = false;
  RadarView *radar_ = nullptr;
  char wifi_state_[16] = "disconnected";
  char wifi_ssid_[33]{};
  char wifi_ip_[40] = "null";
  int wifi_rssi_ = 0;
  bool wifi_rssi_known_ = false;
  int wifi_channel_ = 0;
  char wifi_error_[32] = "null";
  char saved_ssid_[33]{};
  char saved_pass_[65]{};
  bool have_saved_wifi_ = false;
  int scan_n_ = 0;
  bool scan_truncated_ = false;
  bool scan_prev_connected_ = false;
  WifiAp scan_[kScanCap]{};
  char scan_job_[16]{};
  bool logs_enabled_ = false;
  uint32_t debug_until_ms_ = 0;
  uint32_t logs_dropped_ = 0;
  uint32_t rx_frames_ = 0;
  uint32_t invalid_requests_ = 0;
  uint32_t telemetry_coalesced_ = 0;
  uint32_t tx_overflow_ = 0;
  bool restart_pending_ = false;
  char event_q_[8][kMaxEventJson]{};
  uint16_t event_code_[8]{};
  int event_n_ = 0;
  uint32_t last_source_seq_sent_ = 0;
  bool telemetry_held_ = false;
  int telem_gap_ms_ = 1000;
  uint32_t last_telem_ms_ = 0;
  int budget_left_ = 8000;
  uint32_t budget_window_ = 0;
  int (*reset_module_)(void *) = nullptr;
  void *reset_user_ = nullptr;
  int reset_sends_ = 0;
  uint32_t scan_deadline_ms_ = 0;
  uint32_t provision_deadline_ms_ = 0;
  char provision_ssid_[33]{};
  uint32_t logs_ring_drop_ = 0;
  void (*publish_hook_)(void *) = nullptr;
  void *publish_user_ = nullptr;
  int stream_rate_[5] = {0, 0, 0, 0, 0};
  bool stream_sent_[5] = {false, false, false, false, false};
  uint32_t stream_last_ms_[5] = {0, 0, 0, 0, 0};
  RadarPort radar_port_{};
  bool have_radar_port_ = false;
  uint32_t last_radar_op_rev_ = 0;
  char radar_job_[16]{};
  uint32_t radar_deadline_ms_ = 0;
  bool status_fw_dirty_ = false;
  char radar_firmware_version_[48]{};
  uint32_t clock_ms_ = 0;
  uint32_t event_wire_seq_ = 1;
  uint32_t admitted_wire_ = 0;
  uint32_t scan_generation_ = 0;
  bool scan_pending_ = false;
};

bool redact_secrets(const char *in, char *out, size_t cap);
bool commit_area_view(char *published, size_t published_cap, char *global_value, size_t global_cap, bool commit_ok,
                      const char *committed);
// False keeps the existing global. A non-durable host must not publish an empty
// area over a restored value. A durable host publishes its own text.
bool publish_area_source(char *published, size_t published_cap, char *global_value, size_t global_cap, bool durable,
                         const char *committed, const char *existing_global);

}  // namespace mwcp_host
#endif
