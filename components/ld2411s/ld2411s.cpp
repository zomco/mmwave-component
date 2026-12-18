#include "ld2411s.h"
#include "esphome/core/log.h"

#include <cstdio>
#include <cstring>

namespace esphome {
namespace ld2411s {

static const char *const TAG = "ld2411s";

static constexpr uint16_t CMD_ENABLE_CFG = 0x00FF;
static constexpr uint16_t CMD_END_CFG = 0x00FE;
static constexpr uint16_t CMD_FW_VERSION = 0x00A0;
static constexpr uint16_t CMD_ACK_ENABLE = 0x01FF;
static constexpr uint16_t CMD_ACK_END = 0x01FE;
static constexpr uint16_t CMD_ACK_FW_VERSION = 0x01A0;
static constexpr uint32_t BOOT_READY_TIMEOUT_MS = 1200;
static constexpr uint32_t BOOT_ACK_TIMEOUT_MS = 800;
static constexpr uint32_t BOOT_CLEANUP_TIMEOUT_MS = 600;
static constexpr uint8_t BOOT_MAX_TRIES = 3;

void LD2411SComponent::set_radar_firmware_version_(const char *version) {
  const char *next = version != nullptr ? version : "";
  if (std::strcmp(this->radar_fw_version_, next) == 0)
    return;
  std::snprintf(this->radar_fw_version_, sizeof(this->radar_fw_version_), "%s", next);
  this->radar_fw_rev_++;
}

void LD2411SComponent::setup() {
  ESP_LOGCONFIG(TAG, "Setting up LD2411S...");
  this->rx_buffer_.clear();
  this->data_state_ = DataState::IDLE;
  this->cmd_state_ = CmdState::IDLE;
  this->cmd_data_len_ = 0;
  this->cmd_data_idx_ = 0;
  this->data_frame_seen_ = false;
  this->boot_ack_seen_ = false;
  this->boot_ack_word_ = 0;
  this->boot_ack_ok_ = false;
  this->boot_tries_ = 0;
  this->boot_started_ms_ = millis();
  this->boot_deadline_ms_ = this->boot_started_ms_ + BOOT_READY_TIMEOUT_MS;
  this->boot_phase_ = BootPhase::kWaitReady;
  this->set_radar_firmware_version_("");
}

void LD2411SComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "LD2411S:");
  LOG_SENSOR("  ", "Distance", this->distance_sensor_);
  LOG_BINARY_SENSOR("  ", "Presence", this->presence_sensor_);
  LOG_BINARY_SENSOR("  ", "Moving Target", this->moving_target_sensor_);
  LOG_BINARY_SENSOR("  ", "Micro Target", this->micro_target_sensor_);
  LOG_SENSOR("  ", "Room X", this->room_x_);
  LOG_SENSOR("  ", "Room Y", this->room_y_);
  LOG_SENSOR("  ", "Room Z", this->room_z_);
  LOG_BINARY_SENSOR("  ", "In Boundary", this->in_boundary_sensor_);

  ESP_LOGCONFIG(TAG, "  Calibration:");
  ESP_LOGCONFIG(TAG, "    Radar pos:   X=%.1f cm  Y=%.1f cm  H=%.1f cm", cal_.radar_x, cal_.radar_y, cal_.radar_z);
  ESP_LOGCONFIG(TAG, "    Orientation: Yaw=%.1f°  Pitch=%.1f°  Roll=%.1f°", cal_.yaw, cal_.pitch, cal_.roll);
  ESP_LOGCONFIG(TAG, "    Distance gate: %.1f - %.1f cm (0 = off)", cal_.distance_min, cal_.distance_max);
}

