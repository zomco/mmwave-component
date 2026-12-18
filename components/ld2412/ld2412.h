#pragma once

#include "mwcp_radar.h"

#include "esphome/core/component.h"
#include "esphome/core/log.h"
#include "esphome/components/uart/uart.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "area_occupancy.h"
#include "ld2412_transform.h"
#include <vector>
#include <array>
#include <cstdint>
#include <cstddef>

namespace esphome {
namespace ld2412 {

static constexpr uint8_t MAX_LINE_LENGTH = 64;
static constexpr uint8_t TOTAL_GATES = 14;

class ld2412Component : public Component, public uart::UARTDevice, public esphome::mmwave_host::MwcpRadar {
 public:
  const char *mwcp_configured_model() const override { return "ld2412"; }
  const char *mwcp_dimension() const override { return "1D"; }
  int mwcp_max_targets() const override { return 1; }
  uint32_t mwcp_features() const override {
    return mwcp_host::MWCP_CAP_INSTALL | mwcp_host::MWCP_CAP_RANGE_CONFIG | mwcp_host::MWCP_CAP_PRESENCE |
           mwcp_host::MWCP_CAP_DISTANCE | mwcp_host::MWCP_CAP_MOTION;
  }
  void mwcp_set_observer(mwcp_host::MwcpObserver fn, void *user) override {
    mwcp_observer_ = fn;
    mwcp_user_ = user;
  }
  void mwcp_set_applying(bool applying) override { mwcp_applying_ = applying; }
  void mwcp_apply_install(float x, float y, float z, float yaw, float pitch, float roll) override {
    set_radar_x(x);
    set_radar_y(y);
    set_radar_z(z);
    set_yaw(yaw);
    set_pitch(pitch);
    set_roll(roll);
  }
  void mwcp_apply_range(const mwcp_host::RangeConfig &range) override {
    set_distance_min(range.min);
    set_distance_max(range.max);
    set_area_split(range.split_cm);
    set_area_confirm_ms(static_cast<uint32_t>(range.confirm_s * 1000.f + 0.5f));
    set_area_clear_ms(static_cast<uint32_t>(range.clear_s * 1000.f + 0.5f));
    set_area_pass_speed(range.pass_speed_cm_s);
  }
  const char *mwcp_radar_firmware_version() const override {
    return this->radar_fw_version_[0] != '\0' ? this->radar_fw_version_ : nullptr;
  }
  uint32_t mwcp_radar_firmware_revision() const override { return this->radar_fw_rev_; }
  uint32_t mwcp_radar_op_caps() const override {
    return mwcp_host::kRadarOpEngMode | mwcp_host::kRadarOpParamsRead | mwcp_host::kRadarOpParamsSet;
  }
  bool mwcp_radar_start_op(const mwcp_host::RadarOpRequest &req, uint32_t now_ms, char *err_code, size_t err_code_cap,
                           char *err_field, size_t err_field_cap, char *err_msg, size_t err_msg_cap) override;
  mwcp_host::RadarOpPoll mwcp_radar_poll_op(uint32_t now_ms, char *stage, size_t stage_cap, char *err_code,
                                            size_t err_code_cap) override;
  void mwcp_on_session_end(uint32_t now_ms) override;
  void mwcp_radar_cancel_op(uint32_t now_ms, const char *reason) override;
  uint32_t mwcp_radar_op_revision() const override { return this->op_rev_; }
  int mwcp_radar_format_status(uint32_t now_ms, char *out, size_t cap) const override;
  bool mwcp_radar_sync_thresholds(mwcp_host::RadarView *view) const override;
  bool mwcp_export_legacy(mwcp_host::LegacyInstall *out) override {
    if (!out)
      return false;
    out->x = cal_.radar_x;
    out->y = cal_.radar_y;
    out->z = cal_.radar_z;
    out->yaw = cal_.yaw;
    out->pitch = cal_.pitch;
    out->roll = cal_.roll;
    out->has_polygon = false;
    out->polygon_n = 0;
    out->range.min = cal_.distance_min;
    out->range.max = cal_.distance_max;
    return true;
  }
  void emit_mwcp_(const mwcp_host::MwcpSample &sample) {
    if (mwcp_observer_ != nullptr && !mwcp_applying_)
      mwcp_observer_(sample, mwcp_user_);
  }
  mwcp_host::MwcpObserver mwcp_observer_{nullptr};
  void *mwcp_user_{nullptr};
  bool mwcp_applying_{false};
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  // ── Calibration setters ──
  void set_radar_x(float v) { cal_.radar_x = v; }
  void set_radar_y(float v) { cal_.radar_y = v; }
  void set_radar_z(float v) { cal_.radar_z = v; }
  void set_yaw(float v) { cal_.yaw = v; }
  void set_pitch(float v) { cal_.pitch = v; }
  void set_roll(float v) { cal_.roll = v; }
  /// 边界过滤是否门控 presence：true 时界外目标不计入存在检测（默认 true）
  void set_boundary_gates_presence(bool v) { boundary_gates_presence_ = v; }
  void set_distance_min(float v) { cal_.distance_min = v; }
  void set_distance_max(float v) { cal_.distance_max = v; }
  void set_area_split(float cm) { areas_.set_split(cm); }
  void set_area_hysteresis(float cm) { areas_.set_hysteresis(cm); }
  void set_area_still_speed(float cm_s) { areas_.set_still_speed(cm_s); }
  void set_area_confirm_ms(uint32_t ms) { areas_.set_confirm_ms(ms); }
  void set_area_clear_ms(uint32_t ms) { areas_.set_clear_ms(ms); }
  void set_area_pass_speed(float cm_s) { areas_.set_pass_speed(cm_s); }
  void set_area_occupied_sensor(uint8_t i, binary_sensor::BinarySensor *s) {
    if (i < mmwave_area::Occupancy::kAreas)
      area_occupied_[i] = s;
  }
  void set_distance_resolution(float v) { distance_resolution_ = v; }
  /// Engineering mode needs a config session that silences reporting while it
  /// runs, and a session that fails part-way can leave the module silent. The
  /// core path (presence and distance) needs no command at all, so the session
  /// only runs when this is enabled.
  void set_engineering_mode(bool v) { engineering_mode_ = v; }

