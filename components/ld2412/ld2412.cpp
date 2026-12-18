#include "ld2412.h"

#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

namespace esphome {
namespace ld2412 {

static const char *const TAG = "ld2412";

// UART 静默超时（ms）。超过该时长没有收到任何字节，则认为雷达已离线，
// 主动把 presence 等状态推回 false，避免永久锁定在 on。
static const uint32_t UART_STALE_TIMEOUT_MS = 1000;

// Commands
static constexpr uint8_t CMD_WRITE_BASIC = 0x02;
static constexpr uint8_t CMD_WRITE_MOVE_SENS = 0x03;
static constexpr uint8_t CMD_WRITE_STILL_SENS = 0x04;
static constexpr uint8_t CMD_READ_BASIC = 0x12;
static constexpr uint8_t CMD_READ_MOVE_SENS = 0x13;
static constexpr uint8_t CMD_READ_STILL_SENS = 0x14;
static constexpr uint8_t CMD_ENABLE_CONF = 0xFF;
static constexpr uint8_t CMD_DISABLE_CONF = 0xFE;
static constexpr uint8_t CMD_ENABLE_ENG = 0x62;
static constexpr uint8_t CMD_DISABLE_ENG = 0x63;
static constexpr uint8_t CMD_QUERY_FIRMWARE = 0xA0;  // Protocol 2.2.15

// Boot session timing. The module answers commands only once it is reporting,
// so the first command waits for a data frame or BOOT_READY_TIMEOUT_MS.
static constexpr uint32_t BOOT_READY_TIMEOUT_MS = 5000;
static constexpr uint32_t BOOT_ACK_TIMEOUT_MS = 500;
static constexpr uint8_t BOOT_MAX_TRIES = 3;

// Recovery for a silent link. A module left in config mode reports nothing and
// only end-config brings it back, so a long silence sends that command a few
// times and then stops.
static constexpr uint32_t RECOVERY_SILENCE_MS = 5000;
static constexpr uint32_t RECOVERY_RETRY_MS = 5000;
static constexpr uint8_t RECOVERY_MAX_TRIES = 3;

// Header & Footer size
static constexpr uint8_t HEADER_FOOTER_SIZE = 4;
static constexpr uint8_t CMD_FRAME_HEADER[HEADER_FOOTER_SIZE] = {0xFD, 0xFC, 0xFB, 0xFA};
static constexpr uint8_t CMD_FRAME_FOOTER[HEADER_FOOTER_SIZE] = {0x04, 0x03, 0x02, 0x01};
static constexpr uint8_t DATA_FRAME_HEADER[HEADER_FOOTER_SIZE] = {0xF4, 0xF3, 0xF2, 0xF1};
static constexpr uint8_t DATA_FRAME_FOOTER[HEADER_FOOTER_SIZE] = {0xF8, 0xF7, 0xF6, 0xF5};

// Protocol table 12: the two data types a frame may carry.
static constexpr uint8_t DATA_TYPE_ENGINEERING = 0x01;
static constexpr uint8_t DATA_TYPE_BASIC = 0x02;

// Protocol tables 11 and 13: the inner block of a basic frame is the data type,
// the 0xAA head, the seven target bytes of table 13, the 0x55 tail and one
// reserved byte. Table 15 appends the two maximum-gate bytes, 14 + 14 gate
// energies, the light value and one more reserved byte. A frame whose inner
// block is any other length does not carry a complete measurement.
static constexpr size_t BASIC_INNER_LEN = 11;
static constexpr size_t ENGINEERING_INNER_LEN = 43;
static constexpr size_t FRAME_OVERHEAD = HEADER_FOOTER_SIZE + 2 + HEADER_FOOTER_SIZE;

static inline bool validate_header_footer(const uint8_t *header_footer, const uint8_t *buffer) {
  return std::memcmp(header_footer, buffer, HEADER_FOOTER_SIZE) == 0;
}

void ld2412Component::set_radar_firmware_version_(const char *version) {
  const char *next = version != nullptr ? version : "";
  if (std::strcmp(this->radar_fw_version_, next) == 0)
    return;
  std::snprintf(this->radar_fw_version_, sizeof(this->radar_fw_version_), "%s", next);
  this->radar_fw_rev_++;
}

void ld2412Component::setup() {
  ESP_LOGCONFIG(TAG, "Setting up ld2412 Component...");
  this->boot_ms_ = millis();
  this->set_radar_firmware_version_("");
  // Wait for first data frame before sending enable-config, then query
  // firmware version (2.2.15) and exit config mode so telemetry resumes.
  this->boot_phase_ = BootPhase::kIdle;
  this->eng_state_ = this->engineering_mode_ ? EngState::kOn : EngState::kOff;
  this->eng_target_enabled_ = this->engineering_mode_;
  this->op_step_ = OpStep::kIdle;
  this->op_result_ = mwcp_host::RadarOpPoll::kIdle;
}

void ld2412Component::dump_config() {
  ESP_LOGCONFIG(TAG, "ld2412:");
  LOG_BINARY_SENSOR("  ", "Presence", this->presence_sensor_);
  LOG_SENSOR("  ", "Target State", this->target_state_sensor_);
  LOG_SENSOR("  ", "Moving Distance", this->moving_distance_sensor_);
  LOG_SENSOR("  ", "Moving Energy", this->moving_energy_sensor_);
  LOG_SENSOR("  ", "Stationary Distance", this->stationary_distance_sensor_);
  LOG_SENSOR("  ", "Stationary Energy", this->stationary_energy_sensor_);
  LOG_SENSOR("  ", "Light Sensor", this->light_sensor_);

  for (size_t i = 0; i < TOTAL_GATES; i++) {
    if (this->gate_move_sensors_[i] != nullptr) {
      LOG_SENSOR("  ", "Gate Move Energy", this->gate_move_sensors_[i]);
    }
    if (this->gate_still_sensors_[i] != nullptr) {
      LOG_SENSOR("  ", "Gate Still Energy", this->gate_still_sensors_[i]);
    }
  }

  ESP_LOGCONFIG(TAG, "  Calibration:");
  ESP_LOGCONFIG(TAG, "    Radar X: %.1f cm", cal_.radar_x);
  ESP_LOGCONFIG(TAG, "    Radar Y: %.1f cm", cal_.radar_y);
  ESP_LOGCONFIG(TAG, "    Radar Z: %.1f cm", cal_.radar_z);
  ESP_LOGCONFIG(TAG, "    Yaw: %.1f°", cal_.yaw);
  ESP_LOGCONFIG(TAG, "    Pitch: %.1f°", cal_.pitch);
  ESP_LOGCONFIG(TAG, "    Roll: %.1f°", cal_.roll);
  ESP_LOGCONFIG(TAG, "    Distance Min: %.1f cm", cal_.distance_min);
  ESP_LOGCONFIG(TAG, "    Distance Max: %.1f cm", cal_.distance_max);
  ESP_LOGCONFIG(TAG, "    Engineering mode: %s", this->engineering_mode_ ? "enabled" : "disabled (no config session)");
}

void ld2412Component::loop() {
  const uint32_t now = millis();
  this->service_boot_(now);
  this->service_op_(now);

  if (this->mock_active_until_ > 0 && now < this->mock_active_until_) {
    while (this->available())
      this->read();
    return;
  }

  size_t avail = this->available();
  if (avail > 0)
    this->last_rx_ms_ = now;
  uint8_t buf[MAX_LINE_LENGTH];
  while (avail > 0) {
    size_t to_read = std::min(avail, sizeof(buf));
    if (!this->read_array(buf, to_read)) {
      break;
    }
    avail -= to_read;
    for (size_t i = 0; i < to_read; i++) {
      this->readline_(buf[i]);
    }
  }

  this->check_uart_stale_(now);
  this->service_recovery_(now);
}

bool ld2412Component::is_config_session_active_() const {
  const bool boot_cfg = this->boot_phase_ == BootPhase::kWaitFirmware ||
                        this->boot_phase_ == BootPhase::kWaitEngineering || this->boot_phase_ == BootPhase::kWaitEnd ||
                        this->boot_phase_ == BootPhase::kWaitCleanup;
  const bool op_cfg = this->op_step_ != OpStep::kIdle && this->op_step_ != OpStep::kWaitEnable &&
                      this->op_step_ != OpStep::kWaitVerifyData;
  return boot_cfg || op_cfg;
}

void ld2412Component::service_recovery_(uint32_t now) {
  // A session owns the module while it runs, unless we are still passively waiting
  // for a default build's first frame (where recovery may unstick a radar left in config mode).
  if (this->boot_phase_ != BootPhase::kDone && this->boot_phase_ != BootPhase::kFailed &&
      !(this->boot_phase_ == BootPhase::kWaitReady && !this->engineering_mode_))
    return;
  if (this->op_step_ != OpStep::kIdle)
    return;
  // A module that never reported since boot is silent since our own boot; a
  // module that reported once is silent since its last byte.
  const uint32_t since = this->last_rx_ms_ != 0 ? this->last_rx_ms_ : this->boot_ms_;
  const int32_t silent = static_cast<int32_t>(now - since);
  if (silent < static_cast<int32_t>(RECOVERY_SILENCE_MS)) {
    this->recovery_tries_ = 0;
    this->recovery_sent_ = false;
    return;
  }
  if (this->recovery_tries_ >= RECOVERY_MAX_TRIES)
    return;
  if (this->recovery_sent_ &&
      static_cast<int32_t>(now - this->recovery_started_ms_) < static_cast<int32_t>(RECOVERY_RETRY_MS))
    return;
  this->recovery_sent_ = true;
  this->recovery_started_ms_ = now;
  this->recovery_tries_++;
  ESP_LOGW(TAG, "LD2412 link silent for %d ms; sending end-config to leave config mode (try %u)", silent,
           static_cast<unsigned>(this->recovery_tries_));
  // Protocol 2.2.2: end-config has no command value.
  this->send_command_(CMD_DISABLE_CONF, nullptr, 0);
}

void ld2412Component::check_uart_stale_(uint32_t now) {
  (void) now;
  // Config mode mutes periodic telemetry until end-config ACK arrives.
  if (this->is_config_session_active_())
    return;
  if (this->last_valid_ms_ == 0)
    return;
  const int32_t elapsed = static_cast<int32_t>(millis() - this->last_valid_ms_);
  if (elapsed <= static_cast<int32_t>(UART_STALE_TIMEOUT_MS)) {
    this->link_expired_sent_ = false;
    return;
  }

  if (this->op_step_ == OpStep::kWaitVerifyData) {
    this->op_step_ = OpStep::kIdle;
    this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
    std::snprintf(this->op_error_code_, sizeof(this->op_error_code_), "LINK_STALE");
    if (this->op_kind_ == OpKind::kEngMode || this->op_kind_ == OpKind::kSessionCloseEng) {
      this->eng_state_ = EngState::kStale;
      std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "LINK_STALE");
      this->eng_updated_ms_ = millis();
    }
    this->op_kind_ = OpKind::kNone;
    this->op_rev_++;
  } else if (this->eng_state_ == EngState::kOn || this->eng_state_ == EngState::kEnabling ||
             this->eng_state_ == EngState::kDisabling) {
    this->eng_state_ = EngState::kStale;
    std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "LINK_STALE");
    this->eng_updated_ms_ = millis();
    this->op_rev_++;
  }