void LD2411SComponent::loop() {
  uint32_t now = millis();

  // Presence watchdog - clear presence if no data for 1000ms (skip while config mode mutes stream).
  if (!this->is_config_busy_() && now >= this->mock_active_until_ && now - this->last_rx_ms_ > 1000) {
    if (this->presence_sensor_ != nullptr && this->presence_sensor_->state) {
      this->presence_sensor_->publish_state(false);
    }
    if (this->moving_target_sensor_ != nullptr && this->moving_target_sensor_->state) {
      this->moving_target_sensor_->publish_state(false);
    }
    if (this->micro_target_sensor_ != nullptr && this->micro_target_sensor_->state) {
      this->micro_target_sensor_->publish_state(false);
    }
    this->areas_.update_bands(false, false, 0.f, 0.f, now);
    this->publish_areas_();
    if (this->last_rx_ms_ != 0 && !this->link_expired_sent_) {
      this->link_expired_sent_ = true;
      mwcp_host::MwcpSample expired;
      expired.sample_ms = now;
      expired.link_expired = true;
      this->emit_mwcp_(expired);
    }
  }

  while (this->available()) {
    uint8_t byte;
    this->read_byte(&byte);

    if (now < this->mock_active_until_)
      continue;

    this->process_byte_(byte);
  }
  this->service_boot_(millis());
}

void LD2411SComponent::send_cmd_(uint16_t cmd_word, const uint8_t *data, uint16_t len) {
  const uint16_t total_len = static_cast<uint16_t>(2 + len);
  this->write_byte(0xFD);
  this->write_byte(0xFC);
  this->write_byte(0xFB);
  this->write_byte(0xFA);
  this->write_byte(static_cast<uint8_t>(total_len & 0xFF));
  this->write_byte(static_cast<uint8_t>(total_len >> 8));
  this->write_byte(static_cast<uint8_t>(cmd_word & 0xFF));
  this->write_byte(static_cast<uint8_t>(cmd_word >> 8));
  if (data != nullptr && len > 0)
    this->write_array(data, len);
  this->write_byte(0x04);
  this->write_byte(0x03);
  this->write_byte(0x02);
  this->write_byte(0x01);
}

void LD2411SComponent::start_cleanup_(uint32_t now) {
  this->send_cmd_(CMD_END_CFG, nullptr, 0);
  this->boot_ack_seen_ = false;
  this->boot_deadline_ms_ = now + BOOT_CLEANUP_TIMEOUT_MS;
  this->boot_phase_ = BootPhase::kWaitCleanup;
}

