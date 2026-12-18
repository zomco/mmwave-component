#pragma once

#include "mwcp_radar.h"

#include "esphome/core/component.h"
#include "esphome/core/log.h"
#include "esphome/components/uart/uart.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "area_occupancy.h"
#include "ld2410b_transform.h"

#include <vector>
#include <array>
#include <cstdint>

namespace esphome {
namespace ld2410b {

// The longest frame the radar sends is the read-parameters ACK (protocol
// 2.2.4): 4 header + 2 length + 28 payload + 4 footer = 38 bytes. Engineering
// data frames are 45. 64 leaves room for both without a resize.
static constexpr uint8_t MAX_LINE_LENGTH = 64;
static constexpr uint8_t TOTAL_GATES = 9;

// Sentinel accepted by the gate-sensitivity command (protocol 2.2.7) meaning
// "every gate at once".
static constexpr uint16_t ALL_GATES = 0xFFFF;

class LD2410BComponent : public Component, public uart::UARTDevice, public esphome::mmwave_host::MwcpRadar {
 public:
  const char *mwcp_configured_model() const override { return "ld2410b"; }
  const char *mwcp_dimension() const override { return "1D"; }
  int mwcp_max_targets() const override { return 1; }
  uint32_t mwcp_features() const override {
    return mwcp_host::MWCP_CAP_INSTALL | mwcp_host::MWCP_CAP_RANGE_CONFIG | mwcp_host::MWCP_CAP_PRESENCE |
           mwcp_host::MWCP_CAP_DISTANCE | mwcp_host::MWCP_CAP_MOTION | mwcp_host::MWCP_CAP_RESET;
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
  int mwcp_reset_module() override {
    restart_module();
    return 0;
  }
  const char *mwcp_radar_firmware_version() const override {
    return radar_fw_version_[0] ? radar_fw_version_ : nullptr;
  }
  uint32_t mwcp_radar_firmware_revision() const override { return radar_fw_rev_; }
  uint32_t mwcp_radar_op_caps() const override { return mwcp_host::kRadarOpParamsRead | mwcp_host::kRadarOpParamsSet; }
  bool mwcp_radar_start_op(const mwcp_host::RadarOpRequest &req, uint32_t now_ms, char *err_code, size_t err_code_cap,
                           char *err_field, size_t err_field_cap, char *err_msg, size_t err_msg_cap) override;
  mwcp_host::RadarOpPoll mwcp_radar_poll_op(uint32_t now_ms, char *stage, size_t stage_cap, char *err_code,
                                            size_t err_code_cap) override;
  void mwcp_on_session_end(uint32_t now_ms) override;
  void mwcp_radar_cancel_op(uint32_t now_ms, const char *reason) override;
  uint32_t mwcp_radar_op_revision() const override { return op_rev_; }
  int mwcp_radar_format_status(uint32_t now_ms, char *out, size_t cap) const override;
  bool mwcp_radar_sync_thresholds(mwcp_host::RadarView *view) const override;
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
  void set_distance_min(float v) { cal_.distance_min = v; }
  void set_distance_max(float v) { cal_.distance_max = v; }
  /// 边界过滤是否门控 presence：true 时超出 distance_min/max 的目标不计入存在检测（默认 true）
  void set_boundary_gates_presence(bool v) { boundary_gates_presence_ = v; }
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

  // Seed value only. setup() asks the radar what its resolution actually is
  // (protocol 2.2.17) and the answer overwrites this, so a wrong seed corrects
  // itself a second after boot rather than mis-scaling max_distance forever.
  void set_distance_resolution(float v) { distance_resolution_ = v; }
  float get_distance_resolution() const { return distance_resolution_; }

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
  void set_out_pin_sensor(binary_sensor::BinarySensor *s) { out_pin_sensor_ = s; }

  void set_room_x_sensor(sensor::Sensor *s) { room_x_sensor_ = s; }
  void set_room_y_sensor(sensor::Sensor *s) { room_y_sensor_ = s; }
  void set_room_z_sensor(sensor::Sensor *s) { room_z_sensor_ = s; }
  void set_in_boundary_sensor(binary_sensor::BinarySensor *s) { in_boundary_sensor_ = s; }

  void set_gate_move_sensor(uint8_t gate, sensor::Sensor *s) { gate_move_sensors_[gate] = s; }
  void set_gate_still_sensor(uint8_t gate, sensor::Sensor *s) { gate_still_sensors_[gate] = s; }

  // ── Configuration read-back entities ──
  // These publish what the radar answered, not what was asked for, so a
  // rejected write is visible rather than silently assumed to have taken.
  void set_firmware_version_sensor(text_sensor::TextSensor *s) { firmware_version_sensor_ = s; }
  void set_gate_sensitivity_sensor(text_sensor::TextSensor *s) { gate_sensitivity_sensor_ = s; }
  void set_noise_floor_status_sensor(text_sensor::TextSensor *s) { noise_floor_status_sensor_ = s; }
  void set_max_moving_gate_sensor(sensor::Sensor *s) { max_moving_gate_sensor_ = s; }
  void set_max_still_gate_sensor(sensor::Sensor *s) { max_still_gate_sensor_ = s; }
  void set_unmanned_duration_sensor(sensor::Sensor *s) { unmanned_duration_sensor_ = s; }
  void set_distance_resolution_sensor(sensor::Sensor *s) { distance_resolution_sensor_ = s; }

  // ── Configuration commands (protocol 2.2) ──
  void factory_reset();
  void restart_module();
  void query_firmware_version();
  void query_parameters();
  void query_distance_resolution();
  void query_light_control();
  void query_noise_floor_status();

  /// 2.2.3 — max moving gate, max still gate and the unmanned duration travel
  /// in one command, so each setter re-sends all three from the cached values.
  void set_max_moving_gate(uint8_t gate);
  void set_max_still_gate(uint8_t gate);
  void set_unmanned_duration(uint16_t seconds);
  uint8_t get_max_moving_gate() const { return max_moving_gate_; }
  uint8_t get_max_still_gate() const { return max_still_gate_; }
  uint16_t get_unmanned_duration() const { return unmanned_duration_; }

  /// 2.2.7 — pass ALL_GATES to set every gate to the same pair.
  void set_gate_sensitivity(uint16_t gate, uint8_t move_sensitivity, uint8_t still_sensitivity);
  /// The value every gate shares, or NAN when they differ — a uniform control
  /// must not claim a single number for a radar configured per gate.
  float get_uniform_move_sensitivity() const;
  float get_uniform_still_sensitivity() const;

  /// 2.2.16 — takes effect only after the module restarts, which is why this
  /// does not touch distance_resolution_: the scale in use is still the old one.
  void request_distance_resolution(uint8_t index);

  /// 2.2.18 — mode, threshold and OUT level travel in one command, as above.
  void set_light_control_mode(uint8_t mode);
  void set_light_threshold(uint8_t threshold);
  void set_out_pin_level(uint8_t level);
  uint8_t get_light_control_mode() const { return light_control_mode_; }
  uint8_t get_light_threshold() const { return light_threshold_; }
  uint8_t get_out_pin_level() const { return out_pin_level_; }

  /// 2.2.20 — everyone must leave the detection area; the radar waits 10 s
  /// before it starts measuring the noise floor.
  void start_noise_floor_calibration(uint16_t seconds);

  void inject_mock_data(const std::string &data);

 protected:
  void readline_(int readch);
  void handle_periodic_data_();
  void handle_ack_data_();
  void write_command_frame_(uint8_t command, const uint8_t *command_value, uint8_t command_value_len);
  void enqueue_command_(uint8_t command, const uint8_t *command_value, uint8_t command_value_len);
  void service_command_queue_(uint32_t now);
  void send_max_gate_command_();
  void send_light_control_command_();
  void publish_gate_sensitivity_summary_();
  void publish_areas_();

  uint32_t mock_active_until_{0};
  uint8_t buffer_pos_{0};
  uint8_t buffer_data_[MAX_LINE_LENGTH];

  CalibrationParams cal_;

  mmwave_area::Occupancy areas_;
  binary_sensor::BinarySensor *area_occupied_[mmwave_area::Occupancy::kAreas]{};
  binary_sensor::BinarySensor *presence_sensor_ = nullptr;

  // UART 静默看门狗：记录最后一次收到串口字节的时刻。

  uint32_t last_rx_ms_{0};

  void check_uart_stale_(uint32_t now);

  sensor::Sensor *target_state_sensor_ = nullptr;

  sensor::Sensor *moving_distance_sensor_ = nullptr;
  sensor::Sensor *moving_energy_sensor_ = nullptr;
  sensor::Sensor *stationary_distance_sensor_ = nullptr;
  sensor::Sensor *stationary_energy_sensor_ = nullptr;
  sensor::Sensor *detection_distance_sensor_ = nullptr;
  sensor::Sensor *max_distance_sensor_ = nullptr;
  sensor::Sensor *light_sensor_ = nullptr;
  binary_sensor::BinarySensor *out_pin_sensor_ = nullptr;

  float distance_resolution_{0.75f};
  bool boundary_gates_presence_{true};

  sensor::Sensor *room_x_sensor_ = nullptr;
  sensor::Sensor *room_y_sensor_ = nullptr;
  sensor::Sensor *room_z_sensor_ = nullptr;
  binary_sensor::BinarySensor *in_boundary_sensor_ = nullptr;

  std::array<sensor::Sensor *, TOTAL_GATES> gate_move_sensors_{};
  std::array<sensor::Sensor *, TOTAL_GATES> gate_still_sensors_{};

  text_sensor::TextSensor *firmware_version_sensor_ = nullptr;
  text_sensor::TextSensor *gate_sensitivity_sensor_ = nullptr;
  text_sensor::TextSensor *noise_floor_status_sensor_ = nullptr;
  sensor::Sensor *max_moving_gate_sensor_ = nullptr;
  sensor::Sensor *max_still_gate_sensor_ = nullptr;
  sensor::Sensor *unmanned_duration_sensor_ = nullptr;
  sensor::Sensor *distance_resolution_sensor_ = nullptr;

  // Cached configuration, seeded by the queries setup() issues and refreshed by
  // every later read. A setter that only carries one of several fields in a
  // command needs the others from somewhere, and guessing a factory default
  // would quietly undo whatever the user had configured.
  uint8_t max_moving_gate_{TOTAL_GATES - 1};
  uint8_t max_still_gate_{TOTAL_GATES - 1};
  uint16_t unmanned_duration_{5};
  uint8_t light_control_mode_{0};
  uint8_t light_threshold_{0x80};
  uint8_t out_pin_level_{0};
  std::array<uint8_t, TOTAL_GATES> move_sensitivity_{};
  std::array<uint8_t, TOTAL_GATES> still_sensitivity_{};
  bool sensitivity_known_{false};
  uint32_t params_read_ms_{0};
  bool link_expired_sent_{false};

  struct PendingCommand {
    uint8_t command;
    std::vector<uint8_t> value;
  };
  enum class CommandPhase : uint8_t { IDLE, CONFIG_OPEN, COMMAND_SENT, CLOSING, CLEANUP };
  enum class OpKind : uint8_t { kNone = 0, kParamsRead, kParamsSet };
  enum class OpStage : uint8_t { kIdle = 0, kOpening, kPrereading, kWriting, kVerifying, kClosing };

  std::vector<PendingCommand> command_queue_;
  CommandPhase command_phase_{CommandPhase::IDLE};
  uint32_t command_next_ms_{0};
  uint32_t config_session_until_{0};
  uint8_t active_cmd_{0};
  bool cmd_ack_seen_{false};
  uint8_t cmd_ack_cmd_{0};
  bool cmd_ack_ok_{false};
  uint8_t cmd_tries_{0};

  OpKind op_kind_{OpKind::kNone};
  OpStage op_stage_{OpStage::kIdle};
  mwcp_host::RadarOpPoll op_result_{mwcp_host::RadarOpPoll::kIdle};
  mwcp_host::RadarOpRequest op_req_{};
  uint8_t expected_max_move_{8};
  uint8_t expected_max_still_{8};
  uint16_t expected_unmanned_{5};
  std::array<uint8_t, TOTAL_GATES> expected_move_th_{};
  std::array<uint8_t, TOTAL_GATES> expected_still_th_{};
  uint8_t baseline_max_move_{8};
  uint8_t baseline_max_still_{8};
  uint16_t baseline_unmanned_{5};
  std::array<uint8_t, TOTAL_GATES> baseline_move_th_{};
  std::array<uint8_t, TOTAL_GATES> baseline_still_th_{};
  bool op_writes_started_{false};
  uint8_t op_writes_acked_{0};
  bool op_write_ack_lost_{false};
  bool op_write_partial_{false};
  bool op_has_error_{false};
  char op_error_code_[32]{};
  uint32_t op_rev_{0};
  bool check_params_conflict_() const;
  bool readback_matches_baseline_() const;
  bool compare_params_readback_() const;
  void queue_params_set_writes_();
  void fail_op_(const char *code, uint32_t now);

  char radar_fw_version_[32]{};
  uint32_t radar_fw_rev_{0};
  uint8_t fw_query_attempts_{0};
  bool fw_retry_scheduled_{false};
  void set_radar_firmware_version_(const char *version);
};

}  // namespace ld2410b
}  // namespace esphome