  if (this->link_expired_sent_)
    return;
  this->link_expired_sent_ = true;
  ESP_LOGW(TAG, "LD2412 UART silent for %d ms; link expired, presence and distance are unknown",
           static_cast<int>(elapsed));
  // Numeric entities become unknown so no consumer keeps drawing an expired
  // measurement. Binary entities keep their last value: they cannot express
  // unknown, and clearing them would publish an absence that was never
  // measured.
  const float unknown = std::numeric_limits<float>::quiet_NaN();
  if (this->detection_distance_sensor_ != nullptr)
    this->detection_distance_sensor_->publish_state(unknown);
  if (this->moving_distance_sensor_ != nullptr)
    this->moving_distance_sensor_->publish_state(unknown);
  if (this->stationary_distance_sensor_ != nullptr)
    this->stationary_distance_sensor_->publish_state(unknown);
  if (this->moving_energy_sensor_ != nullptr)
    this->moving_energy_sensor_->publish_state(unknown);
  if (this->stationary_energy_sensor_ != nullptr)
    this->stationary_energy_sensor_->publish_state(unknown);
  if (this->room_x_sensor_ != nullptr)
    this->room_x_sensor_->publish_state(unknown);
  if (this->room_y_sensor_ != nullptr)
    this->room_y_sensor_->publish_state(unknown);
  if (this->room_z_sensor_ != nullptr)
    this->room_z_sensor_->publish_state(unknown);
  // Do not publish presence false. That is a measured absence, and this
  // timeout only means the UART stopped.
  mwcp_host::MwcpSample sample;
  sample.sample_ms = millis();
  sample.link_expired = true;
  this->emit_mwcp_(sample);
}

void ld2412Component::readline_(int readch) {
  if (readch < 0)
    return;
  this->last_rx_ms_ = millis();
  if (this->buffer_pos_ >= MAX_LINE_LENGTH - 1) {
    this->buffer_pos_ = 0;
  }
  this->buffer_data_[this->buffer_pos_++] = static_cast<uint8_t>(readch);
  this->consume_frames_();
}

void ld2412Component::consume_frames_() {
  while (this->buffer_pos_ >= HEADER_FOOTER_SIZE) {
    size_t start = 0;
    bool data = false;
    bool command = false;
    for (; start + HEADER_FOOTER_SIZE <= this->buffer_pos_; start++) {
      if (validate_header_footer(DATA_FRAME_HEADER, this->buffer_data_ + start)) {
        data = true;
        break;
      }
      if (validate_header_footer(CMD_FRAME_HEADER, this->buffer_data_ + start)) {
        command = true;
        break;
      }
    }
    if (!data && !command) {
      if (this->buffer_pos_ > 3) {
        std::memmove(this->buffer_data_, this->buffer_data_ + this->buffer_pos_ - 3, 3);
        this->buffer_pos_ = 3;
      }
      return;
    }
    if (start > 0) {
      std::memmove(this->buffer_data_, this->buffer_data_ + start, this->buffer_pos_ - start);
      this->buffer_pos_ = static_cast<uint8_t>(this->buffer_pos_ - start);
    }
    if (this->buffer_pos_ < 6)
      return;
    const uint16_t inner =
        static_cast<uint16_t>(this->buffer_data_[4]) | (static_cast<uint16_t>(this->buffer_data_[5]) << 8);
    const size_t total = static_cast<size_t>(6 + inner + HEADER_FOOTER_SIZE);
    if (inner < 4 || total > MAX_LINE_LENGTH - 1) {
      std::memmove(this->buffer_data_, this->buffer_data_ + 1, this->buffer_pos_ - 1);
      this->buffer_pos_--;
      continue;
    }
    if (this->buffer_pos_ < total)
      return;
    const uint8_t *footer = data ? DATA_FRAME_FOOTER : CMD_FRAME_FOOTER;
    if (std::memcmp(this->buffer_data_ + total - HEADER_FOOTER_SIZE, footer, HEADER_FOOTER_SIZE) != 0) {
      std::memmove(this->buffer_data_, this->buffer_data_ + 1, this->buffer_pos_ - 1);
      this->buffer_pos_--;
      continue;
    }
    if (data)
      this->handle_periodic_data_(total);
    else
      this->handle_ack_data_(total);
    std::memmove(this->buffer_data_, this->buffer_data_ + total, this->buffer_pos_ - total);
    this->buffer_pos_ = static_cast<uint8_t>(this->buffer_pos_ - total);
  }
}

void ld2412Component::send_command_(uint8_t command_str, const uint8_t *command_value, uint8_t command_value_len) {
  this->write_array(CMD_FRAME_HEADER, sizeof(CMD_FRAME_HEADER));
  uint8_t len = 2;
  if (command_value != nullptr)
    len = static_cast<uint8_t>(len + command_value_len);
  uint8_t len_cmd[] = {len, 0x00, command_str, 0x00};
  this->write_array(len_cmd, sizeof(len_cmd));
  if (command_value != nullptr)
    this->write_array(command_value, command_value_len);
  this->write_array(CMD_FRAME_FOOTER, sizeof(CMD_FRAME_FOOTER));
  this->boot_ack_seen_ = false;
  this->op_ack_seen_ = false;
}

void ld2412Component::start_cleanup_(uint32_t now) {
  // Protocol 2.2.2: end-config has no command value. A session that failed
  // part-way still has to leave config mode, otherwise the module stops
  // reporting data entirely.
  this->send_command_(CMD_DISABLE_CONF, nullptr, 0);
  this->boot_phase_ = BootPhase::kWaitCleanup;
  this->boot_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
  this->boot_tries_ = 0;
}