void LD2411SComponent::service_boot_(uint32_t now) {
  if (this->boot_phase_ == BootPhase::kIdle || this->boot_phase_ == BootPhase::kDone ||
      this->boot_phase_ == BootPhase::kFailed)
    return;

  if (this->boot_phase_ == BootPhase::kWaitReady) {
    if (!this->data_frame_seen_ && static_cast<int32_t>(now - this->boot_deadline_ms_) < 0)
      return;
    const uint8_t enable_val[2] = {0x01, 0x00};
    this->boot_tries_++;
    this->boot_ack_seen_ = false;
    this->send_cmd_(CMD_ENABLE_CFG, enable_val, sizeof(enable_val));
    this->boot_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
    this->boot_phase_ = BootPhase::kWaitEnable;
    return;
  }

  if (this->boot_phase_ == BootPhase::kWaitCleanup) {
    if ((this->boot_ack_seen_ && this->boot_ack_word_ == CMD_ACK_END) ||
        static_cast<int32_t>(now - this->boot_deadline_ms_) >= 0) {
      if (this->last_rx_ms_ != 0)
        this->last_rx_ms_ = now;
      this->boot_phase_ = BootPhase::kFailed;
    }
    return;
  }

  if (static_cast<int32_t>(now - this->boot_deadline_ms_) >= 0) {
    if (this->boot_tries_ < BOOT_MAX_TRIES &&
        (this->boot_phase_ == BootPhase::kWaitEnable || this->boot_phase_ == BootPhase::kWaitFirmware)) {
      const uint16_t cmd = this->boot_phase_ == BootPhase::kWaitEnable ? CMD_ENABLE_CFG : CMD_FW_VERSION;
      const uint8_t enable_val[2] = {0x01, 0x00};
      this->boot_tries_++;
      this->boot_ack_seen_ = false;
      this->send_cmd_(cmd, cmd == CMD_ENABLE_CFG ? enable_val : nullptr,
                      cmd == CMD_ENABLE_CFG ? sizeof(enable_val) : 0);
      this->boot_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
      return;
    }
    if (this->boot_phase_ == BootPhase::kWaitEnd) {
      if (this->last_rx_ms_ != 0)
        this->last_rx_ms_ = now;
      this->boot_phase_ = BootPhase::kFailed;
    } else {
      this->start_cleanup_(now);
    }
    return;
  }

  if (!this->boot_ack_seen_)
    return;

  const uint16_t expect = this->boot_phase_ == BootPhase::kWaitEnable
                              ? CMD_ACK_ENABLE
                              : (this->boot_phase_ == BootPhase::kWaitFirmware ? CMD_ACK_FW_VERSION : CMD_ACK_END);
  if (this->boot_ack_word_ != expect)
    return;
  this->boot_ack_seen_ = false;

  if (!this->boot_ack_ok_) {
    if (this->boot_phase_ == BootPhase::kWaitEnd) {
      if (this->last_rx_ms_ != 0)
        this->last_rx_ms_ = now;
      this->boot_phase_ = BootPhase::kFailed;
    } else {
      this->start_cleanup_(now);
    }
    return;
  }

  if (this->boot_phase_ == BootPhase::kWaitEnable) {
    this->boot_tries_ = 1;
    this->send_cmd_(CMD_FW_VERSION, nullptr, 0);
    this->boot_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
    this->boot_phase_ = BootPhase::kWaitFirmware;
  } else if (this->boot_phase_ == BootPhase::kWaitFirmware) {
    this->boot_tries_ = 1;
    this->send_cmd_(CMD_END_CFG, nullptr, 0);
    this->boot_deadline_ms_ = now + BOOT_ACK_TIMEOUT_MS;
    this->boot_phase_ = BootPhase::kWaitEnd;
  } else if (this->boot_phase_ == BootPhase::kWaitEnd) {
    if (this->last_rx_ms_ != 0)
      this->last_rx_ms_ = now;
    this->boot_phase_ = BootPhase::kDone;
  }
}

void LD2411SComponent::handle_cmd_frame_() {
  if (this->cmd_data_len_ < 4 || this->cmd_buf_[1] != 0x01) {
    ESP_LOGW(TAG, "Invalid LD2411S cmd ACK framing (len=%u)", static_cast<unsigned>(this->cmd_data_len_));
    return;
  }
  const uint16_t ack_word = static_cast<uint16_t>(this->cmd_buf_[0]) | (static_cast<uint16_t>(this->cmd_buf_[1]) << 8);
  const uint16_t status = static_cast<uint16_t>(this->cmd_buf_[2]) | (static_cast<uint16_t>(this->cmd_buf_[3]) << 8);
  bool ok = (status == 0);
  if (ack_word == CMD_ACK_FW_VERSION) {
    // Manual V1.01 1.5.5: 2B ack(A0 01) + 2B status(00 00) + 2B fw_type(00 01) +
    // 2B major(07 01) + 4B minor(16 15 09 22) -> V1.07.22091615 (12 bytes total).
    if (ok && this->cmd_data_len_ == 12) {
      char version[sizeof(this->radar_fw_version_)]{};
      if (mmwave_host::format_hilink_fw_bcd(version, sizeof(version), this->cmd_buf_[7], this->cmd_buf_[6],
                                            this->cmd_buf_[11], this->cmd_buf_[10], this->cmd_buf_[9],
                                            this->cmd_buf_[8])) {
        this->set_radar_firmware_version_(version);
        ESP_LOGI(TAG, "Radar firmware: %s", this->radar_fw_version_);
      } else {
        ok = false;
      }
    } else {
      ESP_LOGW(TAG, "Invalid firmware ACK: status=%u len=%u", static_cast<unsigned>(status),
               static_cast<unsigned>(this->cmd_data_len_));
      ok = false;
    }
  }
  this->boot_ack_seen_ = true;
  this->boot_ack_word_ = ack_word;
  this->boot_ack_ok_ = ok;
}