  // ── Sensor setters ──
  void set_presence_sensor(binary_sensor::BinarySensor *s) { presence_sensor_ = s; }
  void set_target_state_sensor(sensor::Sensor *s) { target_state_sensor_ = s; }

  void set_moving_distance_sensor(sensor::Sensor *s) { moving_distance_sensor_ = s; }
  void set_moving_energy_sensor(sensor::Sensor *s) { moving_energy_sensor_ = s; }
  void set_stationary_distance_sensor(sensor::Sensor *s) { stationary_distance_sensor_ = s; }
  void set_stationary_energy_sensor(sensor::Sensor *s) { stationary_energy_sensor_ = s; }
  void set_detection_distance_sensor(sensor::Sensor *s) { detection_distance_sensor_ = s; }
  void set_max_distance_sensor(sensor::Sensor *s) { max_distance_sensor_ = s; }
  void set_light_sensor(sensor::Sensor *s) { light_sensor_ = s; }

  void set_room_x_sensor(sensor::Sensor *s) { room_x_sensor_ = s; }
  void set_room_y_sensor(sensor::Sensor *s) { room_y_sensor_ = s; }
  void set_room_z_sensor(sensor::Sensor *s) { room_z_sensor_ = s; }
  void set_in_boundary_sensor(binary_sensor::BinarySensor *s) { in_boundary_sensor_ = s; }

  void set_gate_move_sensor(uint8_t gate, sensor::Sensor *s) { gate_move_sensors_[gate] = s; }
  void set_gate_still_sensor(uint8_t gate, sensor::Sensor *s) { gate_still_sensors_[gate] = s; }

  void inject_mock_data(const std::string &data);

 protected:
  void readline_(int readch);
  void consume_frames_();
  void handle_periodic_data_(size_t frame_len);
  bool handle_ack_data_(size_t frame_len);
  void send_command_(uint8_t command_str, const uint8_t *command_value, uint8_t command_value_len);
  void service_boot_(uint32_t now);
  void publish_areas_();

  uint32_t mock_active_until_{0};
  uint8_t buffer_pos_{0};
  uint8_t buffer_data_[MAX_LINE_LENGTH];
  bool boundary_gates_presence_{true};

  CalibrationParams cal_;

  mmwave_area::Occupancy areas_;
  binary_sensor::BinarySensor *area_occupied_[mmwave_area::Occupancy::kAreas]{};
  binary_sensor::BinarySensor *presence_sensor_ = nullptr;

  // UART 静默看门狗：记录最后一次收到串口字节的时刻。它只说明物理链路上有
  // 字节，不说明雷达给出过有效测量。

  uint32_t last_rx_ms_{0};
  // 最后一次通过结构校验的数据帧。过期判断只看它：无效帧既不刷新新鲜度，
  // 也不伪造无人。
  uint32_t last_valid_ms_{0};
  bool link_expired_sent_{false};