void ld2412Component::service_boot_(uint32_t now) {
  if (this->boot_phase_ == BootPhase::kDone || this->boot_phase_ == BootPhase::kFailed)
    return;
  const uint8_t enable_value[2] = {0x01, 0x00};

  if (this->boot_phase_ == BootPhase::kIdle) {
    this->boot_started_ms_ = now;
    this->boot_phase_ = BootPhase::kWaitReady;
    return;
  }

  if (this->boot_phase_ == BootPhase::kWaitReady) {
    // The module answers commands only once it is reporting. On COM27 a
    // command sent before the first data frame left the module in config
    // mode with no data at all, so the session waits for a data frame or a
    // bounded timeout.
    if (!this->data_frame_seen_ && (!this->engineering_mode_ || (now - this->boot_started_ms_) < BOOT_READY_TIMEOUT_MS))
      return;
    this->send_command_(CMD_ENABLE_CONF, enable_value, sizeof(enable_value));
    this->boot_phase_ = BootPhase::kWaitEnable;
    this->boot_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
    this->boot_tries_ = 0;
    return;
  }

  if (this->boot_phase_ == BootPhase::kWaitCleanup) {
    if (this->boot_ack_seen_ || static_cast<int32_t>(now - this->boot_deadline_ms_) >= 0) {
      this->boot_phase_ = BootPhase::kFailed;
      ESP_LOGW(TAG, "LD2412 config session failed; end-config was sent to leave config mode");
    }
    return;
  }

  if (!this->boot_ack_seen_) {
    if (static_cast<int32_t>(now - this->boot_deadline_ms_) < 0)
      return;
    if (this->boot_tries_++ < BOOT_MAX_TRIES - 1) {
      if (this->boot_phase_ == BootPhase::kWaitEnable)
        this->send_command_(CMD_ENABLE_CONF, enable_value, sizeof(enable_value));
      else if (this->boot_phase_ == BootPhase::kWaitFirmware)
        this->send_command_(CMD_QUERY_FIRMWARE, nullptr, 0);
      else if (this->boot_phase_ == BootPhase::kWaitEngineering)
        this->send_command_(CMD_ENABLE_ENG, nullptr, 0);
      else
        this->send_command_(CMD_DISABLE_CONF, nullptr, 0);
      this->boot_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
      return;
    }
    if (this->boot_phase_ == BootPhase::kWaitEnd) {
      this->boot_phase_ = BootPhase::kFailed;
      ESP_LOGW(TAG, "LD2412 end-config was not acknowledged");
      return;
    }
    this->start_cleanup_(now);
    return;
  }

  const uint8_t expect =
      this->boot_phase_ == BootPhase::kWaitEnable
          ? CMD_ENABLE_CONF
          : (this->boot_phase_ == BootPhase::kWaitFirmware
                 ? CMD_QUERY_FIRMWARE
                 : (this->boot_phase_ == BootPhase::kWaitEngineering ? CMD_ENABLE_ENG : CMD_DISABLE_CONF));
  if (this->boot_ack_cmd_ != expect || !this->boot_ack_ok_) {
    if (this->boot_phase_ == BootPhase::kWaitEnd) {
      this->boot_phase_ = BootPhase::kFailed;
      ESP_LOGW(TAG, "LD2412 end-config ACK failed");
      return;
    }
    this->start_cleanup_(now);
    return;
  }

  if (this->boot_phase_ == BootPhase::kWaitEnable) {
    this->send_command_(CMD_QUERY_FIRMWARE, nullptr, 0);
    this->boot_phase_ = BootPhase::kWaitFirmware;
    this->boot_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
    this->boot_tries_ = 0;
  } else if (this->boot_phase_ == BootPhase::kWaitFirmware) {
    if (this->engineering_mode_) {
      this->send_command_(CMD_ENABLE_ENG, nullptr, 0);
      this->boot_phase_ = BootPhase::kWaitEngineering;
    } else {
      this->send_command_(CMD_DISABLE_CONF, nullptr, 0);
      this->boot_phase_ = BootPhase::kWaitEnd;
    }
    this->boot_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
    this->boot_tries_ = 0;
  } else if (this->boot_phase_ == BootPhase::kWaitEngineering) {
    this->eng_state_ = EngState::kOn;
    this->eng_updated_ms_ = now;
    this->op_rev_++;
    this->send_command_(CMD_DISABLE_CONF, nullptr, 0);
    this->boot_phase_ = BootPhase::kWaitEnd;
    this->boot_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
    this->boot_tries_ = 0;
  } else {
    this->boot_phase_ = BootPhase::kDone;
  }
}

bool ld2412Component::handle_ack_data_(size_t frame_len) {
  if (frame_len < 14 || !validate_header_footer(CMD_FRAME_HEADER, this->buffer_data_))
    return false;
  if (this->buffer_data_[7] != 0x01)
    return false;
  const uint16_t inner =
      static_cast<uint16_t>(this->buffer_data_[4]) | (static_cast<uint16_t>(this->buffer_data_[5]) << 8);
  this->boot_ack_seen_ = true;
  this->boot_ack_cmd_ = this->buffer_data_[6];
  this->boot_ack_ok_ = this->buffer_data_[8] == 0x00 && this->buffer_data_[9] == 0x00;
  this->op_ack_seen_ = true;
  this->op_ack_cmd_ = this->buffer_data_[6];
  this->op_ack_ok_ = this->boot_ack_ok_;
  if (this->op_ack_cmd_ == CMD_READ_BASIC && this->op_ack_ok_) {
    const uint8_t mg = this->buffer_data_[10];
    const uint8_t xg = this->buffer_data_[11];
    const uint8_t pol = this->buffer_data_[14];
    if (frame_len != 19 || inner != 9 || mg < 1 || mg > 13 || xg < 1 || xg > 13 || mg > xg || pol > 1) {
      this->op_ack_ok_ = false;
      this->boot_ack_ok_ = false;
      return false;
    }
    this->scratch_params_.min_gate = mg;
    this->scratch_params_.max_gate = xg;
    this->scratch_params_.unmanned_duration_s =
        static_cast<uint16_t>(this->buffer_data_[12]) | (static_cast<uint16_t>(this->buffer_data_[13]) << 8);
    this->scratch_params_.out_polarity = pol;
  } else if (this->op_ack_cmd_ == CMD_READ_MOVE_SENS && this->op_ack_ok_) {
    if (frame_len != 28 || inner != 18) {
      this->op_ack_ok_ = false;
      this->boot_ack_ok_ = false;
      return false;
    }
    for (uint8_t i = 0; i < TOTAL_GATES; i++) {
      if (this->buffer_data_[10 + i] > 100) {
        this->op_ack_ok_ = false;
        this->boot_ack_ok_ = false;
        return false;
      }
    }
    for (uint8_t i = 0; i < TOTAL_GATES; i++)
      this->scratch_params_.move_sens[i] = this->buffer_data_[10 + i];
  } else if (this->op_ack_cmd_ == CMD_READ_STILL_SENS && this->op_ack_ok_) {
    if (frame_len != 28 || inner != 18) {
      this->op_ack_ok_ = false;
      this->boot_ack_ok_ = false;
      return false;
    }
    for (uint8_t i = 0; i < TOTAL_GATES; i++) {
      if (this->buffer_data_[10 + i] > 100) {
        this->op_ack_ok_ = false;
        this->boot_ack_ok_ = false;
        return false;
      }
    }
    for (uint8_t i = 0; i < TOTAL_GATES; i++)
      this->scratch_params_.still_sens[i] = this->buffer_data_[10 + i];
  } else if (this->boot_ack_cmd_ == CMD_QUERY_FIRMWARE && this->boot_ack_ok_) {
    // 2.2.15: 2B status + 2B firmware type (0x2412) + 2B major + 4B minor (12B inner).
    if (frame_len < 22 || inner < 12) {
      this->boot_ack_ok_ = false;
      ESP_LOGW(TAG, "Firmware ACK too short: frame_len=%u inner=%u", static_cast<unsigned>(frame_len),
               static_cast<unsigned>(inner));
      return false;
    }
    char version[32];
    if (!mmwave_host::format_hilink_fw_bcd(version, sizeof(version), this->buffer_data_[13], this->buffer_data_[12],
                                           this->buffer_data_[17], this->buffer_data_[16], this->buffer_data_[15],
                                           this->buffer_data_[14])) {
      this->boot_ack_ok_ = false;
      return false;
    }
    this->set_radar_firmware_version_(version);
    ESP_LOGI(TAG, "Radar firmware: %s (type 0x%04X)", this->radar_fw_version_,
             (static_cast<uint16_t>(this->buffer_data_[11]) << 8) | this->buffer_data_[10]);
  }
  return this->boot_ack_ok_;
}

