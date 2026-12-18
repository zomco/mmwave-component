#include "r60abd1.h"
#include "presence_sample.h"
#include "esphome/core/log.h"

#include <cstdio>
#include <cstring>

namespace esphome {
namespace r60abd1 {

static constexpr uint32_t kQueryFirmwareDelayMs = 600;

void R60ABD1Component::set_radar_firmware_version_(const char *version) {
  const char *next = version != nullptr ? version : "";
  if (std::strcmp(this->radar_fw_version_, next) == 0)
    return;
  std::snprintf(this->radar_fw_version_, sizeof(this->radar_fw_version_), "%s", next);
  this->radar_fw_rev_++;
}

static const char *const TAG = "r60abd1";

// ═══════════════════════════════════════════════════════════════════════════
// 生命周期
// ═══════════════════════════════════════════════════════════════════════════

void R60ABD1Component::setup() {
  ESP_LOGCONFIG(TAG, "R60ABD1 setup...");
  this->boot_ms_ = millis();
  this->init_ms_ = 0;
  this->last_fw_query_ms_ = 0;
  this->fw_query_attempts_ = 0;
  this->set_radar_firmware_version_("");
  // 查询初始化状态；收到 0x05/0x01 后再发启用命令，避免模组未就绪时丢命令
  query_init_state();
}

void R60ABD1Component::loop() {
  while (available()) {
    const uint8_t byte = read();
    probe_stats_.note_uart_byte();
    last_rx_ms_ = millis();
    if (millis() < this->mock_active_until_) {
      continue;
    }
    process_byte_(byte);
  }

  // MWCP-enabled builds refresh presence even without a connected USB client.
  uint32_t now = millis();
  presence_refresh_.initialized = initialized_;
  presence_refresh_.wanted = host_observer_ != nullptr;
  presence_refresh_.applying = host_applying_;
  if (presence_refresh_poll(presence_refresh_, now) == kPresenceRefreshSend)
    query_presence();
  // Bounded fallback firmware query (manual V3.4 §8.2: 0x02 0xA4 0x0F).
  // Stops once a valid firmware version arrives or after 3 attempts.
  if (this->radar_fw_version_[0] == '\0' && this->fw_query_attempts_ < 3 && !this->host_applying_) {
    const bool ready = this->initialized_ ? (now - this->init_ms_ >= 1200) : (now - this->boot_ms_ >= 1500);
    if (ready && (this->last_fw_query_ms_ == 0 || now - this->last_fw_query_ms_ >= 2000)) {
      this->fw_query_attempts_++;
      this->last_fw_query_ms_ = now;
      this->query_firmware_version();
    }
  }
  // Presence watchdog - clear presence if no data for 1000ms.
  if (now - this->last_rx_ms_ > 1000) {
    if (this->presence_sensor_ != nullptr && this->presence_sensor_->state) {
      this->presence_sensor_->publish_state(false);
    }
  }
}

void R60ABD1Component::dump_config() {
  ESP_LOGCONFIG(TAG, "R60ABD1:");
  ESP_LOGCONFIG(TAG, "  Radar pos:   X=%.1f cm  Y=%.1f cm  Z=%.1f cm", cal_.radar_x, cal_.radar_y, cal_.radar_z);
  ESP_LOGCONFIG(TAG, "  Orientation: Yaw=%.1f°  Pitch=%.1f°  Roll=%.1f°", cal_.yaw, cal_.pitch, cal_.roll);
  ESP_LOGCONFIG(TAG, "  Polygon pts: %u", (unsigned) cal_.polygon.size());
  LOG_BINARY_SENSOR("  ", "Presence", presence_sensor_);
  LOG_SENSOR("  ", "Motion State", motion_sensor_);
  LOG_SENSOR("  ", "Body Movement", body_movement_);
  LOG_SENSOR("  ", "Body Distance", body_distance_);
  LOG_SENSOR("  ", "Raw X", raw_x_);
  LOG_SENSOR("  ", "Raw Y", raw_y_);
  LOG_SENSOR("  ", "Raw Z", raw_z_);
  LOG_SENSOR("  ", "Room X", room_x_);
  LOG_SENSOR("  ", "Room Y", room_y_);
  LOG_SENSOR("  ", "Height Floor", room_z_);
  LOG_BINARY_SENSOR("  ", "In Boundary", in_boundary_sensor_);
  LOG_SENSOR("  ", "Breath Value", breath_value_);
  LOG_TEXT_SENSOR("  ", "Breath State", breath_state_);
  LOG_SENSOR("  ", "Heart Rate", heart_rate_);
  LOG_BINARY_SENSOR("  ", "In Bed", in_bed_sensor_);
  LOG_TEXT_SENSOR("  ", "Sleep State", sleep_state_);
  LOG_SENSOR("  ", "Awake Duration", awake_duration_);
  LOG_SENSOR("  ", "Light Sleep Duration", light_sleep_dur_);
  LOG_SENSOR("  ", "Deep Sleep Duration", deep_sleep_dur_);
  LOG_SENSOR("  ", "Sleep Score", sleep_score_);
  LOG_TEXT_SENSOR("  ", "Sleep Quality", sleep_quality_);
}

// ═══════════════════════════════════════════════════════════════════════════
// 命令发送
// ═══════════════════════════════════════════════════════════════════════════

/**
 * 帧格式: [0x53][0x59][ctrl][cmd][len_H][len_L][data...][sum][0x54][0x43]
 * 校验码: (0x53+0x59+ctrl+cmd+len_H+len_L+data[0..n-1]) & 0xFF
 */
void R60ABD1Component::send_cmd(uint8_t ctrl, uint8_t cmd, const uint8_t *data, uint16_t len) {
  uint8_t sum =
      FRAME_HDR1 + FRAME_HDR2 + ctrl + cmd + static_cast<uint8_t>(len >> 8) + static_cast<uint8_t>(len & 0xFF);
  for (uint16_t i = 0; i < len; i++)
    sum += data[i];

  write_byte(FRAME_HDR1);
  write_byte(FRAME_HDR2);
  write_byte(ctrl);
  write_byte(cmd);
  write_byte(static_cast<uint8_t>(len >> 8));
  write_byte(static_cast<uint8_t>(len & 0xFF));
  write_array(data, len);
  write_byte(sum);
  write_byte(FRAME_TAIL1);
  write_byte(FRAME_TAIL2);

  ESP_LOGV(TAG, "TX: ctrl=0x%02X cmd=0x%02X len=%u", ctrl, cmd, len);
}

// ═══════════════════════════════════════════════════════════════════════════
// 帧解析状态机
// ═══════════════════════════════════════════════════════════════════════════

void R60ABD1Component::process_byte_(uint8_t byte) {
  switch (parse_state_) {
    case ParseState::IDLE:
      if (byte == FRAME_HDR1) {
        checksum_accum_ = FRAME_HDR1;
        parse_state_ = ParseState::HDR2;
      }
      break;

    case ParseState::HDR2:
      if (byte == FRAME_HDR2) {
        checksum_accum_ += FRAME_HDR2;
        parse_state_ = ParseState::CTRL;
      } else {
        parse_state_ = ParseState::IDLE;
      }
      break;

    case ParseState::CTRL:
      ctrl_ = byte;
      checksum_accum_ += byte;
      parse_state_ = ParseState::CMD;
      break;

    case ParseState::CMD:
      cmd_ = byte;
      checksum_accum_ += byte;
      parse_state_ = ParseState::LEN_H;
      break;

    case ParseState::LEN_H:
      data_len_ = static_cast<uint16_t>(byte) << 8;
      checksum_accum_ += byte;
      parse_state_ = ParseState::LEN_L;
      break;

    case ParseState::LEN_L:
      data_len_ |= byte;
      checksum_accum_ += byte;
      data_idx_ = 0;
      if (data_len_ > MAX_DATA_LEN) {
        ESP_LOGW(TAG, "Frame data too long (%u bytes), discarding", data_len_);
        probe_stats_.note_parse_error();
        parse_state_ = ParseState::IDLE;
      } else {
        parse_state_ = (data_len_ == 0) ? ParseState::CHECKSUM : ParseState::DATA;
      }
      break;

    case ParseState::DATA:
      rx_buf_[data_idx_++] = byte;
      checksum_accum_ += byte;
      if (data_idx_ >= data_len_)
        parse_state_ = ParseState::CHECKSUM;
      break;

    case ParseState::CHECKSUM:
      if (byte == checksum_accum_) {
        parse_state_ = ParseState::TAIL1;
      } else {
        ESP_LOGW(TAG, "Checksum error: got 0x%02X expected 0x%02X", byte, checksum_accum_);
        probe_stats_.note_parse_error();
        parse_state_ = ParseState::IDLE;
      }
      break;

    case ParseState::TAIL1:
      if (byte == FRAME_TAIL1) {
        parse_state_ = ParseState::TAIL2;
      } else {
        probe_stats_.note_parse_error();
        parse_state_ = ParseState::IDLE;
      }
      break;

    case ParseState::TAIL2:
      if (byte == FRAME_TAIL2) {
        dispatch_frame_();
      } else {
        probe_stats_.note_parse_error();
        ESP_LOGW(TAG, "Bad tail2: 0x%02X", byte);
      }
      parse_state_ = ParseState::IDLE;
      break;
  }
}

// ═══════════════════════════════════════════════════════════════════════════
// 帧分发
// ═══════════════════════════════════════════════════════════════════════════

void R60ABD1Component::dispatch_frame_() {
  probe_stats_.note_valid_frame(millis());
  ESP_LOGV(TAG, "RX: ctrl=0x%02X cmd=0x%02X len=%u", ctrl_, cmd_, data_len_);

  switch (ctrl_) {
    case CTRL_HEARTBEAT:
      ESP_LOGV(TAG, "Heartbeat/reset ack, cmd=0x%02X", cmd_);
      break;
    case CTRL_WORK_STATE:
      handle_work_state_frame_();
      break;
    case CTRL_PRESENCE:
      handle_presence_frame_();
      break;
    case CTRL_BREATH:
      handle_breath_frame_();
      break;
    case CTRL_HEART:
      handle_heart_frame_();
      break;
    case CTRL_SLEEP:
      handle_sleep_frame_();
      break;
    case CTRL_PRODUCT:
      if (data_len_ > 0 && data_len_ < MAX_DATA_LEN) {
        rx_buf_[data_len_] = '\0';
        ESP_LOGI(TAG, "Product info (cmd=0x%02X): %s", cmd_, reinterpret_cast<const char *>(rx_buf_));
        // Only cmd=0x04 (proactive upload) and cmd=0xA4 (firmware query) carry
        // firmware version ASCII string (V3.4 §8.1-8.2). 0x01/0x02/0x03 are
        // product model/ID/hardware model and must not overwrite radar firmware.
        if (cmd_ == 0x04 || cmd_ == 0xA4) {
          char version[sizeof(this->radar_fw_version_)]{};
          if (mmwave_host::sanitize_ascii_fw(rx_buf_, data_len_, version, sizeof(version))) {
            this->set_radar_firmware_version_(version);
          }
        }
      }
      break;
    default:
      ESP_LOGV(TAG, "Unhandled ctrl=0x%02X cmd=0x%02X", ctrl_, cmd_);
      break;
  }
}

// ═══════════════════════════════════════════════════════════════════════════
// 各控制字处理
// ═══════════════════════════════════════════════════════════════════════════

// ── 0x05 工作状态 ──────────────────────────────────────────────────────────

void R60ABD1Component::handle_work_state_frame_() {
  if (cmd_ != 0x01 && cmd_ != 0x81)
    return;

  // 0x05 0x01 上报：初始化完成（无数据字节，data_len_=1, data=0x0F 是占位符）
  // 0x05 0x81 回复：data[0]=0x01 已完成, 0x00 未完成
  const bool done = (cmd_ == 0x01) || (cmd_ == 0x81 && data_len_ >= 1 && rx_buf_[0] == 0x01);

  if (done && !initialized_) {
    initialized_ = true;
    this->init_ms_ = millis();
    ESP_LOGI(TAG, "R60ABD1 initialized, enabling all monitoring");

    // 使用非阻塞的 set_timeout 代替 delay，避免阻塞串口接收导致丢包
    this->set_timeout("init_1", kEnablePresenceDelayMs, [this]() { this->enable_presence(); });
    this->set_timeout("init_2", kEnableBreathDelayMs, [this]() { this->enable_breath(); });
    this->set_timeout("init_3", kEnableHeartDelayMs, [this]() { this->enable_heart_rate(); });
    this->set_timeout("init_4", kEnableSleepDelayMs, [this]() { this->enable_sleep(); });
    // One query after enable. Presence is change-only, so a host reboot would
    // otherwise stay unknown until the next transition. MWCP-enabled builds
    // continue with periodic read-only queries in loop(); neither writes NVS.
    this->set_timeout("init_1q", kQueryPresenceDelayMs, [this]() {
      this->query_presence();
      presence_refresh_note_startup(this->presence_refresh_, millis());
    });
    this->set_timeout("init_fw", kQueryFirmwareDelayMs, [this]() {
      if (this->radar_fw_version_[0] == '\0' && this->fw_query_attempts_ < 3 && !this->host_applying_) {
        this->fw_query_attempts_++;
        this->last_fw_query_ms_ = millis();
        this->query_firmware_version();
      }
    });
  }
}

// ── 0x80 人体存在 ──────────────────────────────────────────────────────────

void R60ABD1Component::handle_presence_frame_() {
  if (data_len_ == 0)
    return;

  switch (cmd_) {
    case 0x01:  // 主动上报: 00=无人, 01=有人。只在状态变化时出现。
    case 0x81:  // 查询回复: 同样是 00=无人, 01=有人。其它值不当成有人或无人。
    {
      const PresenceClass cls = classify_presence_report(cmd_, rx_buf_, data_len_);
      if (cls == kPresenceIgnore)
        break;
      last_raw_presence_ = (cls == kPresencePresent);
      presence_refresh_note_sample(presence_refresh_);
      R60HostObservation sample;
      sample.kind = 1;
      sample.presence = last_raw_presence_;
      sample.sample_ms = millis();
      notify_host_(sample);
      ESP_LOGD(TAG, "Presence (raw): %s", last_raw_presence_ ? "YES" : "NO");
      if (!last_raw_presence_) {
        area_sample_.active = false;
        publish_areas_();
      }
      publish_presence_();
    } break;

    case 0x02: {  // 运动状态: 00=无, 01=静止, 02=活跃
      if (data_len_ >= 1) {
        R60HostObservation sample;
        sample.kind = 2;
        sample.motion = rx_buf_[0];
        sample.rate = static_cast<float>(rx_buf_[0]);
        sample.sample_ms = millis();
        notify_host_(sample);
        if (motion_sensor_)
          motion_sensor_->publish_state(static_cast<float>(rx_buf_[0]));
      }
      break;
    }

    case 0x03: {  // 体动幅度: 0-100，1B
      if (data_len_ >= 1) {
        R60HostObservation sample;
        sample.kind = 3;
        sample.body = rx_buf_[0];
        sample.rate = static_cast<float>(rx_buf_[0]);
        sample.sample_ms = millis();
        notify_host_(sample);
        if (body_movement_)
          body_movement_->publish_state(static_cast<float>(rx_buf_[0]));
      }
      break;
    }

    case 0x04: {  // 人体距离: 2B，单位 cm
      if (data_len_ >= 2) {
        const uint16_t dist = (static_cast<uint16_t>(rx_buf_[0]) << 8) | rx_buf_[1];
        R60HostObservation sample;
        sample.kind = 4;
        sample.distance_cm = dist;
        sample.sample_ms = millis();
        notify_host_(sample);
        if (body_distance_)
          body_distance_->publish_state(static_cast<float>(dist));
        ESP_LOGD(TAG, "Distance: %u cm", dist);
      }
      break;
    }

    case 0x05: {  // 人体方位: 6B (2B x, 2B y, 2B z)，15位符号幅值
      if (data_len_ < 6)
        break;
      const int16_t rx = decode_coord(rx_buf_[0], rx_buf_[1]);
      const int16_t ry = decode_coord(rx_buf_[2], rx_buf_[3]);
      const int16_t rz = decode_coord(rx_buf_[4], rx_buf_[5]);
      ESP_LOGD(TAG, "Raw pos: x=%d y=%d z=%d cm", rx, ry, rz);
      probe_stats_.note_target();

      if (raw_x_)
        raw_x_->publish_state(static_cast<float>(rx));
      if (raw_y_)
        raw_y_->publish_state(static_cast<float>(ry));
      if (raw_z_)
        raw_z_->publish_state(static_cast<float>(rz));

      publish_position_(rx, ry, rz);
      break;
    }

    default:
      break;
  }
}

// ── 0x81 呼吸检测 ──────────────────────────────────────────────────────────

void R60ABD1Component::handle_breath_frame_() {
  if (data_len_ == 0)
    return;

  switch (cmd_) {
    case 0x01: {  // 呼吸状态: 01=正常 02=过高 03=过低 04=无
      if (breath_state_) {
        const char *state;
        switch (rx_buf_[0]) {
          case 0x01:
            state = "normal";
            break;
          case 0x02:
            state = "high";
            break;
          case 0x03:
            state = "low";
            break;
          default:
            state = "none";
            break;
        }
        breath_state_->publish_state(state);
        ESP_LOGD(TAG, "Breath state: %s", state);
      }
      break;
    }

    case 0x02:  // 呼吸数值: 0-35 次/min，3s 一次
      if (data_len_ >= 1) {
        R60HostObservation sample;
        sample.kind = 6;
        sample.rate = static_cast<float>(rx_buf_[0]);
        sample.sample_ms = millis();
        notify_host_(sample);
        if (breath_value_)
          breath_value_->publish_state(sample.rate);
        ESP_LOGD(TAG, "Breath rate: %u /min", rx_buf_[0]);
      }
      break;

    case 0x05:  // 呼吸波形: 5B（真实值+128），1s 一次
      ESP_LOGV(TAG, "Breath waveform: %d %d %d %d %d", rx_buf_[0] - 128, rx_buf_[1] - 128, rx_buf_[2] - 128,
               rx_buf_[3] - 128, rx_buf_[4] - 128);
      break;

    default:
      break;
  }
}

// ── 0x85 心率监测 ──────────────────────────────────────────────────────────

void R60ABD1Component::handle_heart_frame_() {
  if (data_len_ == 0)
    return;

  switch (cmd_) {
    case 0x02:  // 心率数值: 60-120 bpm，3s 一次
      if (data_len_ >= 1) {
        R60HostObservation sample;
        sample.kind = 7;
        sample.rate = static_cast<float>(rx_buf_[0]);
        sample.sample_ms = millis();
        notify_host_(sample);
        if (heart_rate_)
          heart_rate_->publish_state(sample.rate);
        ESP_LOGD(TAG, "Heart rate: %u bpm", rx_buf_[0]);
      }
      break;

    case 0x05:  // 心率波形: 5B（中轴线 128），1s 一次
      ESP_LOGV(TAG, "Heart waveform: %d %d %d %d %d", rx_buf_[0] - 128, rx_buf_[1] - 128, rx_buf_[2] - 128,
               rx_buf_[3] - 128, rx_buf_[4] - 128);
      break;

    default:
      break;
  }
}

// ── 0x84 睡眠监测 ──────────────────────────────────────────────────────────

void R60ABD1Component::handle_sleep_frame_() {
  if (data_len_ == 0)
    return;

  switch (cmd_) {
    case 0x01: {  // 入床/离床: 0x00=离床, 0x01=入床, 0x02=无
      if (in_bed_sensor_) {
        const bool in_bed = (rx_buf_[0] == 0x01);
        in_bed_sensor_->publish_state(in_bed);
        ESP_LOGD(TAG, "In bed: %s", in_bed ? "YES" : "NO");
      }
      break;
    }

    case 0x02: {  // 睡眠状态: 0x00=深睡, 0x01=浅睡, 0x02=清醒, 0x03=无
      // 每 10min 上报一次
      if (sleep_state_) {
        const char *s;
        switch (rx_buf_[0]) {
          case 0x00:
            s = "deep";
            break;
          case 0x01:
            s = "light";
            break;
          case 0x02:
            s = "awake";
            break;
          default:
            s = "none";
            break;
        }
        sleep_state_->publish_state(s);
        R60HostObservation sample;
        sample.kind = 9;
        sample.rate = static_cast<float>(rx_buf_[0] <= 3 ? rx_buf_[0] : 3);
        sample.sample_ms = millis();
        notify_host_(sample);
        ESP_LOGD(TAG, "Sleep state: %s", s);
      }
      break;
    }

    case 0x03:  // 清醒时长: 2B，单位分钟
      if (awake_duration_ && data_len_ >= 2) {
        const uint16_t min = (static_cast<uint16_t>(rx_buf_[0]) << 8) | rx_buf_[1];
        awake_duration_->publish_state(static_cast<float>(min));
      }
      break;

    case 0x04:  // 浅睡时长: 2B
      if (light_sleep_dur_ && data_len_ >= 2) {
        const uint16_t min = (static_cast<uint16_t>(rx_buf_[0]) << 8) | rx_buf_[1];
        light_sleep_dur_->publish_state(static_cast<float>(min));
      }
      break;

    case 0x05:  // 深睡时长: 2B
      if (deep_sleep_dur_ && data_len_ >= 2) {
        const uint16_t min = (static_cast<uint16_t>(rx_buf_[0]) << 8) | rx_buf_[1];
        deep_sleep_dur_->publish_state(static_cast<float>(min));
      }
      break;

    case 0x06:  // 睡眠质量评分: 0-100，睡眠结束时上报
      if (sleep_score_ && data_len_ >= 1) {
        sleep_score_->publish_state(static_cast<float>(rx_buf_[0]));
        ESP_LOGD(TAG, "Sleep score: %u", rx_buf_[0]);
      }
      break;

    case 0x0C: {  // 睡眠综合状态: 8B，每 10min 上报一次
      // byte0: 存在(1=有人,0=无人)
      // byte1: 睡眠状态(3=离床,2=清醒,1=浅睡,0=深睡)
      // byte2: 10min 平均呼吸  byte3: 10min 平均心跳
      // byte4: 翻身次数       byte5: 大幅体动占比
      // byte6: 小幅体动占比   byte7: 呼吸暂停(暂无)
      if (data_len_ < 8)
        break;
      ESP_LOGD(TAG,
               "Sleep summary: present=%u state=%u "
               "avg_br=%u avg_hr=%u turns=%u",
               rx_buf_[0], rx_buf_[1], rx_buf_[2], rx_buf_[3], rx_buf_[4]);
      // 注意：不更新 breath_value_ / heart_rate_，避免用 10min 平均值覆盖实时值。
      //       如需单独实体记录睡眠平均值，在 YAML 中添加对应 sensor 并扩展此处。
      break;
    }

    case 0x0D: {  // 睡眠质量分析: 12B，睡眠过程结束时上报
      if (data_len_ < 12)
        break;
      // byte0: 评分  byte1-2: 总时长(min)
      // byte3: 清醒%  byte4: 浅睡%  byte5: 深睡%
      // byte6: 离床时长  byte7: 离床次数  byte8: 翻身次数
      // byte9: 平均呼吸  byte10: 平均心率  byte11: 呼吸暂停(暂无)
      if (sleep_score_)
        sleep_score_->publish_state(static_cast<float>(rx_buf_[0]));
      const uint16_t total_min = (static_cast<uint16_t>(rx_buf_[1]) << 8) | rx_buf_[2];
      ESP_LOGI(TAG,
               "Sleep analysis: score=%u total=%u min "
               "awake=%u%% light=%u%% deep=%u%%",
               rx_buf_[0], total_min, rx_buf_[3], rx_buf_[4], rx_buf_[5]);
      break;
    }

    case 0x0E: {  // 睡眠异常
      const char *abnormal;
      switch (rx_buf_[0]) {
        case 0x00:
          abnormal = "sleep_too_short";
          break;
        case 0x01:
          abnormal = "sleep_too_long";
          break;
        case 0x02:
          abnormal = "absent_during_sleep";
          break;
        default:
          abnormal = "none";
          break;
      }
      ESP_LOGW(TAG, "Sleep anomaly: %s", abnormal);
      break;
    }

    case 0x10: {  // 睡眠质量评级: 00=无, 01=良好, 02=一般, 03=较差
      if (sleep_quality_) {
        const char *q;
        switch (rx_buf_[0]) {
          case 0x01:
            q = "good";
            break;
          case 0x02:
            q = "fair";
            break;
          case 0x03:
            q = "poor";
            break;
          default:
            q = "none";
            break;
        }
        sleep_quality_->publish_state(q);
        ESP_LOGD(TAG, "Sleep quality: %s", q);
      }
      break;
    }

    case 0x11:  // 异常挣扎: 00=无, 01=正常, 02=异常
      ESP_LOGD(TAG, "Struggle state: 0x%02X", rx_buf_[0]);
      break;

    case 0x12:  // 无人计时: 00=无, 01=正常, 02=异常
      ESP_LOGD(TAG, "Absence timer: 0x%02X", rx_buf_[0]);
      break;

    default:
      break;
  }
}

// ═══════════════════════════════════════════════════════════════════════════
// 坐标变换 & 发布
// ═══════════════════════════════════════════════════════════════════════════

void R60ABD1Component::publish_presence_() {
  if (presence_sensor_ == nullptr)
    return;

  // 雷达报告有人，且（未启用边界门控 或 最近一次坐标落在多边形内）
  const bool present = last_raw_presence_ && (!boundary_gates_presence_ || last_in_boundary_);

  if (!presence_sensor_->has_state() || presence_sensor_->state != present) {
    presence_sensor_->publish_state(present);
    ESP_LOGD(TAG, "Presence: %s%s", present ? "YES" : "NO",
             (last_raw_presence_ && !present) ? " (gated by boundary)" : "");
  }
}

void R60ABD1Component::publish_position_(int16_t rx, int16_t ry, int16_t rz) {
  uint32_t now_ms = millis();
  const auto res = apply(static_cast<float>(rx), static_cast<float>(ry), static_cast<float>(rz), cal_);
  R60HostObservation sample;
  sample.kind = 5;
  sample.local_x = rx;
  sample.local_y = ry;
  sample.local_z = rz;
  sample.room_x = res.room.x;
  sample.room_y = res.room.y;
  sample.in_boundary = res.in_boundary;
  sample.presence = last_raw_presence_;
  sample.sample_ms = now_ms;
  notify_host_(sample);
  if (now_ms - this->last_publish_ms_ < 1000)
    return;
  this->last_publish_ms_ = now_ms;

  if (room_x_)
    room_x_->publish_state(res.room.x);
  if (room_y_)
    room_y_->publish_state(res.room.y);
  if (room_z_)
    room_z_->publish_state(res.room_z);
  if (in_boundary_sensor_)
    in_boundary_sensor_->publish_state(res.in_boundary);

  // 原子帧发布的是雷达局部坐标，不是变换后的房间坐标：融合后端持有每台
  // 雷达自己的标定，会各自做变换。
  publish_target_frame_(rx, ry, rz);

  // 坐标帧更新了边界判定，重新计算 presence（隔墙鬼影不应算有人）
  last_in_boundary_ = res.in_boundary;
  area_sample_ = {last_raw_presence_, res.in_boundary, res.room.x, res.room.y, 0.f};
  publish_areas_();
  publish_presence_();

  ESP_LOGD(TAG, "Room: x=%.1f y=%.1f z=%.1f cm  [%s]", res.room.x, res.room.y, res.room_z,
           res.in_boundary ? "inside" : "OUTSIDE");
}

void R60ABD1Component::publish_areas_() {
  areas_.update(&area_sample_, 1, millis());
  for (uint8_t i = 0; i < mmwave_area::Occupancy::kAreas; i++) {
    if (area_occupied_[i] == nullptr)
      continue;
    const bool on = areas_.occupied(i);
    if (!area_occupied_[i]->has_state() || area_occupied_[i]->state != on)
      area_occupied_[i]->publish_state(on);
  }
  R60HostObservation sample;
  sample.kind = 10;
  sample.distance_cm =
      static_cast<uint16_t>((areas_.occupied(0) ? 1 : 0) | (areas_.occupied(1) ? 2 : 0) | (areas_.occupied(2) ? 4 : 0));
  sample.has_area_ready = true;
  sample.area_ready = areas_.ready_mask();
  sample.sample_ms = millis();
  notify_host_(sample);
}

/**
 * 发布 v1 原子目标帧（多雷达融合入口）
 *
 * 与 LD2450 系列共用同一个信封：
 *   {"v":1,"f":<帧序号>,"ts":<开机毫秒>,"t":[[x,y,z,speed], ...]}
 *
 * R60ABD1 是单目标三维雷达且不上报速度，因此固定一个四元组、speed 记 0。
 * 必须用四元组而不是三元组：解析端把三元组读作 [x, y, speed]，
 * 那样 z 会被当成速度。
 *
 * 单位为 cm，与 apply() 接收的局部坐标一致。
 */
void R60ABD1Component::publish_target_frame_(int16_t rx, int16_t ry, int16_t rz) {
  if (target_frame_ == nullptr)
    return;

  char payload[96];
  const int written =
      snprintf(payload, sizeof(payload), "{\"v\":1,\"f\":%lu,\"ts\":%lu,\"t\":[[%d,%d,%d,0]]}",
               static_cast<unsigned long>(++frame_id_), static_cast<unsigned long>(millis()), rx, ry, rz);
  if (written < 0 || static_cast<size_t>(written) >= sizeof(payload)) {
    ESP_LOGW(TAG, "Atomic target frame exceeded payload buffer");
    return;
  }
  target_frame_->publish_state(payload);
}

// ═══════════════════════════════════════════════════════════════════════════
// 测试数据注入
// ═══════════════════════════════════════════════════════════════════════════

void R60ABD1Component::inject_mock_data(const std::string &hex_str) {
  if (hex_str == "0" || hex_str == "reset" || hex_str == "clear" || hex_str.empty()) {
    ESP_LOGI(TAG, "Clearing mock mode, resuming live hardware UART input");
    this->mock_active_until_ = 0;
    return;
  }
  this->mock_active_until_ = millis() + 10000;
  ESP_LOGI(TAG, "Injecting mock data: %s", hex_str.c_str());
  std::string hex_chars;
  for (char c : hex_str) {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) {
      hex_chars += c;
    }
  }

  if (hex_chars.length() % 2 != 0) {
    ESP_LOGE(TAG, "Mock data length must be even");
    return;
  }

  auto char_to_val = [](char c) -> uint8_t {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    return 0;
  };

  for (size_t i = 0; i < hex_chars.length(); i += 2) {
    uint8_t byte = (char_to_val(hex_chars[i]) << 4) | char_to_val(hex_chars[i + 1]);
    process_byte_(byte);
  }
}

}  // namespace r60abd1
}  // namespace esphome