void LD2411SComponent::process_byte_(uint8_t byte) {
  this->rx_buffer_.push_back(byte);

  if (this->data_state_ == DataState::IDLE) {
    if (this->rx_buffer_.size() == 2) {
      if (this->rx_buffer_[0] == 0xAA && this->rx_buffer_[1] == 0xAA) {
        this->data_state_ = DataState::READ_DATA;
      } else {
        this->rx_buffer_.erase(this->rx_buffer_.begin());
      }
    }
  } else if (this->data_state_ == DataState::READ_DATA) {
    if (this->rx_buffer_.size() == 7) {
      if (this->rx_buffer_[5] == 0x55 && this->rx_buffer_[6] == 0x55) {
        this->process_packet_();
      } else {
        ESP_LOGW(TAG, "Invalid packet tail");
      }
      this->rx_buffer_.clear();
      this->data_state_ = DataState::IDLE;
    }
  }

  switch (this->cmd_state_) {
    case CmdState::IDLE:
      if (byte == 0xFD)
        this->cmd_state_ = CmdState::HDR2;
      break;
    case CmdState::HDR2:
      this->cmd_state_ = (byte == 0xFC) ? CmdState::HDR3 : (byte == 0xFD ? CmdState::HDR2 : CmdState::IDLE);
      break;
    case CmdState::HDR3:
      this->cmd_state_ = (byte == 0xFB) ? CmdState::HDR4 : (byte == 0xFD ? CmdState::HDR2 : CmdState::IDLE);
      break;
    case CmdState::HDR4:
      this->cmd_state_ = (byte == 0xFA) ? CmdState::LEN_L : (byte == 0xFD ? CmdState::HDR2 : CmdState::IDLE);
      break;
    case CmdState::LEN_L:
      this->cmd_data_len_ = byte;
      this->cmd_state_ = CmdState::LEN_H;
      break;
    case CmdState::LEN_H:
      this->cmd_data_len_ |= static_cast<uint16_t>(byte) << 8;
      if (this->cmd_data_len_ < 2 || this->cmd_data_len_ > CMD_MAX_DATA_LEN) {
        this->cmd_state_ = CmdState::IDLE;
      } else {
        this->cmd_data_idx_ = 0;
        this->cmd_state_ = CmdState::DATA;
      }
      break;
    case CmdState::DATA:
      this->cmd_buf_[this->cmd_data_idx_++] = byte;
      if (this->cmd_data_idx_ >= this->cmd_data_len_)
        this->cmd_state_ = CmdState::TAIL1;
      break;
    case CmdState::TAIL1:
      this->cmd_state_ = (byte == 0x04) ? CmdState::TAIL2 : CmdState::IDLE;
      break;
    case CmdState::TAIL2:
      this->cmd_state_ = (byte == 0x03) ? CmdState::TAIL3 : CmdState::IDLE;
      break;
    case CmdState::TAIL3:
      this->cmd_state_ = (byte == 0x02) ? CmdState::TAIL4 : CmdState::IDLE;
      break;
    case CmdState::TAIL4:
      if (byte == 0x01)
        this->handle_cmd_frame_();
      this->cmd_state_ = CmdState::IDLE;
      break;
  }
}