void ld2412Component::handle_periodic_data_(size_t frame_len) {
  // Protocol tables 10 to 15. A data frame is a measurement only when its inner
  // block has the complete structure its data type defines. Reading fields out
  // of a shorter block turned the following footer bytes into a distance and
  // published a target the module never reported.
  if (frame_len <= FRAME_OVERHEAD)
    return;
  const size_t inner_len = frame_len - FRAME_OVERHEAD;
  const uint8_t data_type = this->buffer_data_[6];
  size_t required_inner = 0;
  if (data_type == DATA_TYPE_BASIC)
    required_inner = BASIC_INNER_LEN;
  else if (data_type == DATA_TYPE_ENGINEERING)
    required_inner = ENGINEERING_INNER_LEN;
  if (required_inner == 0 || inner_len != required_inner)
    return;
  if (!validate_header_footer(DATA_FRAME_HEADER, this->buffer_data_))
    return;
  if (this->buffer_data_[7] != 0xAA)
    return;
  // Table 11: the byte after the 0x55 tail is reserved and carries no defined
  // value. Requiring it to be 0x00 dropped every real frame that reported a
  // target (COM27, 2026-12-10), so it is deliberately not checked.
  if (this->buffer_data_[6 + required_inner - 2] != 0x55)
    return;

  // Only a frame that passed every structural check counts as the module
  // reporting, and only it refreshes the measurement freshness.
  this->data_frame_seen_ = true;
  this->last_valid_ms_ = millis();

  const bool engineering_mode = data_type == DATA_TYPE_ENGINEERING;
  if (engineering_mode)
    this->eng_may_be_active_ = true;
  this->op_has_data_ = true;
  this->op_last_data_eng_ = engineering_mode;
  if (this->op_step_ == OpStep::kIdle && this->boot_phase_ == BootPhase::kDone) {
    if (this->eng_state_ == EngState::kOn && !engineering_mode) {
      this->eng_may_be_active_ = false;
      this->eng_state_ = EngState::kReverted;
      std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "REVERTED");
      this->eng_updated_ms_ = millis();
      this->op_rev_++;
    } else if (this->eng_state_ == EngState::kStale || (this->eng_state_ == EngState::kOff && engineering_mode)) {
      this->eng_may_be_active_ = engineering_mode;
      this->eng_state_ = engineering_mode ? EngState::kOn : EngState::kOff;
      this->eng_last_error_[0] = '\0';
      this->eng_updated_ms_ = millis();
      this->op_rev_++;
    }
  }
  const uint8_t target_state = this->buffer_data_[8];

  if (this->target_state_sensor_ != nullptr &&
      (!this->target_state_sensor_->has_state() || this->target_state_sensor_->state != target_state)) {
    this->target_state_sensor_->publish_state(target_state);
  }

  // Protocol table 14: only 0x01..0x03 are person states. 0x04..0x06 are
  // noise-floor results and are not presence.
  const bool presence = target_state >= 0x01 && target_state <= 0x03;

  // Table 13, little-endian centimeters (protocol 2.1.1). The normal-mode
  // example on page 19 is state 0x02 with 0x0051 in the moving field.
  const uint16_t moving_distance = (uint16_t(this->buffer_data_[10]) << 8) | this->buffer_data_[9];
  const uint8_t moving_energy = this->buffer_data_[11];
  const uint16_t stationary_distance = (uint16_t(this->buffer_data_[13]) << 8) | this->buffer_data_[12];
  const uint8_t stationary_energy = this->buffer_data_[14];

  if (this->moving_distance_sensor_ != nullptr)
    this->moving_distance_sensor_->publish_state(moving_distance);
  if (this->moving_energy_sensor_ != nullptr)
    this->moving_energy_sensor_->publish_state(moving_energy);
  if (this->stationary_distance_sensor_ != nullptr)
    this->stationary_distance_sensor_->publish_state(stationary_distance);
  if (this->stationary_energy_sensor_ != nullptr)
    this->stationary_energy_sensor_->publish_state(stationary_energy);

  // A non-zero field is the measurement. A zero centimeter field is not one:
  // the module cannot resolve a target that close, and the published card
  // treats 0 as an unusable distance for every 1-D model. Presence stays, the
  // distance becomes unknown and no target is published. Gate energy is never
  // converted into centimeters.
  uint16_t detection_distance = 0;
  bool distance_known = false;
  if (presence && moving_distance > 0) {
    detection_distance = moving_distance;
    distance_known = true;
  } else if (presence && stationary_distance > 0) {
    detection_distance = stationary_distance;
    distance_known = true;
  }
  if (this->detection_distance_sensor_ != nullptr) {
    this->detection_distance_sensor_->publish_state(distance_known ? static_cast<float>(detection_distance)
                                                                   : std::numeric_limits<float>::quiet_NaN());
  }

  if (engineering_mode) {
    // The structural check above guarantees the table 15 offsets.
    for (uint8_t i = 0; i < TOTAL_GATES; i++) {
      if (this->gate_move_sensors_[i] != nullptr)
        this->gate_move_sensors_[i]->publish_state(this->buffer_data_[17 + i]);
      if (this->gate_still_sensors_[i] != nullptr)
        this->gate_still_sensors_[i]->publish_state(this->buffer_data_[31 + i]);
    }
    if (this->light_sensor_ != nullptr)
      this->light_sensor_->publish_state(this->buffer_data_[45]);
  }

  // Coordinate Transformation
  bool in_boundary = false;
  bool have_position = false;
  if (presence && distance_known) {
    auto pos = Transform3D::transform(0.0f, static_cast<float>(detection_distance), 0.0f, this->cal_);
    in_boundary = pos.in_boundary;
    have_position = true;
    if (this->room_x_sensor_ != nullptr)
      this->room_x_sensor_->publish_state(pos.room_x);
    if (this->room_y_sensor_ != nullptr)
      this->room_y_sensor_->publish_state(pos.room_y);
    if (this->room_z_sensor_ != nullptr)
      this->room_z_sensor_->publish_state(pos.room_z);
    if (this->in_boundary_sensor_ != nullptr &&
        (!this->in_boundary_sensor_->has_state() || this->in_boundary_sensor_->state != pos.in_boundary)) {
      this->in_boundary_sensor_->publish_state(pos.in_boundary);
    }
  } else if (!presence) {
    if (this->room_x_sensor_ != nullptr)
      this->room_x_sensor_->publish_state(0);
    if (this->room_y_sensor_ != nullptr)
      this->room_y_sensor_->publish_state(0);
    if (this->room_z_sensor_ != nullptr)
      this->room_z_sensor_->publish_state(0);
    if (this->in_boundary_sensor_ != nullptr &&
        (!this->in_boundary_sensor_->has_state() || this->in_boundary_sensor_->state != false)) {
      this->in_boundary_sensor_->publish_state(false);
    }
  } else {
    // Presence with an unusable distance: the derived coordinates are unknown.
    // They must not keep the previous target's values, and zero would read as
    // a real position at the origin. in_boundary is a binary entity and cannot
    // express unknown, so it keeps its last value.
    const float unknown = std::numeric_limits<float>::quiet_NaN();
    if (this->room_x_sensor_ != nullptr)
      this->room_x_sensor_->publish_state(unknown);
    if (this->room_y_sensor_ != nullptr)
      this->room_y_sensor_->publish_state(unknown);
    if (this->room_z_sensor_ != nullptr)
      this->room_z_sensor_->publish_state(unknown);
  }

  // 边界门控：开启时，界外目标不算存在。发布放在最后，因为它要等
  // 上面的坐标变换算出 in_boundary 才能决定。
  // 只有真的算出了位置，边界才有资格否决存在状态。拿缺失的位置去
  // 否定存在，正是让雷达看起来坏掉的那类 bug。
  const bool gated = (this->boundary_gates_presence_ && have_position) ? (presence && in_boundary) : presence;
  if (this->presence_sensor_ != nullptr &&
      (!this->presence_sensor_->has_state() || this->presence_sensor_->state != gated)) {
    this->presence_sensor_->publish_state(gated);
  }

  {
    mwcp_host::MwcpSample sample;
    sample.sample_ms = millis();
    sample.has_presence = true;
    sample.presence = presence && target_state <= 0x03;
    sample.has_motion = target_state <= 0x03;
    sample.motion_state = target_state <= 0x03 ? target_state : 0;
    sample.has_moving_energy = true;
    sample.moving_energy = moving_energy;
    sample.has_still_energy = true;
    sample.still_energy = stationary_energy;
    if (distance_known) {
      sample.has_distance = true;
      sample.distance_cm = detection_distance;
      sample.target_count = 1;
      auto &slot = sample.targets[0];
      slot.slot = 0;
      slot.range = true;
      slot.range_cm = detection_distance;
    }
    const bool located = presence && distance_known;
    if (!presence || distance_known) {
      const float range_cm = located ? static_cast<float>(detection_distance) : 0.f;
      // The stand-in speed is only an input to the area filter. It is not a
      // measured radial speed and must not be copied onto the sample.
      const float speed = (target_state == 0x01) ? 999.f : 0.f;
      this->areas_.update_bands(located, in_boundary, range_cm, speed, millis());
      mwcp_host::note_band_areas(sample, this->areas_);
    } else {
      mwcp_host::note_band_areas_unknown(sample, this->areas_);
    }
    sample.has_enhanced = true;
    sample.enhanced_presence = (this->boundary_gates_presence_ && have_position) ? (presence && in_boundary) : presence;
    sample.has_engineering_mode = true;
    sample.engineering_active = engineering_mode;
    if (engineering_mode) {
      // Table 15: 14 moving gates at offset 17, 14 still gates at offset 31.
      const uint8_t gates = TOTAL_GATES > 16 ? 16 : TOTAL_GATES;
      sample.gate_n = gates;
      sample.has_gate_move = true;
      sample.has_gate_still = true;
      for (uint8_t i = 0; i < gates; i++) {
        sample.gate_move[i] = this->buffer_data_[17 + i];
        sample.gate_still[i] = this->buffer_data_[31 + i];
      }
    }
    if (this->params_loaded_) {
      sample.has_gate_threshold = true;
      sample.threshold_n = TOTAL_GATES;
      for (uint8_t i = 0; i < TOTAL_GATES; i++) {
        sample.gate_move_th[i] = this->params_.move_sens[i];
        sample.gate_still_th[i] = this->params_.still_sens[i];
      }
    }
    this->emit_mwcp_(sample);
  }
  if (!presence || distance_known)
    this->publish_areas_();
}

void ld2412Component::publish_areas_() {
  for (uint8_t i = 0; i < mmwave_area::Occupancy::kAreas; i++) {
    if (area_occupied_[i] == nullptr)
      continue;
    const bool on = areas_.occupied(i);
    if (!area_occupied_[i]->has_state() || area_occupied_[i]->state != on)
      area_occupied_[i]->publish_state(on);
  }
}