  // Boot command session. Protocol 2.4.1: enable config, wait for ACK, then
  // the engineering command, wait for ACK, then end config with no value.
  // The session only starts once the module is reporting (or after a bounded
  // wait), and a failed session still sends end-config so the module is never
  // left in config mode, where it reports nothing.
  enum class BootPhase : uint8_t {
    kIdle,
    kWaitReady,
    kWaitEnable,
    kWaitFirmware,
    kWaitEngineering,
    kWaitEnd,
    kWaitCleanup,
    kDone,
    kFailed
  };
  BootPhase boot_phase_{BootPhase::kIdle};
  uint32_t boot_started_ms_{0};
  uint32_t boot_deadline_ms_{0};
  uint8_t boot_tries_{0};
  bool boot_ack_seen_{false};
  uint8_t boot_ack_cmd_{0};
  bool boot_ack_ok_{false};
  bool data_frame_seen_{false};
  bool engineering_mode_{false};
  char radar_fw_version_[32]{};
  uint32_t radar_fw_rev_{0};
  void set_radar_firmware_version_(const char *version);
  // Bounded recovery for a module that stopped reporting: a module left in
  // config mode reports nothing, and end-config is the documented way out.
  bool recovery_sent_{false};
  uint32_t recovery_started_ms_{0};
  uint32_t boot_ms_{0};
  uint8_t recovery_tries_{0};
  void start_cleanup_(uint32_t now);
  void service_recovery_(uint32_t now);
  void service_op_(uint32_t now);
  bool is_config_session_active_() const;
  void start_op_cleanup_(uint32_t now, const char *err_code);
  void send_next_op_step_(uint32_t now);
  bool compare_params_readback_() const;
  bool check_params_conflict_() const;
  bool readback_matches_baseline_() const;
  void launch_session_close_eng_(uint32_t now);

  void check_uart_stale_(uint32_t now);

  enum class EngState : uint8_t {
    kOff = 0,
    kEnabling = 1,
    kOn = 2,
    kDisabling = 3,
    kFailed = 4,
    kReverted = 5,
    kStale = 6,
  };
  enum class OpKind : uint8_t {
    kNone = 0,
    kEngMode = 1,
    kParamsRead = 2,
    kParamsSet = 3,
    kSessionCloseEng = 4,
  };
  enum class OpStep : uint8_t {
    kIdle = 0,
    kWaitEnable,
    kPrereadBasic,
    kPrereadMove,
    kPrereadStill,
    kWriteBasic,
    kWriteMove,
    kWriteStill,
    kSetEng,
    kReadBasic,
    kReadMove,
    kReadStill,
    kWaitEnd,
    kWaitVerifyData,
    kWaitCleanup,
  };

  struct RadarParams {
    uint8_t min_gate = 1;
    uint8_t max_gate = 13;
    uint16_t unmanned_duration_s = 5;
    uint8_t out_polarity = 0;
    std::array<uint8_t, TOTAL_GATES> move_sens{};
    std::array<uint8_t, TOTAL_GATES> still_sens{};
  };

  EngState eng_state_{EngState::kOff};
  bool eng_target_enabled_{false};
  char eng_last_error_[32]{};
  uint32_t eng_updated_ms_{0};

  bool params_loaded_{false};
  bool params_reading_{false};
  bool params_writing_{false};
  bool params_verifying_{false};
  bool params_has_error_{false};
  char params_last_error_[32]{};
  uint32_t params_read_ms_{0};
  RadarParams params_{};

  OpKind op_kind_{OpKind::kNone};
  OpStep op_step_{OpStep::kIdle};
  mwcp_host::RadarOpPoll op_result_{mwcp_host::RadarOpPoll::kIdle};
  mwcp_host::RadarOpRequest op_req_{};
  RadarParams expected_params_{};
  RadarParams baseline_params_{};
  RadarParams scratch_params_{};
  bool eng_may_be_active_{false};
  bool pending_session_close_eng_{false};
  bool op_writes_started_{false};
  uint8_t op_writes_acked_{0};
  bool op_write_ack_lost_{false};
  bool op_write_partial_{false};
  uint32_t op_deadline_ms_{0};
  uint8_t op_tries_{0};
  bool op_ack_seen_{false};
  uint8_t op_ack_cmd_{0};
  bool op_ack_ok_{false};
  bool op_has_data_{false};
  bool op_last_data_eng_{false};
  char op_error_code_[32]{};
  uint32_t op_rev_{0};

  sensor::Sensor *target_state_sensor_ = nullptr;

  sensor::Sensor *moving_distance_sensor_ = nullptr;
  sensor::Sensor *moving_energy_sensor_ = nullptr;
  sensor::Sensor *stationary_distance_sensor_ = nullptr;
  sensor::Sensor *stationary_energy_sensor_ = nullptr;
  sensor::Sensor *detection_distance_sensor_ = nullptr;
  sensor::Sensor *max_distance_sensor_ = nullptr;
  sensor::Sensor *light_sensor_ = nullptr;

  float distance_resolution_{0.75f};

  sensor::Sensor *room_x_sensor_ = nullptr;
  sensor::Sensor *room_y_sensor_ = nullptr;
  sensor::Sensor *room_z_sensor_ = nullptr;
  binary_sensor::BinarySensor *in_boundary_sensor_ = nullptr;

  std::array<sensor::Sensor *, TOTAL_GATES> gate_move_sensors_{};
  std::array<sensor::Sensor *, TOTAL_GATES> gate_still_sensors_{};
};

}  // namespace ld2412
}  // namespace esphome