void LD2411SComponent::process_packet_() {
  this->last_rx_ms_ = millis();
  this->data_frame_seen_ = true;

  uint8_t type = this->rx_buffer_[2];
  uint16_t dist_cm = this->rx_buffer_[3] | (this->rx_buffer_[4] << 8);

  uint32_t now_ms = millis();
  const bool detected = (type != 0x00);
  const bool distance_known = detected && dist_cm > 0;
  const auto pos = Transform1D::transform(static_cast<float>(dist_cm), this->cal_);
  const float range_cm = distance_known ? static_cast<float>(dist_cm) : 0.f;
  const float speed = (type == 0x01) ? 999.f : 0.f;
  if (!detected || distance_known)
    this->areas_.update_bands(distance_known, pos.in_boundary, range_cm, speed, now_ms);
  {
    mwcp_host::MwcpSample sample;
    sample.sample_ms = now_ms;
    sample.has_presence = true;
    sample.presence = type == 0x01 || type == 0x02;
    sample.has_motion = type <= 0x02;
    sample.motion_state = type <= 0x02 ? type : 0;
    if (sample.presence && distance_known) {
      sample.has_distance = true;
      sample.distance_cm = dist_cm;
      sample.target_count = 1;
      auto &slot = sample.targets[0];
      slot.slot = 0;
      slot.range = true;
      slot.range_cm = dist_cm;
    }
    sample.has_enhanced = true;
    sample.enhanced_presence =
        (this->boundary_gates_presence_ && distance_known) ? (detected && pos.in_boundary) : detected;
    if (!detected || distance_known)
      mwcp_host::note_band_areas(sample, this->areas_);
    else
      mwcp_host::note_band_areas_unknown(sample, this->areas_);
    this->link_expired_sent_ = false;
    this->emit_mwcp_(sample);
  }
  if (now_ms - this->last_publish_ms_ < 1000) {
    return;
  }
  this->last_publish_ms_ = now_ms;

  bool is_present = (type != 0x00);
  bool is_moving = (type == 0x01);
  bool is_micro = (type == 0x02);

  if (this->room_x_ != nullptr)
    this->room_x_->publish_state(is_present ? pos.room_x : NAN);
  if (this->room_y_ != nullptr)
    this->room_y_->publish_state(is_present ? pos.room_y : NAN);
  if (this->room_z_ != nullptr)
    this->room_z_->publish_state(is_present ? pos.room_z : NAN);

  const bool in_boundary = is_present && pos.in_boundary;
  if (this->in_boundary_sensor_ != nullptr &&
      (!this->in_boundary_sensor_->has_state() || this->in_boundary_sensor_->state != in_boundary)) {
    this->in_boundary_sensor_->publish_state(in_boundary);
  }

  // 边界门控：距离门之外的目标默认不计入 presence
  if (this->boundary_gates_presence_ && distance_known && !pos.in_boundary) {
    is_present = false;
    is_moving = false;
    is_micro = false;
  }

  if (this->presence_sensor_ != nullptr &&
      (!this->presence_sensor_->has_state() || this->presence_sensor_->state != is_present)) {
    this->presence_sensor_->publish_state(is_present);
  }
  if (this->moving_target_sensor_ != nullptr &&
      (!this->moving_target_sensor_->has_state() || this->moving_target_sensor_->state != is_moving)) {
    this->moving_target_sensor_->publish_state(is_moving);
  }
  if (this->micro_target_sensor_ != nullptr &&
      (!this->micro_target_sensor_->has_state() || this->micro_target_sensor_->state != is_micro)) {
    this->micro_target_sensor_->publish_state(is_micro);
  }

  if (this->distance_sensor_ != nullptr) {
    this->distance_sensor_->publish_state(dist_cm);
  }

  if (!detected || distance_known)
    this->publish_areas_();
}

void LD2411SComponent::publish_areas_() {
  for (uint8_t i = 0; i < mmwave_area::Occupancy::kAreas; i++) {
    if (area_occupied_[i] == nullptr)
      continue;
    const bool on = areas_.occupied(i);
    if (!area_occupied_[i]->has_state() || area_occupied_[i]->state != on)
      area_occupied_[i]->publish_state(on);
  }
}

}  // namespace ld2411s
}  // namespace esphome

void esphome::ld2411s::LD2411SComponent::inject_mock_data(std::string data) {
  if (data == "0" || data == "reset") {
    this->mock_active_until_ = 0;
    this->rx_buffer_.clear();
    this->data_state_ = DataState::IDLE;
    ESP_LOGI(TAG, "Mock data mode disabled");
    return;
  }

  this->mock_active_until_ = millis() + 10000;

  std::vector<uint8_t> mock_bytes;
  for (size_t i = 0; i < data.length(); i += 2) {
    std::string byteString = data.substr(i, 2);
    uint8_t byte = (uint8_t) strtol(byteString.c_str(), NULL, 16);
    mock_bytes.push_back(byte);
  }

  for (uint8_t byte : mock_bytes) {
    this->process_byte_(byte);
  }
}