bool ld2412Component::check_params_conflict_() const {
  if (this->op_req_.has_base_min_gate && this->scratch_params_.min_gate != this->op_req_.base_min_gate)
    return true;
  if (this->op_req_.has_base_max_gate && this->scratch_params_.max_gate != this->op_req_.base_max_gate)
    return true;
  if (this->op_req_.has_base_unmanned_duration_s &&
      this->scratch_params_.unmanned_duration_s != static_cast<uint16_t>(this->op_req_.base_unmanned_duration_s))
    return true;
  if (this->op_req_.has_base_out_polarity && this->scratch_params_.out_polarity != this->op_req_.base_out_polarity)
    return true;
  for (uint8_t i = 0; i < TOTAL_GATES; i++) {
    if ((this->op_req_.base_move_mask & (1u << i)) != 0 &&
        this->scratch_params_.move_sens[i] != this->op_req_.base_move_val[i])
      return true;
    if ((this->op_req_.base_still_mask & (1u << i)) != 0 &&
        this->scratch_params_.still_sens[i] != this->op_req_.base_still_val[i])
      return true;
  }
  return false;
}

bool ld2412Component::readback_matches_baseline_() const {
  if (this->scratch_params_.min_gate != this->baseline_params_.min_gate ||
      this->scratch_params_.max_gate != this->baseline_params_.max_gate ||
      this->scratch_params_.unmanned_duration_s != this->baseline_params_.unmanned_duration_s ||
      this->scratch_params_.out_polarity != this->baseline_params_.out_polarity)
    return false;
  for (uint8_t i = 0; i < TOTAL_GATES; i++) {
    if (this->scratch_params_.move_sens[i] != this->baseline_params_.move_sens[i] ||
        this->scratch_params_.still_sens[i] != this->baseline_params_.still_sens[i])
      return false;
  }
  return true;
}

bool ld2412Component::compare_params_readback_() const {
  if (this->scratch_params_.min_gate != this->expected_params_.min_gate)
    return false;
  if (this->scratch_params_.max_gate != this->expected_params_.max_gate)
    return false;
  if (this->scratch_params_.unmanned_duration_s != this->expected_params_.unmanned_duration_s)
    return false;
  if (this->scratch_params_.out_polarity != this->expected_params_.out_polarity)
    return false;
  for (uint8_t i = 0; i < TOTAL_GATES; i++) {
    if (this->scratch_params_.move_sens[i] != this->expected_params_.move_sens[i])
      return false;
    if (this->scratch_params_.still_sens[i] != this->expected_params_.still_sens[i])
      return false;
  }
  return true;
}

void ld2412Component::launch_session_close_eng_(uint32_t now) {
  this->pending_session_close_eng_ = false;
  this->op_kind_ = OpKind::kSessionCloseEng;
  this->eng_target_enabled_ = false;
  this->eng_state_ = EngState::kDisabling;
  std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "SESSION_ENDED");
  this->eng_updated_ms_ = now;
  this->op_error_code_[0] = '\0';
  this->op_result_ = mwcp_host::RadarOpPoll::kIdle;
  const uint8_t enable_val[2] = {0x01, 0x00};
  this->send_command_(CMD_ENABLE_CONF, enable_val, sizeof(enable_val));
  this->op_step_ = OpStep::kWaitEnable;
  this->op_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
  this->op_tries_ = 0;
  this->op_rev_++;
}

void ld2412Component::start_op_cleanup_(uint32_t now, const char *err_code) {
  std::snprintf(this->op_error_code_, sizeof(this->op_error_code_), "%s", err_code);
  this->send_command_(CMD_DISABLE_CONF, nullptr, 0);
  this->op_step_ = OpStep::kWaitCleanup;
  this->op_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
  this->op_tries_ = 0;
}

void ld2412Component::send_next_op_step_(uint32_t now) {
  auto begin_step = [&](OpStep st) {
    this->op_step_ = st;
    this->op_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
    this->op_tries_ = 0;
  };
  if (this->op_kind_ == OpKind::kEngMode) {
    if (this->eng_target_enabled_)
      this->eng_may_be_active_ = true;
    this->send_command_(this->eng_target_enabled_ ? CMD_ENABLE_ENG : CMD_DISABLE_ENG, nullptr, 0);
    begin_step(OpStep::kSetEng);
    return;
  }
  if (this->op_kind_ == OpKind::kSessionCloseEng) {
    this->send_command_(CMD_DISABLE_ENG, nullptr, 0);
    begin_step(OpStep::kSetEng);
    return;
  }
  if (this->op_kind_ == OpKind::kParamsRead) {
    this->send_command_(CMD_READ_BASIC, nullptr, 0);
    begin_step(OpStep::kReadBasic);
    return;
  }
  // kParamsSet: always preread latest parameters from radar before building 14-byte merged writes.
  if (this->op_step_ == OpStep::kWaitEnable) {
    this->send_command_(CMD_READ_BASIC, nullptr, 0);
    begin_step(OpStep::kPrereadBasic);
    return;
  }
  this->baseline_params_ = this->params_;
  this->expected_params_ = this->params_;
  const bool need_basic = this->op_req_.has_min_gate || this->op_req_.has_max_gate ||
                          this->op_req_.has_unmanned_duration_s || this->op_req_.has_out_polarity;
  if (this->op_req_.has_min_gate)
    this->expected_params_.min_gate = static_cast<uint8_t>(this->op_req_.min_gate);
  if (this->op_req_.has_max_gate)
    this->expected_params_.max_gate = static_cast<uint8_t>(this->op_req_.max_gate);
  if (this->op_req_.has_unmanned_duration_s)
    this->expected_params_.unmanned_duration_s = static_cast<uint16_t>(this->op_req_.unmanned_duration_s);
  if (this->op_req_.has_out_polarity)
    this->expected_params_.out_polarity = this->op_req_.out_polarity;
  for (uint8_t i = 0; i < TOTAL_GATES; i++) {
    if (this->op_req_.gate_move_mask & (1u << i))
      this->expected_params_.move_sens[i] = static_cast<uint8_t>(this->op_req_.gate_move_val[i]);
    if (this->op_req_.gate_still_mask & (1u << i))
      this->expected_params_.still_sens[i] = static_cast<uint8_t>(this->op_req_.gate_still_val[i]);
  }
  if (this->expected_params_.min_gate > this->expected_params_.max_gate) {
    this->start_op_cleanup_(now, "INVALID_ARGUMENT");
    return;
  }
  this->params_writing_ = true;
  this->op_writes_started_ = true;
  this->op_rev_++;
  if (need_basic) {
    const uint8_t payload[5] = {
        this->expected_params_.min_gate,
        this->expected_params_.max_gate,
        static_cast<uint8_t>(this->expected_params_.unmanned_duration_s & 0xFF),
        static_cast<uint8_t>((this->expected_params_.unmanned_duration_s >> 8) & 0xFF),
        this->expected_params_.out_polarity,
    };
    this->send_command_(CMD_WRITE_BASIC, payload, sizeof(payload));
    begin_step(OpStep::kWriteBasic);
  } else if (this->op_req_.gate_move_mask != 0) {
    this->send_command_(CMD_WRITE_MOVE_SENS, this->expected_params_.move_sens.data(), TOTAL_GATES);
    begin_step(OpStep::kWriteMove);
  } else {
    this->send_command_(CMD_WRITE_STILL_SENS, this->expected_params_.still_sens.data(), TOTAL_GATES);
    begin_step(OpStep::kWriteStill);
  }
}

void ld2412Component::service_op_(uint32_t now) {
  if (this->op_step_ == OpStep::kIdle)
    return;

  if (this->op_step_ == OpStep::kWaitVerifyData) {
    const bool expect_eng = (this->op_kind_ == OpKind::kEngMode) && this->eng_target_enabled_;
    if (this->op_has_data_) {
      const bool ok = (this->op_last_data_eng_ == expect_eng);
      this->op_step_ = OpStep::kIdle;
      if (ok) {
        this->eng_may_be_active_ = expect_eng;
        this->eng_state_ = expect_eng ? EngState::kOn : EngState::kOff;
        this->eng_last_error_[0] = '\0';
        this->eng_updated_ms_ = now;
        this->op_result_ = mwcp_host::RadarOpPoll::kSucceeded;
      } else {
        this->eng_may_be_active_ = this->op_last_data_eng_;
        this->eng_state_ = expect_eng ? EngState::kReverted : EngState::kFailed;
        std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "%s",
                      expect_eng ? "REVERTED" : "VERIFY_FAILED");
        this->eng_updated_ms_ = now;
        std::snprintf(this->op_error_code_, sizeof(this->op_error_code_), "VERIFY_FAILED");
        this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
      }
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
      return;
    }
    if (static_cast<int32_t>(now - this->op_deadline_ms_) >= 0) {
      this->op_step_ = OpStep::kIdle;
      this->eng_state_ = EngState::kStale;
      std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "LINK_STALE");
      this->eng_updated_ms_ = now;
      std::snprintf(this->op_error_code_, sizeof(this->op_error_code_), "LINK_STALE");
      this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
    }
    return;
  }

  if (this->op_step_ == OpStep::kWaitCleanup) {
    if ((this->op_ack_seen_ && this->op_ack_cmd_ == CMD_DISABLE_CONF) ||
        static_cast<int32_t>(now - this->op_deadline_ms_) >= 0) {
      this->op_ack_seen_ = false;
      this->op_step_ = OpStep::kIdle;
      if (this->pending_session_close_eng_ && !this->engineering_mode_ && this->eng_may_be_active_) {
        this->launch_session_close_eng_(now);
        return;
      }
      this->pending_session_close_eng_ = false;
      if (this->op_kind_ == OpKind::kEngMode || this->op_kind_ == OpKind::kSessionCloseEng) {
        this->eng_state_ = EngState::kFailed;
        std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "%s", this->op_error_code_);
        this->eng_updated_ms_ = now;
      } else {
        this->params_reading_ = this->params_writing_ = this->params_verifying_ = false;
        this->params_has_error_ = true;
        std::snprintf(this->params_last_error_, sizeof(this->params_last_error_), "%s", this->op_error_code_);
      }
      this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
    } else if (this->op_ack_seen_) {
      this->op_ack_seen_ = false;
    }
    return;
  }

  const bool is_write_step =
      (this->op_step_ == OpStep::kWriteBasic || this->op_step_ == OpStep::kWriteMove ||
       this->op_step_ == OpStep::kWriteStill ||
       (this->op_step_ == OpStep::kSetEng && this->op_kind_ == OpKind::kEngMode && this->eng_target_enabled_));
  const uint8_t enable_val[2] = {0x01, 0x00};
  auto resend = [&]() {
    switch (this->op_step_) {
      case OpStep::kWaitEnable:
        this->send_command_(CMD_ENABLE_CONF, enable_val, sizeof(enable_val));
        break;
      case OpStep::kPrereadBasic:
      case OpStep::kReadBasic:
        this->send_command_(CMD_READ_BASIC, nullptr, 0);
        break;
      case OpStep::kPrereadMove:
      case OpStep::kReadMove:
        this->send_command_(CMD_READ_MOVE_SENS, nullptr, 0);
        break;
      case OpStep::kPrereadStill:
      case OpStep::kReadStill:
        this->send_command_(CMD_READ_STILL_SENS, nullptr, 0);
        break;
      case OpStep::kSetEng:
        if (this->op_kind_ == OpKind::kSessionCloseEng || !this->eng_target_enabled_)
          this->send_command_(CMD_DISABLE_ENG, nullptr, 0);
        break;
      case OpStep::kWaitEnd:
        this->send_command_(CMD_DISABLE_CONF, nullptr, 0);
        break;
      default:
        break;
    }
  };

  if (!this->op_ack_seen_) {
    if (static_cast<int32_t>(now - this->op_deadline_ms_) < 0)
      return;
    if (!is_write_step && this->op_tries_++ < BOOT_MAX_TRIES - 1) {
      resend();
      this->op_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
      return;
    }
    if (this->op_step_ == OpStep::kWriteBasic || this->op_step_ == OpStep::kWriteMove ||
        this->op_step_ == OpStep::kWriteStill) {
      this->op_write_ack_lost_ = true;
      if ((this->op_step_ == OpStep::kWriteBasic &&
           (this->op_req_.gate_move_mask != 0 || this->op_req_.gate_still_mask != 0)) ||
          (this->op_step_ == OpStep::kWriteMove && this->op_req_.gate_still_mask != 0)) {
        this->op_write_partial_ = true;
      }
      this->params_writing_ = false;
      this->params_verifying_ = true;
      this->op_rev_++;
      this->send_command_(CMD_READ_BASIC, nullptr, 0);
      this->op_step_ = OpStep::kReadBasic;
      this->op_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
      this->op_tries_ = 0;
      return;
    }
    if (this->op_step_ == OpStep::kWaitEnd) {
      this->op_step_ = OpStep::kIdle;
      if (this->pending_session_close_eng_ && !this->engineering_mode_ && this->eng_may_be_active_) {
        this->launch_session_close_eng_(now);
        return;
      }
      this->pending_session_close_eng_ = false;
      std::snprintf(this->op_error_code_, sizeof(this->op_error_code_), "CONFIG_EXIT_FAILED");
      if (this->op_kind_ == OpKind::kEngMode || this->op_kind_ == OpKind::kSessionCloseEng) {
        this->eng_state_ = EngState::kFailed;
        std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "CONFIG_EXIT_FAILED");
        this->eng_updated_ms_ = now;
      } else {
        this->params_reading_ = this->params_writing_ = this->params_verifying_ = false;
        this->params_has_error_ = true;
        std::snprintf(this->params_last_error_, sizeof(this->params_last_error_), "CONFIG_EXIT_FAILED");
      }
      this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
      return;
    }
    this->start_op_cleanup_(now, "ACK_TIMEOUT");
    return;
  }

  uint8_t expect = CMD_DISABLE_CONF;
  switch (this->op_step_) {
    case OpStep::kWaitEnable:
      expect = CMD_ENABLE_CONF;
      break;
    case OpStep::kPrereadBasic:
    case OpStep::kReadBasic:
      expect = CMD_READ_BASIC;
      break;
    case OpStep::kPrereadMove:
    case OpStep::kReadMove:
      expect = CMD_READ_MOVE_SENS;
      break;
    case OpStep::kPrereadStill:
    case OpStep::kReadStill:
      expect = CMD_READ_STILL_SENS;
      break;
    case OpStep::kWriteBasic:
      expect = CMD_WRITE_BASIC;
      break;
    case OpStep::kWriteMove:
      expect = CMD_WRITE_MOVE_SENS;
      break;
    case OpStep::kWriteStill:
      expect = CMD_WRITE_STILL_SENS;
      break;
    case OpStep::kSetEng:
      expect = (this->op_kind_ == OpKind::kEngMode && this->eng_target_enabled_) ? CMD_ENABLE_ENG : CMD_DISABLE_ENG;
      break;
    case OpStep::kWaitEnd:
      expect = CMD_DISABLE_CONF;
      break;
    default:
      break;
  }
  if (this->op_ack_cmd_ != expect) {
    // Discard unrelated/late ACK without resetting valid in-flight wait unless it's for our active command.
    this->op_ack_seen_ = false;
    return;
  }
  if (!this->op_ack_ok_) {
    if ((this->op_step_ == OpStep::kWriteBasic || this->op_step_ == OpStep::kWriteMove ||
         this->op_step_ == OpStep::kWriteStill) &&
        this->op_writes_acked_ > 0) {
      this->op_write_partial_ = true;
      this->params_writing_ = false;
      this->params_verifying_ = true;
      this->op_rev_++;
      this->send_command_(CMD_READ_BASIC, nullptr, 0);
      this->op_step_ = OpStep::kReadBasic;
      this->op_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
      this->op_tries_ = 0;
      return;
    }
    if (this->op_step_ == OpStep::kWaitEnd) {
      this->op_step_ = OpStep::kIdle;
      if (this->pending_session_close_eng_ && !this->engineering_mode_ && this->eng_may_be_active_) {
        this->launch_session_close_eng_(now);
        return;
      }
      this->pending_session_close_eng_ = false;
      std::snprintf(this->op_error_code_, sizeof(this->op_error_code_), "CONFIG_EXIT_FAILED");
      if (this->op_kind_ == OpKind::kEngMode || this->op_kind_ == OpKind::kSessionCloseEng) {
        this->eng_state_ = EngState::kFailed;
        std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "CONFIG_EXIT_FAILED");
        this->eng_updated_ms_ = now;
      } else {
        this->params_reading_ = this->params_writing_ = this->params_verifying_ = false;
        this->params_has_error_ = true;
        std::snprintf(this->params_last_error_, sizeof(this->params_last_error_), "CONFIG_EXIT_FAILED");
      }
      this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
      return;
    }
    this->start_op_cleanup_(now, "ACK_FAILED");
    return;
  }

  auto advance = [&](OpStep st, uint8_t cmd, const uint8_t *val, uint8_t len) {
    this->send_command_(cmd, val, len);
    this->op_step_ = st;
    this->op_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
    this->op_tries_ = 0;
  };

  switch (this->op_step_) {
    case OpStep::kWaitEnable:
      this->send_next_op_step_(now);
      break;
    case OpStep::kPrereadBasic:
      advance(OpStep::kPrereadMove, CMD_READ_MOVE_SENS, nullptr, 0);
      break;
    case OpStep::kPrereadMove:
      advance(OpStep::kPrereadStill, CMD_READ_STILL_SENS, nullptr, 0);
      break;
    case OpStep::kPrereadStill:
      this->params_ = this->scratch_params_;
      this->params_loaded_ = true;
      this->params_read_ms_ = now;
      if (this->check_params_conflict_()) {
        this->start_op_cleanup_(now, "REVISION_CONFLICT");
        return;
      }
      this->send_next_op_step_(now);
      break;
    case OpStep::kWriteBasic:
      this->op_writes_acked_++;
      if (this->op_req_.gate_move_mask != 0)
        advance(OpStep::kWriteMove, CMD_WRITE_MOVE_SENS, this->expected_params_.move_sens.data(), TOTAL_GATES);
      else if (this->op_req_.gate_still_mask != 0)
        advance(OpStep::kWriteStill, CMD_WRITE_STILL_SENS, this->expected_params_.still_sens.data(), TOTAL_GATES);
      else {
        this->params_writing_ = false;
        this->params_verifying_ = true;
        this->op_rev_++;
        advance(OpStep::kReadBasic, CMD_READ_BASIC, nullptr, 0);
      }
      break;
    case OpStep::kWriteMove:
      this->op_writes_acked_++;
      if (this->op_req_.gate_still_mask != 0)
        advance(OpStep::kWriteStill, CMD_WRITE_STILL_SENS, this->expected_params_.still_sens.data(), TOTAL_GATES);
      else {
        this->params_writing_ = false;
        this->params_verifying_ = true;
        this->op_rev_++;
        advance(OpStep::kReadBasic, CMD_READ_BASIC, nullptr, 0);
      }
      break;
    case OpStep::kWriteStill:
      this->op_writes_acked_++;
      this->params_writing_ = false;
      this->params_verifying_ = true;
      this->op_rev_++;
      advance(OpStep::kReadBasic, CMD_READ_BASIC, nullptr, 0);
      break;
    case OpStep::kSetEng:
      this->op_has_data_ = false;
      advance(OpStep::kWaitEnd, CMD_DISABLE_CONF, nullptr, 0);
      break;
    case OpStep::kReadBasic:
      advance(OpStep::kReadMove, CMD_READ_MOVE_SENS, nullptr, 0);
      break;
    case OpStep::kReadMove:
      advance(OpStep::kReadStill, CMD_READ_STILL_SENS, nullptr, 0);
      break;
    case OpStep::kReadStill:
      this->params_ = this->scratch_params_;
      this->params_loaded_ = true;
      this->params_read_ms_ = now;
      if (this->op_kind_ == OpKind::kParamsSet) {
        if (this->op_write_partial_ && this->op_writes_acked_ > 0) {
          this->start_op_cleanup_(now, "PARTIAL_WRITE");
          return;
        }
        if (!this->compare_params_readback_()) {
          const char *err =
              (!this->readback_matches_baseline_() || (this->op_write_partial_ && this->op_writes_acked_ > 0))
                  ? "PARTIAL_WRITE"
                  : (this->op_write_ack_lost_ ? "ACK_TIMEOUT" : "READBACK_MISMATCH");
          this->start_op_cleanup_(now, err);
          return;
        }
      }
      advance(OpStep::kWaitEnd, CMD_DISABLE_CONF, nullptr, 0);
      break;
    case OpStep::kWaitEnd:
      this->last_valid_ms_ = now;  // Refresh stale timer upon cleanly exiting config mode.
      this->link_expired_sent_ = false;
      if (this->pending_session_close_eng_ && !this->engineering_mode_ && this->eng_may_be_active_) {
        this->launch_session_close_eng_(now);
        return;
      }
      this->pending_session_close_eng_ = false;
      if (this->op_kind_ == OpKind::kEngMode || this->op_kind_ == OpKind::kSessionCloseEng) {
        this->op_has_data_ = false;
        this->op_step_ = OpStep::kWaitVerifyData;
        this->op_deadline_ms_ = now + 1200;
        this->op_tries_ = 0;
        return;
      }
      this->op_step_ = OpStep::kIdle;
      this->params_reading_ = this->params_writing_ = this->params_verifying_ = false;
      this->params_has_error_ = false;
      this->params_last_error_[0] = '\0';
      this->op_result_ = mwcp_host::RadarOpPoll::kSucceeded;
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
      break;
    default:
      break;
  }
}

bool ld2412Component::mwcp_radar_start_op(const mwcp_host::RadarOpRequest &req, uint32_t now_ms, char *err_code,
                                          size_t err_code_cap, char *err_field, size_t err_field_cap, char *err_msg,
                                          size_t err_msg_cap) {
  auto fail_req = [&](const char *code, const char *field, const char *msg) {
    if (err_code && err_code_cap > 0)
      std::snprintf(err_code, err_code_cap, "%s", code);
    if (err_field && err_field_cap > 0)
      std::snprintf(err_field, err_field_cap, "%s", field ? field : "");
    if (err_msg && err_msg_cap > 0)
      std::snprintf(err_msg, err_msg_cap, "%s", msg);
    return false;
  };
  if (this->op_step_ != OpStep::kIdle || this->is_config_session_active_())
    return fail_req("BUSY", "action_id", "Radar command session is busy");

  if (req.kind == mwcp_host::RadarOpKind::kParamsSet) {
    const bool any_basic = req.has_min_gate || req.has_max_gate || req.has_unmanned_duration_s || req.has_out_polarity;
    if (!any_basic && req.gate_move_mask == 0 && req.gate_still_mask == 0)
      return fail_req("INVALID_ARGUMENT", "params", "No writable LD2412 parameters provided");
    if (req.has_min_gate && (req.min_gate < 1 || req.min_gate > 13))
      return fail_req("INVALID_ARGUMENT", "min_gate", "min_gate must be 1..13");
    if (req.has_max_gate && (req.max_gate < 1 || req.max_gate > 13))
      return fail_req("INVALID_ARGUMENT", "max_gate", "max_gate must be 1..13");
    if (req.has_min_gate && req.has_max_gate && req.min_gate > req.max_gate)
      return fail_req("INVALID_ARGUMENT", "min_gate", "min_gate cannot exceed max_gate");
    if ((req.has_min_gate || req.has_max_gate) && this->params_loaded_) {
      const uint16_t eff_min = req.has_min_gate ? req.min_gate : this->params_.min_gate;
      const uint16_t eff_max = req.has_max_gate ? req.max_gate : this->params_.max_gate;
      if (eff_min > eff_max)
        return fail_req("INVALID_ARGUMENT", "min_gate", "min_gate cannot exceed max_gate");
    }
    if (req.has_unmanned_duration_s && (req.unmanned_duration_s < 5 || req.unmanned_duration_s > 65535u))
      return fail_req("INVALID_ARGUMENT", "unmanned_duration_s", "unmanned_duration_s must be 5..65535");
    if (req.has_out_polarity && req.out_polarity > 1)
      return fail_req("INVALID_ARGUMENT", "out_polarity", "out_polarity must be 0 or 1");
    if ((req.gate_move_mask & ~((1u << TOTAL_GATES) - 1u)) != 0)
      return fail_req("INVALID_ARGUMENT", "move_threshold", "Gate index out of 0..13");
    if ((req.gate_still_mask & ~((1u << TOTAL_GATES) - 1u)) != 0)
      return fail_req("INVALID_ARGUMENT", "still_threshold", "Gate index out of 0..13");
    for (uint8_t i = 0; i < TOTAL_GATES; i++) {
      if ((req.gate_move_mask & (1u << i)) != 0 && req.gate_move_val[i] > 100u)
        return fail_req("INVALID_ARGUMENT", "move_threshold", "Sensitivity must be 0..100");
      if ((req.gate_still_mask & (1u << i)) != 0 && req.gate_still_val[i] > 100u)
        return fail_req("INVALID_ARGUMENT", "still_threshold", "Sensitivity must be 0..100");
    }
  }

  this->op_req_ = req;
  this->op_error_code_[0] = '\0';
  this->op_writes_started_ = false;
  this->op_writes_acked_ = 0;
  this->op_write_ack_lost_ = false;
  this->op_write_partial_ = false;
  this->pending_session_close_eng_ = false;
  this->op_result_ = mwcp_host::RadarOpPoll::kRunning;
  this->scratch_params_ = RadarParams{};
  if (req.kind == mwcp_host::RadarOpKind::kEngMode) {
    this->op_kind_ = OpKind::kEngMode;
    this->eng_target_enabled_ = req.eng_enabled;
    this->eng_state_ = req.eng_enabled ? EngState::kEnabling : EngState::kDisabling;
    this->eng_last_error_[0] = '\0';
    this->eng_updated_ms_ = now_ms;
  } else if (req.kind == mwcp_host::RadarOpKind::kParamsRead) {
    this->op_kind_ = OpKind::kParamsRead;
    this->params_reading_ = true;
    this->params_has_error_ = false;
    this->params_last_error_[0] = '\0';
  } else {
    this->op_kind_ = OpKind::kParamsSet;
    this->params_has_error_ = false;
    this->params_last_error_[0] = '\0';
  }

  const uint8_t enable_val[2] = {0x01, 0x00};
  this->send_command_(CMD_ENABLE_CONF, enable_val, sizeof(enable_val));
  this->op_step_ = OpStep::kWaitEnable;
  this->op_deadline_ms_ = now_ms + BOOT_ACK_TIMEOUT_MS;
  this->op_tries_ = 0;
  this->op_rev_++;
  return true;
}

mwcp_host::RadarOpPoll ld2412Component::mwcp_radar_poll_op(uint32_t now_ms, char *stage, size_t stage_cap,
                                                           char *err_code, size_t err_code_cap) {
  (void) now_ms;
  if (stage && stage_cap > 0) {
    const char *st = "running";
    if (this->op_step_ == OpStep::kWaitEnable)
      st = "opening";
    else if (this->op_step_ == OpStep::kWriteBasic || this->op_step_ == OpStep::kWriteMove ||
             this->op_step_ == OpStep::kWriteStill || this->op_step_ == OpStep::kSetEng)
      st = "writing";
    else if (this->op_step_ == OpStep::kReadBasic || this->op_step_ == OpStep::kReadMove ||
             this->op_step_ == OpStep::kReadStill || this->op_step_ == OpStep::kWaitVerifyData)
      st = "verifying";
    else if (this->op_step_ == OpStep::kWaitEnd || this->op_step_ == OpStep::kWaitCleanup)
      st = "closing";
    std::snprintf(stage, stage_cap, "%s", st);
  }
  if (this->op_result_ == mwcp_host::RadarOpPoll::kFailed && err_code && err_code_cap > 0)
    std::snprintf(err_code, err_code_cap, "%s", this->op_error_code_[0] ? this->op_error_code_ : "INTERNAL_ERROR");
  return this->op_result_;
}

void ld2412Component::mwcp_on_session_end(uint32_t now_ms) {
  const bool need_eng_close =
      !this->engineering_mode_ &&
      (this->eng_may_be_active_ || this->eng_state_ == EngState::kOn || this->eng_state_ == EngState::kEnabling ||
       this->eng_state_ == EngState::kDisabling || this->eng_state_ == EngState::kStale);
  if (this->op_step_ == OpStep::kWaitVerifyData) {
    this->op_step_ = OpStep::kIdle;
    this->op_kind_ = OpKind::kNone;
    if (need_eng_close) {
      this->launch_session_close_eng_(now_ms);
    } else if (this->eng_state_ == EngState::kEnabling || this->eng_state_ == EngState::kDisabling) {
      this->eng_state_ = EngState::kFailed;
      std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "SESSION_ENDED");
      this->eng_updated_ms_ = now_ms;
      this->op_rev_++;
    }
    return;
  }
  if (this->op_step_ == OpStep::kWaitCleanup) {
    if (need_eng_close)
      this->pending_session_close_eng_ = true;
    return;
  }
  if (this->op_step_ != OpStep::kIdle) {
    this->params_reading_ = this->params_writing_ = this->params_verifying_ = false;
    this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
    if (need_eng_close) {
      if (this->op_step_ == OpStep::kWaitEnd) {
        this->pending_session_close_eng_ = true;
      } else if (this->op_step_ == OpStep::kWaitEnable ||
                 (this->op_step_ == OpStep::kSetEng &&
                  (this->op_kind_ == OpKind::kSessionCloseEng ||
                   (this->op_kind_ == OpKind::kEngMode && !this->eng_target_enabled_)))) {
        this->op_kind_ = OpKind::kSessionCloseEng;
        this->eng_target_enabled_ = false;
        this->eng_state_ = EngState::kDisabling;
        std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "SESSION_ENDED");
        this->eng_updated_ms_ = now_ms;
        this->op_rev_++;
      } else {
        this->op_kind_ = OpKind::kSessionCloseEng;
        this->eng_target_enabled_ = false;
        this->eng_state_ = EngState::kDisabling;
        std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "SESSION_ENDED");
        this->eng_updated_ms_ = now_ms;
        this->send_command_(CMD_DISABLE_ENG, nullptr, 0);
        this->op_step_ = OpStep::kSetEng;
        this->op_deadline_ms_ = now_ms + BOOT_ACK_TIMEOUT_MS;
        this->op_tries_ = 0;
        this->op_rev_++;
      }
      return;
    }
    this->start_op_cleanup_(now_ms, "SESSION_ENDED");
    return;
  }
  if (need_eng_close) {
    this->launch_session_close_eng_(now_ms);
  }
}

void ld2412Component::mwcp_radar_cancel_op(uint32_t now_ms, const char *reason) {
  if (this->op_step_ == OpStep::kIdle || this->op_step_ == OpStep::kWaitCleanup)
    return;
  const char *code = reason ? reason : "RADAR_TIMEOUT";
  this->params_reading_ = this->params_writing_ = this->params_verifying_ = false;
  this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
  if (this->op_step_ == OpStep::kWaitVerifyData || this->op_step_ == OpStep::kWaitEnable ||
      this->op_step_ == OpStep::kWaitEnd) {
    if (this->op_step_ == OpStep::kWaitVerifyData) {
      this->op_step_ = OpStep::kIdle;
      if (this->op_kind_ == OpKind::kEngMode || this->op_kind_ == OpKind::kSessionCloseEng) {
        this->eng_state_ = EngState::kFailed;
        std::snprintf(this->eng_last_error_, sizeof(this->eng_last_error_), "%s", code);
        this->eng_updated_ms_ = now_ms;
      }
      std::snprintf(this->op_error_code_, sizeof(this->op_error_code_), "%s", code);
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
      return;
    }
  }
  this->start_op_cleanup_(now_ms, code);
}

int ld2412Component::mwcp_radar_format_status(uint32_t, char *out, size_t cap) const {
  const char *es = "off";
  switch (this->eng_state_) {
    case EngState::kOff:
      es = "off";
      break;
    case EngState::kEnabling:
      es = "enabling";
      break;
    case EngState::kOn:
      es = "on";
      break;
    case EngState::kDisabling:
      es = "disabling";
      break;
    case EngState::kFailed:
      es = "failed";
      break;
    case EngState::kReverted:
      es = "reverted";
      break;
    case EngState::kStale:
      es = "stale";
      break;
  }
  char eng_err[48] = "null";
  if (this->eng_last_error_[0] != '\0')
    std::snprintf(eng_err, sizeof(eng_err), "\"%s\"", this->eng_last_error_);
  const char *ps =
      this->params_verifying_
          ? "verifying"
          : (this->params_writing_
                 ? "writing"
                 : (this->params_reading_
                        ? "reading"
                        : (this->params_has_error_ ? "failed" : (this->params_loaded_ ? "ready" : "unloaded"))));
  char p_err[48] = "null";
  if (this->params_last_error_[0] != '\0')
    std::snprintf(p_err, sizeof(p_err), "\"%s\"", this->params_last_error_);
  static char vals[520];
  std::snprintf(vals, sizeof(vals), "null");
  if (this->params_loaded_) {
    static char m_arr[128];
    static char s_arr[128];
    m_arr[0] = s_arr[0] = '\0';
    for (uint8_t i = 0; i < TOTAL_GATES; i++) {
      char item[8];
      std::snprintf(item, sizeof(item), "%s%u", i ? "," : "", static_cast<unsigned>(this->params_.move_sens[i]));
      std::strcat(m_arr, item);
      std::snprintf(item, sizeof(item), "%s%u", i ? "," : "", static_cast<unsigned>(this->params_.still_sens[i]));
      std::strcat(s_arr, item);
    }
    std::snprintf(vals, sizeof(vals),
                  "{\"min_gate\":%u,\"max_gate\":%u,\"unmanned_duration_s\":%u,\"out_polarity\":%u,"
                  "\"move_threshold\":[%s],\"still_threshold\":[%s]}",
                  static_cast<unsigned>(this->params_.min_gate), static_cast<unsigned>(this->params_.max_gate),
                  static_cast<unsigned>(this->params_.unmanned_duration_s),
                  static_cast<unsigned>(this->params_.out_polarity), m_arr, s_arr);
  }
  char read_ms_buf[20] = "null";
  if (this->params_loaded_)
    std::snprintf(read_ms_buf, sizeof(read_ms_buf), "%lu", static_cast<unsigned long>(this->params_read_ms_));
  return std::snprintf(out, cap,
                       "\"radar_engineering\":{\"supported\":true,\"active\":%s,\"state\":\"%s\",\"last_error\":%s,"
                       "\"updated_ms\":%lu},\"radar_params\":{\"supported\":true,\"model\":\"ld2412\",\"state\":\"%s\","
                       "\"read_ms\":%s,\"last_error\":%s,\"values\":%s}",
                       (this->eng_state_ == EngState::kOn) ? "true" : "false", es, eng_err,
                       static_cast<unsigned long>(this->eng_updated_ms_), ps, read_ms_buf, p_err, vals);
}

bool ld2412Component::mwcp_radar_sync_thresholds(mwcp_host::RadarView *view) const {
  if (!view)
    return false;
  view->has_engineering_mode = true;
  if (this->eng_state_ != EngState::kOn)
    view->engineering_active = false;
  if (!this->params_loaded_)
    return false;
  view->has_gate_threshold = true;
  view->threshold_n = TOTAL_GATES;
  view->threshold_ms = this->params_read_ms_;
  for (uint8_t i = 0; i < TOTAL_GATES; i++) {
    view->gate_move_th[i] = this->params_.move_sens[i];
    view->gate_still_th[i] = this->params_.still_sens[i];
  }
  return true;
}

void ld2412Component::inject_mock_data(const std::string &data) {
  if (data == std::string("0") || data == std::string("reset")) {
    this->mock_active_until_ = 0;
    return;
  }
  this->mock_active_until_ = millis() + 10000;
  for (size_t i = 0; i < data.length(); i += 2) {
    while (i < data.length() && data[i] == ' ')
      i++;
    if (i + 1 >= data.length())
      break;
    std::string byteString = data.substr(i, 2);
    uint8_t byte = (uint8_t) strtol(byteString.c_str(), nullptr, 16);
    this->readline_(byte);
  }
}

}  // namespace ld2412
}  // namespace esphome
