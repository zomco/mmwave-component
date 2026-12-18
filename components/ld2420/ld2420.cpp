#include "ld2420.h"
#include "esphome/core/application.h"
#include "esphome/core/helpers.h"

#include <cstdio>
#include <cstring>

/*
Configure commands - little endian

No command can exceed 64 bytes, otherwise they would need be to be split up into multiple sends.

All send command frames will have:
  Header = FD FC FB FA, Bytes 0 - 3, uint32_t 0xFAFBFCFD
  Length, bytes 4 - 5, uint16_t 0x0002, must be at least 2 for the command byte if no addon data.
  Command bytes 6 - 7, uint16_t
  Footer = 04 03 02 01 - uint32_t 0x01020304, Always last 4 Bytes.
Receive
  Error bytes 8-9 uint16_t, 0 = success, all other positive values = error

Enable config mode:
Send:
  UART Tx: FD FC FB FA 04 00 FF 00 02 00 04 03 02 01
  Command = FF 00 - uint16_t 0x00FF
  Protocol version = 02 00, can be 1 or 2 - uint16_t 0x0002
Reply:
  UART Rx: FD FC FB FA 06 00 FF 01 00 00 02 00 04 03 02 01

Disable config mode:
Send:
  UART Tx: FD FC FB FA 02 00 FE 00 04 03 02 01
  Command = FE 00 - uint16_t 0x00FE
Receive:
  UART Rx: FD FC FB FA 04 00 FE 01 00 00 04 03 02 01

Configure system parameters:

UART Tx: FD FC FB FA 08 00 12 00 00 00 64 00 00 00 04 03 02 01  Set system parms
Command = 12 00 - uint16_t 0x0012, Param
There are three documented parameters for modes:
  00 64 = Basic status mode
    This mode outputs text as presence "ON" or  "OFF" and "Range XXXX"
    where XXXX is a decimal value for distance in cm
  00 04 = Energy output mode
    This mode outputs detailed signal energy values for each gate and the target distance.
    The data format consist of the following.
    Header HH, Length LL, Presence PP, Distance DD, 16 Gate Energies EE, Footer FF
    HH HH HH HH LL LL PP DD DD EE EE .. 16x   .. FF FF FF FF
    F4 F3 F2 F1 23 00 00 00 00 00 00 .. .. .. .. F8 F7 F6 F5
  00 00 = debug output mode
    This mode outputs detailed values consisting of 20 Dopplers, 16 Ranges for a total 20 * 16 * 4 bytes
    The data format consist of the following.
    Header HH, Doppler DD, Range RR, Footer FF
    HH HH HH HH DD DD DD DD .. 20x   .. RR RR RR RR .. 16x   .. FF FF FF FF
    AA BF 10 14 00 00 00 00 .. .. .. .. 00 00 00 00 .. .. .. .. FD FC FB FA

Configure gate sensitivity parameters:
UART Tx: FD FC FB FA 0E 00 07 00 10 00 60 EA 00 00 20 00 60 EA 00 00 04 03 02 01
Command = 12 00 - uint16_t 0x0007
Gate 0 high thresh = 10 00 uint16_t 0x0010, Threshold value = 60 EA 00 00 uint32_t 0x0000EA60
Gate 0 low thresh = 20 00 uint16_t 0x0020, Threshold value = 60 EA 00 00 uint32_t 0x0000EA60
*/

namespace esphome::ld2420 {

static const char *const TAG = "ld2420";

// Local const's
static constexpr uint16_t REFRESH_RATE_MS = 1000;

// Command sets
static constexpr uint16_t CMD_DISABLE_CONF = 0x00FE;
static constexpr uint16_t CMD_ENABLE_CONF = 0x00FF;
static constexpr uint16_t CMD_PARM_HIGH_TRESH = 0x0012;
static constexpr uint16_t CMD_PARM_LOW_TRESH = 0x0021;
static constexpr uint16_t CMD_PROTOCOL_VER = 0x0002;
static constexpr uint16_t CMD_READ_ABD_PARAM = 0x0008;
static constexpr uint16_t CMD_READ_REG_ADDR = 0x0020;
static constexpr uint16_t CMD_READ_REGISTER = 0x0002;
static constexpr uint16_t CMD_READ_SERIAL_NUM = 0x0011;
static constexpr uint16_t CMD_READ_SYS_PARAM = 0x0013;
static constexpr uint16_t CMD_READ_VERSION = 0x0000;
static constexpr uint16_t CMD_RESTART = 0x0068;
static constexpr uint16_t CMD_SYSTEM_MODE = 0x0000;
static constexpr uint16_t CMD_SYSTEM_MODE_GR = 0x0003;
static constexpr uint16_t CMD_SYSTEM_MODE_MTT = 0x0001;
static constexpr uint16_t CMD_SYSTEM_MODE_SIMPLE = 0x0064;
static constexpr uint16_t CMD_SYSTEM_MODE_DEBUG = 0x0000;
static constexpr uint16_t CMD_SYSTEM_MODE_ENERGY = 0x0004;
static constexpr uint16_t CMD_SYSTEM_MODE_VS = 0x0002;
static constexpr uint16_t CMD_WRITE_ABD_PARAM = 0x0007;
static constexpr uint16_t CMD_WRITE_REGISTER = 0x0001;
static constexpr uint16_t CMD_WRITE_SYS_PARAM = 0x0012;

static constexpr uint8_t CMD_ABD_DATA_REPLY_SIZE = 0x04;
static constexpr uint8_t CMD_ABD_DATA_REPLY_START = 0x0A;
static constexpr uint8_t CMD_MAX_BYTES = 0x64;
static constexpr uint8_t CMD_REG_DATA_REPLY_SIZE = 0x02;

static constexpr uint8_t LD2420_ERROR_NONE = 0x00;
static constexpr uint8_t LD2420_ERROR_TIMEOUT = 0x02;
static constexpr uint8_t LD2420_ERROR_UNKNOWN = 0x01;

// Register address values
static constexpr uint16_t CMD_MIN_GATE_REG = 0x0000;
static constexpr uint16_t CMD_MAX_GATE_REG = 0x0001;
static constexpr uint16_t CMD_TIMEOUT_REG = 0x0004;
static constexpr uint16_t CMD_GATE_MOVE_THRESH[TOTAL_GATES] = {0x0010, 0x0011, 0x0012, 0x0013, 0x0014, 0x0015,
                                                               0x0016, 0x0017, 0x0018, 0x0019, 0x001A, 0x001B,
                                                               0x001C, 0x001D, 0x001E, 0x001F};
static constexpr uint16_t CMD_GATE_STILL_THRESH[TOTAL_GATES] = {0x0020, 0x0021, 0x0022, 0x0023, 0x0024, 0x0025,
                                                                0x0026, 0x0027, 0x0028, 0x0029, 0x002A, 0x002B,
                                                                0x002C, 0x002D, 0x002E, 0x002F};
static constexpr uint32_t FACTORY_MOVE_THRESH[TOTAL_GATES] = {60000, 30000, 400, 250, 250, 250, 250, 250,
                                                              250,   250,   250, 250, 250, 250, 250, 250};
static constexpr uint32_t FACTORY_STILL_THRESH[TOTAL_GATES] = {40000, 20000, 200, 200, 200, 200, 200, 150,
                                                               150,   100,   100, 100, 100, 100, 100, 100};
static constexpr uint16_t FACTORY_TIMEOUT = 120;
static constexpr uint16_t FACTORY_MIN_GATE = 1;
static constexpr uint16_t FACTORY_MAX_GATE = 12;

// COMMAND_BYTE Header & Footer
static constexpr uint32_t CMD_FRAME_FOOTER = 0x01020304;
static constexpr uint32_t CMD_FRAME_HEADER = 0xFAFBFCFD;
static constexpr uint32_t DEBUG_FRAME_FOOTER = 0xFAFBFCFD;
static constexpr uint32_t DEBUG_FRAME_HEADER = 0x1410BFAA;
static constexpr uint32_t ENERGY_FRAME_FOOTER = 0xF5F6F7F8;
static constexpr uint32_t ENERGY_FRAME_HEADER = 0xF1F2F3F4;
static constexpr int CALIBRATE_VERSION_MIN = 154;
static constexpr uint8_t CMD_FRAME_COMMAND = 6;
static constexpr uint8_t CMD_FRAME_DATA_LENGTH = 4;
static constexpr uint8_t CMD_FRAME_STATUS = 7;
static constexpr uint8_t CMD_ERROR_WORD = 8;
static constexpr uint8_t ENERGY_SENSOR_START = 9;
static constexpr uint8_t CALIBRATE_REPORT_INTERVAL = 4;
static const char *const OP_NORMAL_MODE_STRING = "Normal";
static const char *const OP_SIMPLE_MODE_STRING = "Simple";

// Memory-efficient lookup tables
struct StringToUint8 {
  const char *str;
  const uint8_t value;
};

static constexpr StringToUint8 OP_MODE_BY_STR[] = {
    {"Normal", OP_NORMAL_MODE},
    {"Calibrate", OP_CALIBRATE_MODE},
    {"Simple", OP_SIMPLE_MODE},
};

static constexpr const char *ERR_MESSAGE[] = {
    "None",
    "Unknown",
    "Timeout",
};

// Helper function for lookups
template<size_t N> uint8_t find_uint8(const StringToUint8 (&arr)[N], const std::string &str) {
  for (const auto &entry : arr) {
    if (str == entry.str) {
      return entry.value;
    }
  }
  return 0xFF;  // Not found
}

static uint8_t calc_checksum(void *data, size_t size) {
  uint8_t checksum = 0;
  uint8_t *data_bytes = (uint8_t *) data;
  for (size_t i = 0; i < size; i++) {
    checksum ^= data_bytes[i];  // XOR operation
  }
  return checksum;
}

static int32_t get_firmware_int(const char *version_string) {
  // Convert "v1.5.4" -> 154 by skipping 'v' and '.', accumulating digits
  const char *p = (*version_string == 'v') ? version_string + 1 : version_string;
  int32_t result = 0;
  for (; *p != '\0'; p++) {
    if (*p == '.')
      continue;
    if (*p < '0' || *p > '9')
      return 0;
    result = result * 10 + (*p - '0');
  }
  return result;
}

float LD2420Component::get_setup_priority() const { return setup_priority::BUS; }

void LD2420Component::dump_config() {
  ESP_LOGCONFIG(TAG,
                "LD2420:\n"
                "  Firmware version: %7s",
                this->firmware_ver_);
#ifdef USE_NUMBER
  ESP_LOGCONFIG(TAG, "Number:");
  LOG_NUMBER("  ", "Gate Timeout:", this->gate_timeout_number_);
  LOG_NUMBER("  ", "Gate Max Distance:", this->max_gate_distance_number_);
  LOG_NUMBER("  ", "Gate Min Distance:", this->min_gate_distance_number_);
  LOG_NUMBER("  ", "Gate Select:", this->gate_select_number_);
  for (uint8_t gate = 0; gate < TOTAL_GATES; gate++) {
    LOG_NUMBER("  ", "Gate Move Threshold:", this->gate_move_threshold_numbers_[gate]);
    LOG_NUMBER("  ", "Gate Still Threshold::", this->gate_still_threshold_numbers_[gate]);
  }
#endif
#ifdef USE_BUTTON
  LOG_BUTTON("  ", "Apply Config:", this->apply_config_button_);
  LOG_BUTTON("  ", "Revert Edits:", this->revert_config_button_);
  LOG_BUTTON("  ", "Factory Reset:", this->factory_reset_button_);
  LOG_BUTTON("  ", "Restart Module:", this->restart_module_button_);
#endif
#ifdef USE_SELECT
  ESP_LOGCONFIG(TAG, "Select:");
  LOG_SELECT("  ", "Operating Mode", this->operating_selector_);
#endif
  if (ld2420::get_firmware_int(this->firmware_ver_) < CALIBRATE_VERSION_MIN) {
    ESP_LOGW(TAG, "Firmware version %s and older supports Simple Mode only", this->firmware_ver_);
  }
}

void LD2420Component::set_radar_firmware_version_(const char *version) {
  const char *next = version != nullptr ? version : "";
  if (this->firmware_ver_valid_ && std::strcmp(this->firmware_ver_, next) == 0)
    return;
  std::snprintf(this->firmware_ver_, sizeof(this->firmware_ver_), "%s", next);
  this->firmware_ver_valid_ = true;
  this->radar_fw_rev_++;
}

void LD2420Component::clear_radar_firmware_version_() {
  std::snprintf(this->firmware_ver_, sizeof(this->firmware_ver_), "v0.0.0");
  if (this->firmware_ver_valid_) {
    this->firmware_ver_valid_ = false;
    this->radar_fw_rev_++;
  }
}

void LD2420Component::setup() {
  this->clear_radar_firmware_version_();
  if (this->set_config_mode(true) == LD2420_ERROR_TIMEOUT) {
    ESP_LOGE(TAG, ESP_LOG_MSG_COMM_FAIL);
    this->mark_failed();
    return;
  }
  int min_max_ok = this->get_min_max_distances_timeout_();
#ifdef USE_NUMBER
  this->init_gate_config_numbers();
#endif
  this->get_firmware_version_();
  const char *pfw = this->firmware_ver_;
  std::string fw_str(pfw);

  for (auto &listener : this->listeners_) {
    listener->on_fw_version(fw_str);
  }

  bool gates_ok = (min_max_ok == 0);
  for (uint8_t gate = 0; gate < TOTAL_GATES; gate++) {
    delay_microseconds_safe(125);
    if (this->get_gate_threshold_(gate) != 0)
      gates_ok = false;
  }
  if (gates_ok) {
    this->params_loaded_ = true;
    this->params_read_ms_ = millis();
    this->op_rev_++;
  }

  memcpy(&this->new_config, &this->current_config, sizeof(this->current_config));
  if (ld2420::get_firmware_int(this->firmware_ver_) < CALIBRATE_VERSION_MIN) {
    this->set_operating_mode(OP_SIMPLE_MODE_STRING);
#ifdef USE_SELECT
    if (this->operating_selector_ != nullptr) {
      this->operating_selector_->publish_state(OP_SIMPLE_MODE_STRING);
    }
#endif
    this->set_mode_(CMD_SYSTEM_MODE_SIMPLE);
    ESP_LOGW(TAG, "Firmware version %s and older supports Simple Mode only", this->firmware_ver_);
  } else {
    this->set_mode_(CMD_SYSTEM_MODE_ENERGY);
#ifdef USE_SELECT
    if (this->operating_selector_ != nullptr) {
      this->operating_selector_->publish_state(OP_NORMAL_MODE_STRING);
    }
#endif
  }
#ifdef USE_NUMBER
  this->init_gate_config_numbers();
#endif
  this->set_system_mode(this->system_mode_);
  this->set_config_mode(false);
}

void LD2420Component::apply_config_action() {
  const uint8_t checksum = calc_checksum(&this->new_config, sizeof(this->new_config));
  if (checksum == calc_checksum(&this->current_config, sizeof(this->current_config))) {
    ESP_LOGD(TAG, "No configuration change detected");
    return;
  }
  ESP_LOGD(TAG, "Reconfiguring");
  if (this->set_config_mode(true) == LD2420_ERROR_TIMEOUT) {
    ESP_LOGE(TAG, ESP_LOG_MSG_COMM_FAIL);
    this->mark_failed();
    return;
  }
  this->set_min_max_distances_timeout(this->new_config.max_gate, this->new_config.min_gate, this->new_config.timeout);
  for (uint8_t gate = 0; gate < TOTAL_GATES; gate++) {
    delay_microseconds_safe(125);
    this->set_gate_threshold(gate);
  }
  memcpy(&current_config, &new_config, sizeof(new_config));
#ifdef USE_NUMBER
  this->init_gate_config_numbers();
#endif
  this->set_system_mode(this->system_mode_);
  this->set_config_mode(false);  // Disable config mode to save new values in LD2420 nvm
  this->set_operating_mode(OP_NORMAL_MODE_STRING);
}

void LD2420Component::factory_reset_action() {
  ESP_LOGD(TAG, "Setting factory defaults");
  if (this->set_config_mode(true) == LD2420_ERROR_TIMEOUT) {
    ESP_LOGE(TAG, ESP_LOG_MSG_COMM_FAIL);
    this->mark_failed();
    return;
  }
  this->set_min_max_distances_timeout(FACTORY_MAX_GATE, FACTORY_MIN_GATE, FACTORY_TIMEOUT);
#ifdef USE_NUMBER
  this->gate_timeout_number_->state = FACTORY_TIMEOUT;
  this->min_gate_distance_number_->state = FACTORY_MIN_GATE;
  this->max_gate_distance_number_->state = FACTORY_MAX_GATE;
#endif
  for (uint8_t gate = 0; gate < TOTAL_GATES; gate++) {
    this->new_config.move_thresh[gate] = FACTORY_MOVE_THRESH[gate];
    this->new_config.still_thresh[gate] = FACTORY_STILL_THRESH[gate];
    delay_microseconds_safe(125);
    this->set_gate_threshold(gate);
  }
  memcpy(&this->current_config, &this->new_config, sizeof(this->new_config));
  this->set_system_mode(this->system_mode_);
  this->set_config_mode(false);
#ifdef USE_NUMBER
  this->init_gate_config_numbers();
  this->refresh_gate_config_numbers();
#endif
}

void LD2420Component::restart_module_action() {
  ESP_LOGD(TAG, "Restarting");
  this->send_module_restart();
  this->set_timeout(250, [this]() {
    this->set_config_mode(true);
    this->set_system_mode(this->system_mode_);
    this->set_config_mode(false);
  });
}

void LD2420Component::revert_config_action() {
  memcpy(&this->new_config, &this->current_config, sizeof(this->current_config));
#ifdef USE_NUMBER
  this->init_gate_config_numbers();
#endif
  ESP_LOGD(TAG, "Reverted config number edits");
}

void LD2420Component::loop() {
  // If there is a active send command do not process it here, the send command call will handle it.
  if (this->cmd_active_) {
    return;
  }

  // 注入期间丢弃真实串口字节，避免两路数据交错。
  if (this->mock_active_until_ > 0 && millis() < this->mock_active_until_) {
    uint8_t discard[MAX_LINE_LENGTH];
    size_t avail = this->available();
    while (avail > 0) {
      size_t to_read = std::min(avail, sizeof(discard));
      if (!this->read_array(discard, to_read))
        break;
      avail -= to_read;
    }
    return;
  }

  this->read_batch_(this->buffer_data_);

  uint32_t now = millis();
  this->service_op_(now);
  now = millis();
  if (!this->is_op_config_active_() && this->last_valid_ms_ != 0 && (now - this->last_valid_ms_) > 1000) {
    this->presence_ = false;
    this->distance_ = 0;
    if (this->presence_sensor_ && this->presence_sensor_->state != false) {
      this->presence_sensor_->publish_state(false);
    }
    this->areas_.update_bands(false, false, 0.f, 0.f, now);
    if (!this->presence_ || this->distance_ > 0)
      this->publish_areas_();
    if (!this->link_expired_sent_) {
      this->link_expired_sent_ = true;
      mwcp_host::MwcpSample expired;
      expired.sample_ms = now;
      expired.link_expired = true;
      this->emit_mwcp_(expired);
    }
  } else if (this->presence_ && (now - this->last_presence_ms_ > 1000)) {
    this->presence_ = false;
    this->distance_ = 0;
    if (this->presence_sensor_ && this->presence_sensor_->state != false) {
      this->presence_sensor_->publish_state(false);
    }
    this->areas_.update_bands(false, false, 0.f, 0.f, now);
    if (!this->presence_ || this->distance_ > 0)
      this->publish_areas_();
  }
}

void LD2420Component::update_radar_data(uint16_t const *gate_energy, uint8_t sample_number) {
  for (uint8_t gate = 0; gate < TOTAL_GATES; ++gate) {
    this->radar_data[gate][sample_number] = gate_energy[gate];
  }
  this->total_sample_number_counter++;
}

void LD2420Component::auto_calibrate_sensitivity() {
  // Calculate average and peak values for each gate
  const float move_factor = gate_move_sensitivity_factor + 1;
  const float still_factor = (gate_still_sensitivity_factor / 2) + 1;
  for (uint8_t gate = 0; gate < TOTAL_GATES; ++gate) {
    uint32_t sum = 0;
    uint16_t peak = 0;

    for (uint8_t sample_number = 0; sample_number < CALIBRATE_SAMPLES; ++sample_number) {
      // Calculate average
      sum += this->radar_data[gate][sample_number];

      // Calculate max value
      if (this->radar_data[gate][sample_number] > peak) {
        peak = this->radar_data[gate][sample_number];
      }
    }

    // Store average and peak values
    this->gate_avg[gate] = sum / CALIBRATE_SAMPLES;
    if (this->gate_peak[gate] < peak) {
      this->gate_peak[gate] = peak;
    }

    uint32_t calculated_value =
        (static_cast<uint32_t>(this->gate_peak[gate]) + (move_factor * static_cast<uint32_t>(this->gate_peak[gate])));
    this->new_config.move_thresh[gate] = static_cast<uint16_t>(calculated_value <= 65535 ? calculated_value : 65535);
    calculated_value =
        (static_cast<uint32_t>(this->gate_peak[gate]) + (still_factor * static_cast<uint32_t>(this->gate_peak[gate])));
    this->new_config.still_thresh[gate] = static_cast<uint16_t>(calculated_value <= 65535 ? calculated_value : 65535);
  }
}

void LD2420Component::report_gate_data() {
  for (uint8_t gate = 0; gate < TOTAL_GATES; ++gate) {
    // Output results
    ESP_LOGI(TAG, "Gate: %2d Avg: %5d Peak: %5d", gate, this->gate_avg[gate], this->gate_peak[gate]);
  }
  ESP_LOGI(TAG, "Total samples: %d", this->total_sample_number_counter);
}

void LD2420Component::set_operating_mode(const char *state) {
  // If unsupported firmware ignore mode select
  if (ld2420::get_firmware_int(firmware_ver_) >= CALIBRATE_VERSION_MIN) {
    this->current_operating_mode = find_uint8(OP_MODE_BY_STR, state);
    // Entering Auto Calibrate we need to clear the previous data collection
#ifdef USE_SELECT
    if (this->operating_selector_ != nullptr) {
      this->operating_selector_->publish_state(state);
    }
#endif
    if (current_operating_mode == OP_CALIBRATE_MODE) {
      this->set_calibration_(true);
      for (uint8_t gate = 0; gate < TOTAL_GATES; gate++) {
        this->gate_avg[gate] = 0;
        this->gate_peak[gate] = 0;
        for (uint8_t i = 0; i < CALIBRATE_SAMPLES; i++) {
          this->radar_data[gate][i] = 0;
        }
        this->total_sample_number_counter = 0;
      }
    } else {
      // Set the current data back so we don't have new data that can be applied in error.
      if (this->get_calibration_()) {
        memcpy(&this->new_config, &this->current_config, sizeof(this->current_config));
      }
      this->set_calibration_(false);
    }
  } else {
    this->current_operating_mode = OP_SIMPLE_MODE;
#ifdef USE_SELECT
    if (this->operating_selector_ != nullptr) {
      this->operating_selector_->publish_state(OP_SIMPLE_MODE_STRING);
    }
#endif
  }
}

void LD2420Component::readline_(int rx_data, uint8_t *buffer, int len) {
  if (rx_data < 0) {
    return;  // No data available
  }
  if (this->buffer_pos_ < len - 1) {
    buffer[this->buffer_pos_++] = rx_data;
    buffer[this->buffer_pos_] = 0;
  } else {
    // We should never get here, but just in case...
    ESP_LOGW(TAG, "Max command length exceeded; ignoring");
    this->buffer_pos_ = 0;
  }
  if (this->buffer_pos_ < 4) {
    return;  // Not enough data to process yet
  }
  if (memcmp(&buffer[this->buffer_pos_ - 4], &CMD_FRAME_FOOTER, sizeof(CMD_FRAME_FOOTER)) == 0) {
    this->cmd_active_ = false;  // Set command state to inactive after response
    this->handle_ack_data_(buffer, this->buffer_pos_);
    this->buffer_pos_ = 0;
  } else if ((buffer[this->buffer_pos_ - 2] == 0x0D && buffer[this->buffer_pos_ - 1] == 0x0A) &&
             (this->get_mode_() == CMD_SYSTEM_MODE_SIMPLE)) {
    this->handle_simple_mode_(buffer, this->buffer_pos_);
    this->buffer_pos_ = 0;
  } else if ((memcmp(&buffer[this->buffer_pos_ - 4], &ENERGY_FRAME_FOOTER, sizeof(ENERGY_FRAME_FOOTER)) == 0) &&
             (this->get_mode_() == CMD_SYSTEM_MODE_ENERGY)) {
    this->handle_energy_mode_(buffer, this->buffer_pos_);
    this->buffer_pos_ = 0;
  }
}

void LD2420Component::handle_energy_mode_(uint8_t *buffer, int len) {
  // Energy frame layout (Table 5-7): 4B header (F4 F3 F2 F1) + 2B len (0x0023) +
  // 1B presence + 2B distance + 16*2B gate energies + 4B footer (F8 F7 F6 F5) = 45B.
  const int expected_len = 45;
  if (len < expected_len) {
    ESP_LOGW(TAG, "Energy frame too short: %d bytes", len);
    return;
  }
  const int start = len - expected_len;
  uint32_t hdr = 0;
  std::memcpy(&hdr, &buffer[start], sizeof(hdr));
  const uint16_t payload_len =
      static_cast<uint16_t>(buffer[start + 4]) | (static_cast<uint16_t>(buffer[start + 5]) << 8);
  if (hdr != ENERGY_FRAME_HEADER || payload_len != 0x0023) {
    ESP_LOGW(TAG, "Energy frame invalid header/len: hdr=0x%08lX len=%u", static_cast<unsigned long>(hdr),
             static_cast<unsigned>(payload_len));
    return;
  }
  uint8_t index = static_cast<uint8_t>(start + 6);
  uint16_t range = 0;
  const uint8_t elements = sizeof(this->gate_energy_) / sizeof(this->gate_energy_[0]);
  this->set_presence_(buffer[index] != 0);
  index++;
  memcpy(&range, &buffer[index], sizeof(range));
  index += sizeof(range);
  this->set_distance_(range);
  for (uint8_t i = 0; i < elements; i++) {  // NOLINT
    memcpy(&this->gate_energy_[i], &buffer[index], sizeof(this->gate_energy_[0]));
    index += sizeof(this->gate_energy_[0]);
  }
  this->last_valid_ms_ = millis();
  this->link_expired_sent_ = false;

  if (this->current_operating_mode == OP_CALIBRATE_MODE) {
    this->update_radar_data(gate_energy_, this->sample_number_counter);
    this->sample_number_counter++;
    if (this->sample_number_counter >= CALIBRATE_SAMPLES) {
      this->sample_number_counter = 0;
    }
  }

  if (this->presence_) {
    this->last_presence_ms_ = App.get_loop_component_start_time();
  }
  {
    const bool distance_known = this->presence_ && this->distance_ > 0;
    const auto area_pos = this->transform_1d(this->distance_);
    const bool located = this->presence_ && distance_known;
    if (!this->presence_ || distance_known) {
      const float range_cm = located ? static_cast<float>(this->distance_) : 0.f;
      this->areas_.update_bands(located, area_pos.in_boundary, range_cm, 0.f, millis());
    }
    mwcp_host::MwcpSample sample;
    sample.sample_ms = millis();
    sample.has_presence = true;
    sample.presence = this->presence_;
    if (located) {
      sample.has_distance = true;
      sample.distance_cm = static_cast<uint16_t>(this->distance_);
      sample.target_count = 1;
      auto &slot = sample.targets[0];
      slot.slot = 0;
      slot.range = true;
      slot.range_cm = sample.distance_cm;
    }
    sample.has_enhanced = true;
    sample.enhanced_presence =
        (this->boundary_gates_presence_ && located) ? (this->presence_ && area_pos.in_boundary) : this->presence_;
    sample.has_engineering_mode = true;
    sample.engineering_active = true;
    sample.gate_n = TOTAL_GATES > 16 ? 16 : TOTAL_GATES;
    sample.has_gate_move = true;
    sample.has_gate_still = false;
    for (uint8_t i = 0; i < sample.gate_n; i++) {
      sample.gate_move[i] = this->gate_energy_[i];
    }
    if (this->params_loaded_) {
      sample.has_gate_threshold = true;
      sample.threshold_n = TOTAL_GATES > 16 ? 16 : TOTAL_GATES;
      for (uint8_t i = 0; i < sample.threshold_n; i++) {
        sample.gate_move_th[i] = this->current_config.move_thresh[i];
        sample.gate_still_th[i] = this->current_config.still_thresh[i];
      }
    }
    if (!this->presence_ || distance_known)
      mwcp_host::note_band_areas(sample, this->areas_);
    else
      mwcp_host::note_band_areas_unknown(sample, this->areas_);
    this->emit_mwcp_(sample);
  }

  // Resonable refresh rate for home assistant database size health
  const int32_t current_millis = App.get_loop_component_start_time();
  if (current_millis - this->last_periodic_millis < REFRESH_RATE_MS) {
    return;
  }
  this->last_periodic_millis = current_millis;
  for (auto &listener : this->listeners_) {
    listener->on_distance(this->get_distance_());
    listener->on_presence(this->get_presence_());
    listener->on_energy(this->gate_energy_, sizeof(this->gate_energy_) / sizeof(this->gate_energy_[0]));
  }

  // --- Custom Inline Entities ---
  if (this->distance_sensor_)
    this->distance_sensor_->publish_state(this->distance_);

  auto t1d = this->transform_1d(this->distance_);

  // 边界门控：开启时，界外目标不算存在。发布放在变换之后，因为它要用
  // t1d.in_boundary。
  // 只有真的算出了位置，边界才有资格否决存在状态。拿缺失的位置去
  // 否定存在，正是让雷达看起来坏掉的那类 bug。
  const bool gate = this->boundary_gates_presence_ && this->distance_ > 0;
  const bool gated = gate ? (this->presence_ && t1d.in_boundary) : this->presence_;
  if (this->presence_sensor_)
    this->presence_sensor_->publish_state(gated);
  if (this->room_x_sensor_)
    this->room_x_sensor_->publish_state(t1d.x);
  if (this->room_y_sensor_)
    this->room_y_sensor_->publish_state(t1d.y);
  if (this->room_z_sensor_)
    this->room_z_sensor_->publish_state(t1d.z);
  if (this->in_boundary_sensor_)
    this->in_boundary_sensor_->publish_state(t1d.in_boundary);

  if (!this->presence_ || this->distance_ > 0)
    this->publish_areas_();

  if (this->current_operating_mode == OP_CALIBRATE_MODE) {
    this->auto_calibrate_sensitivity();
    if (current_millis - this->report_periodic_millis > REFRESH_RATE_MS * CALIBRATE_REPORT_INTERVAL) {
      this->report_periodic_millis = current_millis;
      this->report_gate_data();
    }
  }
}

void LD2420Component::handle_simple_mode_(const uint8_t *inbuf, int len) {
  const uint8_t bufsize = 16;
  uint8_t index{0};
  uint8_t pos{0};
  char *endptr{nullptr};
  char outbuf[bufsize]{0};
  while (true) {
    if (pos >= 2 && inbuf[pos - 2] == 'O' && inbuf[pos - 1] == 'F' && inbuf[pos] == 'F') {
      this->set_presence_(false);
      this->set_distance_(0);
    } else if (pos >= 1 && inbuf[pos - 1] == 'O' && inbuf[pos] == 'N') {
      this->set_presence_(true);
      this->set_distance_(0);
    }
    if (inbuf[pos] >= '0' && inbuf[pos] <= '9') {
      if (index < bufsize - 1) {
        outbuf[index++] = inbuf[pos];
      }
    }
    if (pos < len - 1) {
      pos++;
    } else {
      break;
    }
  }
  outbuf[index] = '\0';
  if (index > 0) {
    this->set_distance_(strtol(outbuf, &endptr, 10));
  }

  if (this->presence_) {
    this->last_presence_ms_ = App.get_loop_component_start_time();
  }
  this->last_valid_ms_ = millis();
  this->link_expired_sent_ = false;
  {
    const bool distance_known = this->presence_ && this->distance_ > 0;
    const auto area_pos = this->transform_1d(this->distance_);
    const bool located = this->presence_ && distance_known;
    if (!this->presence_ || distance_known) {
      const float range_cm = located ? static_cast<float>(this->distance_) : 0.f;
      this->areas_.update_bands(located, area_pos.in_boundary, range_cm, 0.f, millis());
    }
    mwcp_host::MwcpSample sample;
    sample.sample_ms = millis();
    sample.has_presence = true;
    sample.presence = this->presence_;
    if (located) {
      sample.has_distance = true;
      sample.distance_cm = static_cast<uint16_t>(this->distance_);
      sample.target_count = 1;
      auto &slot = sample.targets[0];
      slot.slot = 0;
      slot.range = true;
      slot.range_cm = sample.distance_cm;
    }
    sample.has_enhanced = true;
    sample.enhanced_presence =
        (this->boundary_gates_presence_ && located) ? (this->presence_ && area_pos.in_boundary) : this->presence_;
    sample.has_engineering_mode = true;
    sample.engineering_active = false;
    sample.gate_n = 0;
    sample.has_gate_move = false;
    sample.has_gate_still = false;
    if (this->params_loaded_) {
      sample.has_gate_threshold = true;
      sample.threshold_n = TOTAL_GATES > 16 ? 16 : TOTAL_GATES;
      for (uint8_t i = 0; i < sample.threshold_n; i++) {
        sample.gate_move_th[i] = this->current_config.move_thresh[i];
        sample.gate_still_th[i] = this->current_config.still_thresh[i];
      }
    }
    if (!this->presence_ || distance_known)
      mwcp_host::note_band_areas(sample, this->areas_);
    else
      mwcp_host::note_band_areas_unknown(sample, this->areas_);
    this->emit_mwcp_(sample);
  }

  if (this->get_mode_() == CMD_SYSTEM_MODE_SIMPLE) {
    // Resonable refresh rate for home assistant database size health
    const int32_t current_millis = App.get_loop_component_start_time();
    if (current_millis - this->last_normal_periodic_millis < REFRESH_RATE_MS) {
      return;
    }
    this->last_normal_periodic_millis = current_millis;
    for (auto &listener : this->listeners_)
      listener->on_distance(this->get_distance_());
    for (auto &listener : this->listeners_)
      listener->on_presence(this->get_presence_());

    // --- Custom Inline Entities ---
    if (this->distance_sensor_)
      this->distance_sensor_->publish_state(this->distance_);

    auto t1d = this->transform_1d(this->distance_);

    // 只有真的算出了位置，边界才有资格否决存在状态。拿缺失的位置去
    // 否定存在，正是让雷达看起来坏掉的那类 bug。
    const bool gate = this->boundary_gates_presence_ && this->distance_ > 0;
    const bool gated = gate ? (this->presence_ && t1d.in_boundary) : this->presence_;
    if (this->presence_sensor_)
      this->presence_sensor_->publish_state(gated);
    if (this->room_x_sensor_)
      this->room_x_sensor_->publish_state(t1d.x);
    if (this->room_y_sensor_)
      this->room_y_sensor_->publish_state(t1d.y);
    if (this->room_z_sensor_)
      this->room_z_sensor_->publish_state(t1d.z);
    if (this->in_boundary_sensor_)
      this->in_boundary_sensor_->publish_state(t1d.in_boundary);

    if (!this->presence_ || this->distance_ > 0)
      this->publish_areas_();
  }
}

void LD2420Component::publish_areas_() {
  for (uint8_t i = 0; i < mmwave_area::Occupancy::kAreas; i++) {
    if (area_occupied_[i] == nullptr)
      continue;
    const bool on = areas_.occupied(i);
    if (!area_occupied_[i]->has_state() || area_occupied_[i]->state != on)
      area_occupied_[i]->publish_state(on);
  }
}

void LD2420Component::read_batch_(std::span<uint8_t, MAX_LINE_LENGTH> buffer) {
  // Read all available bytes in batches to reduce UART call overhead.
  size_t avail = this->available();
  uint8_t buf[MAX_LINE_LENGTH];
  while (avail > 0) {
    size_t to_read = std::min(avail, sizeof(buf));
    if (!this->read_array(buf, to_read)) {
      break;
    }
    avail -= to_read;

    for (size_t i = 0; i < to_read; i++) {
      this->readline_(buf[i], buffer.data(), buffer.size());
    }
  }
}

void LD2420Component::handle_ack_data_(uint8_t *buffer, int len) {
  if (len < 12) {
    ESP_LOGW(TAG, "Command frame too short");
    return;
  }
  uint32_t hdr = 0;
  std::memcpy(&hdr, buffer, sizeof(hdr));
  if (hdr != CMD_FRAME_HEADER || buffer[CMD_FRAME_STATUS] != 0x01 ||
      std::memcmp(&buffer[len - 4], &CMD_FRAME_FOOTER, sizeof(CMD_FRAME_FOOTER)) != 0)
    return;
  this->cmd_reply_.command = buffer[CMD_FRAME_COMMAND];
  this->cmd_reply_.length = buffer[CMD_FRAME_DATA_LENGTH];
  const uint16_t frame_inner_len = static_cast<uint16_t>(buffer[CMD_FRAME_DATA_LENGTH]) |
                                   (static_cast<uint16_t>(buffer[CMD_FRAME_DATA_LENGTH + 1]) << 8);
  uint16_t data_pos = 0;
  if (frame_inner_len > CMD_MAX_BYTES || frame_inner_len < 4 || len != static_cast<int>(frame_inner_len + 10)) {
    ESP_LOGW(TAG, "Invalid command frame len=%d inner=%u", len, static_cast<unsigned>(frame_inner_len));
    return;
  }
  memcpy(&this->cmd_reply_.error, &buffer[CMD_ERROR_WORD], sizeof(this->cmd_reply_.error));
  this->cmd_reply_.data_length = 0;
  std::memset(this->cmd_reply_.data, 0, sizeof(this->cmd_reply_.data));
  this->op_ack_seen_ = true;
  this->op_ack_cmd_ = this->cmd_reply_.command;
  this->op_ack_ok_ = (this->cmd_reply_.error == 0);
  const char *result = this->cmd_reply_.error ? "failure" : "success";
  if (this->cmd_reply_.error > 0) {
    return;
  };
  this->cmd_reply_.ack = true;
  switch ((uint16_t) this->cmd_reply_.command) {
    case (CMD_ENABLE_CONF):
      ESP_LOGV(TAG, "Set config enable: CMD = %2X %s", CMD_ENABLE_CONF, result);
      break;
    case (CMD_DISABLE_CONF):
      ESP_LOGV(TAG, "Set config disable: CMD = %2X %s", CMD_DISABLE_CONF, result);
      break;
    case (CMD_READ_REGISTER): {
      ESP_LOGV(TAG, "Read register: CMD = %2X %s", CMD_READ_REGISTER, result);
      data_pos = 0x0A;
      uint16_t reg_count = std::min<uint16_t>((frame_inner_len - 4) / CMD_REG_DATA_REPLY_SIZE,
                                              sizeof(this->cmd_reply_.data) / sizeof(this->cmd_reply_.data[0]));
      for (uint16_t i = 0; i < reg_count; i++) {
        memcpy(&this->cmd_reply_.data[i], &buffer[data_pos + i * CMD_REG_DATA_REPLY_SIZE], CMD_REG_DATA_REPLY_SIZE);
      }
      this->cmd_reply_.data_length = reg_count;
      break;
    }
    case (CMD_WRITE_REGISTER):
      ESP_LOGV(TAG, "Write register: CMD = %2X %s", CMD_WRITE_REGISTER, result);
      break;
    case (CMD_WRITE_ABD_PARAM):
      ESP_LOGV(TAG, "Write gate parameter(s): %2X %s", CMD_WRITE_ABD_PARAM, result);
      break;
    case (CMD_READ_ABD_PARAM): {
      ESP_LOGV(TAG, "Read gate parameter(s): %2X %s", CMD_READ_ABD_PARAM, result);
      const uint16_t payload_bytes = static_cast<uint16_t>(frame_inner_len - 4);
      if (payload_bytes % CMD_ABD_DATA_REPLY_SIZE != 0) {
        this->op_ack_ok_ = false;
        this->cmd_reply_.ack = false;
        break;
      }
      data_pos = CMD_ABD_DATA_REPLY_START;
      uint16_t raw_count = payload_bytes / CMD_ABD_DATA_REPLY_SIZE;
      const uint16_t max_items = sizeof(this->cmd_reply_.data) / sizeof(this->cmd_reply_.data[0]);
      if (raw_count > max_items) {
        this->op_ack_ok_ = false;
        this->cmd_reply_.ack = false;
        break;
      }
      for (uint16_t i = 0; i < raw_count; i++) {
        memcpy(&this->cmd_reply_.data[i], &buffer[data_pos + i * CMD_ABD_DATA_REPLY_SIZE],
               sizeof(this->cmd_reply_.data[i]));
      }
      this->cmd_reply_.data_length = raw_count;
      break;
    }
    case (CMD_WRITE_SYS_PARAM):
      ESP_LOGV(TAG, "Set system parameter(s): %2X %s", CMD_WRITE_SYS_PARAM, result);
      break;
    case (CMD_READ_VERSION): {
      if (std::memcmp(buffer, &CMD_FRAME_HEADER, sizeof(CMD_FRAME_HEADER)) != 0 ||
          std::memcmp(&buffer[len - 4], &CMD_FRAME_FOOTER, sizeof(CMD_FRAME_FOOTER)) != 0 ||
          buffer[CMD_FRAME_STATUS] != 0x01) {
        ESP_LOGW(TAG, "Ignoring malformed firmware ACK framing");
        break;
      }
      const uint16_t ver_len = static_cast<uint16_t>(buffer[10]) | (static_cast<uint16_t>(buffer[11]) << 8);
      if (ver_len == 0 || len < static_cast<int>(16 + ver_len) ||
          frame_inner_len < static_cast<uint16_t>(6 + ver_len)) {
        ESP_LOGW(TAG, "Firmware ACK length mismatch: frame_len=%d inner=%u ver_len=%u", len,
                 static_cast<unsigned>(frame_inner_len), static_cast<unsigned>(ver_len));
        break;
      }
      char ver_buf[sizeof(this->firmware_ver_)]{};
      if (!mmwave_host::sanitize_ascii_fw(&buffer[12], ver_len, ver_buf, sizeof(ver_buf))) {
        ESP_LOGW(TAG, "Firmware version contains non-printable bytes");
        break;
      }
      this->set_radar_firmware_version_(ver_buf);
      ESP_LOGV(TAG, "Firmware version: %s %s", this->firmware_ver_, result);
      break;
    }
    default:
      break;
  }
}

int LD2420Component::send_cmd_from_array(CmdFrameT frame) {
  uint32_t start_millis = millis();
  uint8_t error = 0;
  uint8_t ack_buffer[MAX_LINE_LENGTH];
  uint8_t cmd_buffer[MAX_LINE_LENGTH];
  this->cmd_reply_.ack = false;
  if (frame.command != CMD_RESTART) {
    this->cmd_active_ = true;
  }  // Restart does not reply, thus no ack state required
  uint8_t retry = 3;
  while (retry) {
    frame.length = 0;
    uint16_t frame_data_bytes = frame.data_length + 2;  // Always add two bytes for the cmd size

    memcpy(&cmd_buffer[frame.length], &frame.header, sizeof(frame.header));
    frame.length += sizeof(frame.header);

    memcpy(&cmd_buffer[frame.length], &frame_data_bytes, sizeof(frame.data_length));
    frame.length += sizeof(frame.data_length);

    memcpy(&cmd_buffer[frame.length], &frame.command, sizeof(frame.command));
    frame.length += sizeof(frame.command);

    for (uint16_t index = 0; index < frame.data_length; index++) {
      memcpy(&cmd_buffer[frame.length], &frame.data[index], sizeof(frame.data[index]));
      frame.length += sizeof(frame.data[index]);
    }

    memcpy(cmd_buffer + frame.length, &frame.footer, sizeof(frame.footer));
    frame.length += sizeof(frame.footer);
    this->write_array(cmd_buffer, frame.length);

    error = 0;
    if (frame.command == CMD_RESTART) {
      return 0;  // restart does not reply exit now
    }

    while (!this->cmd_reply_.ack) {
      while (this->available()) {
        this->readline_(this->read(), ack_buffer, sizeof(ack_buffer));
      }
      delay_microseconds_safe(1450);
      // Wait on an Rx from the LD2420 for up to 3 1 second loops, otherwise it could trigger a WDT.
      if ((millis() - start_millis) > 1000) {
        start_millis = millis();
        error = LD2420_ERROR_TIMEOUT;
        retry--;
        break;
      }
    }
    if (this->cmd_reply_.ack) {
      retry = 0;
    }
    if (this->cmd_reply_.error > 0) {
      this->handle_cmd_error(this->cmd_reply_.error);
    }
  }
  return error;
}

uint8_t LD2420Component::set_config_mode(bool enable) {
  CmdFrameT cmd_frame;
  cmd_frame.data_length = 0;
  cmd_frame.header = CMD_FRAME_HEADER;
  cmd_frame.command = enable ? CMD_ENABLE_CONF : CMD_DISABLE_CONF;
  if (enable) {
    memcpy(&cmd_frame.data[0], &CMD_PROTOCOL_VER, sizeof(CMD_PROTOCOL_VER));
    cmd_frame.data_length += sizeof(CMD_PROTOCOL_VER);
  }
  cmd_frame.footer = CMD_FRAME_FOOTER;
  ESP_LOGV(TAG, "Sending set config %s command: %2X", enable ? "enable" : "disable", cmd_frame.command);
  return this->send_cmd_from_array(cmd_frame);
}

// Sends a restart and set system running mode to normal
void LD2420Component::send_module_restart() { this->ld2420_restart(); }

void LD2420Component::ld2420_restart() {
  this->clear_radar_firmware_version_();
  CmdFrameT cmd_frame;
  cmd_frame.data_length = 0;
  cmd_frame.header = CMD_FRAME_HEADER;
  cmd_frame.command = CMD_RESTART;
  cmd_frame.footer = CMD_FRAME_FOOTER;
  ESP_LOGV(TAG, "Sending restart command: %2X", cmd_frame.command);
  this->send_cmd_from_array(cmd_frame);
}

void LD2420Component::get_reg_value_(uint16_t reg) {
  CmdFrameT cmd_frame;
  cmd_frame.data_length = 0;
  cmd_frame.header = CMD_FRAME_HEADER;
  cmd_frame.command = CMD_READ_REGISTER;
  cmd_frame.data[1] = reg;
  cmd_frame.data_length += 2;
  cmd_frame.footer = CMD_FRAME_FOOTER;
  ESP_LOGV(TAG, "Sending read register %4X command: %2X", reg, cmd_frame.command);
  this->send_cmd_from_array(cmd_frame);
}

void LD2420Component::set_reg_value(uint16_t reg, uint16_t value) {
  CmdFrameT cmd_frame;
  cmd_frame.data_length = 0;
  cmd_frame.header = CMD_FRAME_HEADER;
  cmd_frame.command = CMD_WRITE_REGISTER;
  memcpy(&cmd_frame.data[cmd_frame.data_length], &reg, CMD_REG_DATA_REPLY_SIZE);
  cmd_frame.data_length += 2;
  memcpy(&cmd_frame.data[cmd_frame.data_length], &value, CMD_REG_DATA_REPLY_SIZE);
  cmd_frame.data_length += 2;
  cmd_frame.footer = CMD_FRAME_FOOTER;
  ESP_LOGV(TAG, "Sending write register %4X command: %2X data = %4X", reg, cmd_frame.command, value);
  this->send_cmd_from_array(cmd_frame);
}

void LD2420Component::handle_cmd_error(uint8_t error) { ESP_LOGE(TAG, "Command failed: %s", ERR_MESSAGE[error]); }

int LD2420Component::get_gate_threshold_(uint8_t gate) {
  uint8_t error;
  CmdFrameT cmd_frame;
  cmd_frame.data_length = 0;
  cmd_frame.header = CMD_FRAME_HEADER;
  cmd_frame.command = CMD_READ_ABD_PARAM;
  memcpy(&cmd_frame.data[cmd_frame.data_length], &CMD_GATE_MOVE_THRESH[gate], sizeof(CMD_GATE_MOVE_THRESH[gate]));
  cmd_frame.data_length += 2;
  memcpy(&cmd_frame.data[cmd_frame.data_length], &CMD_GATE_STILL_THRESH[gate], sizeof(CMD_GATE_STILL_THRESH[gate]));
  cmd_frame.data_length += 2;
  cmd_frame.footer = CMD_FRAME_FOOTER;
  ESP_LOGV(TAG, "Sending read gate %d high/low threshold command: %2X", gate, cmd_frame.command);
  error = this->send_cmd_from_array(cmd_frame);
  if (error == 0) {
    this->current_config.move_thresh[gate] = cmd_reply_.data[0];
    this->current_config.still_thresh[gate] = cmd_reply_.data[1];
  }
  return error;
}

int LD2420Component::get_min_max_distances_timeout_() {
  uint8_t error;
  CmdFrameT cmd_frame;
  cmd_frame.data_length = 0;
  cmd_frame.header = CMD_FRAME_HEADER;
  cmd_frame.command = CMD_READ_ABD_PARAM;
  memcpy(&cmd_frame.data[cmd_frame.data_length], &CMD_MIN_GATE_REG,
         sizeof(CMD_MIN_GATE_REG));  // Register: global min detect gate number
  cmd_frame.data_length += sizeof(CMD_MIN_GATE_REG);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &CMD_MAX_GATE_REG,
         sizeof(CMD_MAX_GATE_REG));  // Register: global max detect gate number
  cmd_frame.data_length += sizeof(CMD_MAX_GATE_REG);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &CMD_TIMEOUT_REG,
         sizeof(CMD_TIMEOUT_REG));  // Register: global delay time
  cmd_frame.data_length += sizeof(CMD_TIMEOUT_REG);
  cmd_frame.footer = CMD_FRAME_FOOTER;
  ESP_LOGV(TAG, "Sending read gate min max and timeout command: %2X", cmd_frame.command);
  error = this->send_cmd_from_array(cmd_frame);
  if (error == 0) {
    this->current_config.min_gate = (uint16_t) cmd_reply_.data[0];
    this->current_config.max_gate = (uint16_t) cmd_reply_.data[1];
    this->current_config.timeout = (uint16_t) cmd_reply_.data[2];
  }
  return error;
}

void LD2420Component::set_system_mode(uint16_t mode) {
  CmdFrameT cmd_frame;
  uint16_t unknown_parm = 0x0000;
  cmd_frame.data_length = 0;
  cmd_frame.header = CMD_FRAME_HEADER;
  cmd_frame.command = CMD_WRITE_SYS_PARAM;
  memcpy(&cmd_frame.data[cmd_frame.data_length], &CMD_SYSTEM_MODE, sizeof(CMD_SYSTEM_MODE));
  cmd_frame.data_length += sizeof(CMD_SYSTEM_MODE);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &mode, sizeof(mode));
  cmd_frame.data_length += sizeof(mode);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &unknown_parm, sizeof(unknown_parm));
  cmd_frame.data_length += sizeof(unknown_parm);
  cmd_frame.footer = CMD_FRAME_FOOTER;
  ESP_LOGV(TAG, "Sending write system mode command: %2X", cmd_frame.command);
  if (this->send_cmd_from_array(cmd_frame) == 0) {
    this->set_mode_(mode);
  }
}

void LD2420Component::get_firmware_version_() {
  CmdFrameT cmd_frame;
  cmd_frame.data_length = 0;
  cmd_frame.header = CMD_FRAME_HEADER;
  cmd_frame.command = CMD_READ_VERSION;
  cmd_frame.footer = CMD_FRAME_FOOTER;

  ESP_LOGV(TAG, "Sending read firmware version command: %2X", cmd_frame.command);
  this->send_cmd_from_array(cmd_frame);
}

void LD2420Component::set_min_max_distances_timeout(uint32_t max_gate_distance, uint32_t min_gate_distance,  // NOLINT
                                                    uint32_t timeout) {
  // Header H, Length L, Register R, Value V, Footer F
  //                        |Min Gate         |Max Gate         |Timeout          |
  // HH HH HH HH LL LL CC CC RR RR VV VV VV VV RR RR VV VV VV VV RR RR VV VV VV VV FF FF FF FF
  // FD FC FB FA 14 00 07 00 00 00 01 00 00 00 01 00 09 00 00 00 04 00 0A 00 00 00 04 03 02 01 e.g.

  CmdFrameT cmd_frame;
  cmd_frame.data_length = 0;
  cmd_frame.header = CMD_FRAME_HEADER;
  cmd_frame.command = CMD_WRITE_ABD_PARAM;
  memcpy(&cmd_frame.data[cmd_frame.data_length], &CMD_MIN_GATE_REG,
         sizeof(CMD_MIN_GATE_REG));  // Register: global min detect gate number
  cmd_frame.data_length += sizeof(CMD_MIN_GATE_REG);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &min_gate_distance, sizeof(min_gate_distance));
  cmd_frame.data_length += sizeof(min_gate_distance);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &CMD_MAX_GATE_REG,
         sizeof(CMD_MAX_GATE_REG));  // Register: global max detect gate number
  cmd_frame.data_length += sizeof(CMD_MAX_GATE_REG);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &max_gate_distance, sizeof(max_gate_distance));
  cmd_frame.data_length += sizeof(max_gate_distance);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &CMD_TIMEOUT_REG,
         sizeof(CMD_TIMEOUT_REG));  // Register: global delay time
  cmd_frame.data_length += sizeof(CMD_TIMEOUT_REG);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &timeout, sizeof(timeout));
  ;
  cmd_frame.data_length += sizeof(timeout);
  cmd_frame.footer = CMD_FRAME_FOOTER;

  ESP_LOGV(TAG, "Sending write gate min max and timeout command: %2X", cmd_frame.command);
  this->send_cmd_from_array(cmd_frame);
}

void LD2420Component::set_gate_threshold(uint8_t gate) {
  // Header H, Length L, Command C, Register R, Value V, Footer F
  // HH HH HH HH LL LL CC CC RR RR VV VV VV VV RR RR VV VV VV VV FF FF FF FF
  // FD FC FB FA 14 00 07 00 10 00 00 FF 00 00 00 01 00 0F 00 00 04 03 02 01

  uint16_t move_threshold_gate = CMD_GATE_MOVE_THRESH[gate];
  uint16_t still_threshold_gate = CMD_GATE_STILL_THRESH[gate];
  CmdFrameT cmd_frame;
  cmd_frame.data_length = 0;
  cmd_frame.header = CMD_FRAME_HEADER;
  cmd_frame.command = CMD_WRITE_ABD_PARAM;
  memcpy(&cmd_frame.data[cmd_frame.data_length], &move_threshold_gate, sizeof(move_threshold_gate));
  cmd_frame.data_length += sizeof(move_threshold_gate);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &this->new_config.move_thresh[gate],
         sizeof(this->new_config.move_thresh[gate]));
  cmd_frame.data_length += sizeof(this->new_config.move_thresh[gate]);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &still_threshold_gate, sizeof(still_threshold_gate));
  cmd_frame.data_length += sizeof(still_threshold_gate);
  memcpy(&cmd_frame.data[cmd_frame.data_length], &this->new_config.still_thresh[gate],
         sizeof(this->new_config.still_thresh[gate]));
  cmd_frame.data_length += sizeof(this->new_config.still_thresh[gate]);
  cmd_frame.footer = CMD_FRAME_FOOTER;
  ESP_LOGV(TAG, "Sending set gate %4X sensitivity command: %2X", gate, cmd_frame.command);
  this->send_cmd_from_array(cmd_frame);
}

#ifdef USE_NUMBER
void LD2420Component::init_gate_config_numbers() {
  if (this->gate_timeout_number_ != nullptr) {
    this->gate_timeout_number_->publish_state(static_cast<uint16_t>(this->current_config.timeout));
  }
  if (this->gate_select_number_ != nullptr) {
    this->gate_select_number_->publish_state(0);
  }
  if (this->min_gate_distance_number_ != nullptr) {
    this->min_gate_distance_number_->publish_state(static_cast<uint16_t>(this->current_config.min_gate));
  }
  if (this->max_gate_distance_number_ != nullptr) {
    this->max_gate_distance_number_->publish_state(static_cast<uint16_t>(this->current_config.max_gate));
  }
  if (this->gate_move_sensitivity_factor_number_ != nullptr) {
    this->gate_move_sensitivity_factor_number_->publish_state(this->gate_move_sensitivity_factor);
  }
  if (this->gate_still_sensitivity_factor_number_ != nullptr) {
    this->gate_still_sensitivity_factor_number_->publish_state(this->gate_still_sensitivity_factor);
  }
  for (uint8_t gate = 0; gate < TOTAL_GATES; gate++) {
    if (this->gate_still_threshold_numbers_[gate] != nullptr) {
      this->gate_still_threshold_numbers_[gate]->publish_state(
          static_cast<uint16_t>(this->current_config.still_thresh[gate]));
    }
    if (this->gate_move_threshold_numbers_[gate] != nullptr) {
      this->gate_move_threshold_numbers_[gate]->publish_state(
          static_cast<uint16_t>(this->current_config.move_thresh[gate]));
    }
  }
}

void LD2420Component::refresh_gate_config_numbers() {
  this->gate_timeout_number_->publish_state(this->new_config.timeout);
  this->min_gate_distance_number_->publish_state(this->new_config.min_gate);
  this->max_gate_distance_number_->publish_state(this->new_config.max_gate);
}

#endif

/**
 * 注入十六进制测试数据。
 *
 * 与其余型号一致：注入期间 loop() 丢弃真实串口字节，10 秒后自动恢复，
 * "0"/"reset" 可提前结束。字节走 readline_，也就是真实数据的同一条解析路径。
 */
void LD2420Component::write_cmd_frame_(CmdFrameT &frame) {
  uint8_t cmd_buffer[MAX_LINE_LENGTH];
  frame.length = 0;
  uint16_t frame_data_bytes = frame.data_length + 2;
  memcpy(&cmd_buffer[frame.length], &frame.header, sizeof(frame.header));
  frame.length += sizeof(frame.header);
  memcpy(&cmd_buffer[frame.length], &frame_data_bytes, sizeof(frame.data_length));
  frame.length += sizeof(frame.data_length);
  memcpy(&cmd_buffer[frame.length], &frame.command, sizeof(frame.command));
  frame.length += sizeof(frame.command);
  for (uint16_t index = 0; index < frame.data_length; index++) {
    memcpy(&cmd_buffer[frame.length], &frame.data[index], sizeof(frame.data[index]));
    frame.length += sizeof(frame.data[index]);
  }
  memcpy(cmd_buffer + frame.length, &frame.footer, sizeof(frame.footer));
  frame.length += sizeof(frame.footer);
  this->write_array(cmd_buffer, frame.length);
  this->op_ack_seen_ = false;
}

void LD2420Component::send_op_read_min_max_() {
  CmdFrameT f;
  f.header = CMD_FRAME_HEADER;
  f.command = CMD_READ_ABD_PARAM;
  f.data_length = 0;
  memcpy(&f.data[f.data_length], &CMD_MIN_GATE_REG, sizeof(CMD_MIN_GATE_REG));
  f.data_length += sizeof(CMD_MIN_GATE_REG);
  memcpy(&f.data[f.data_length], &CMD_MAX_GATE_REG, sizeof(CMD_MAX_GATE_REG));
  f.data_length += sizeof(CMD_MAX_GATE_REG);
  memcpy(&f.data[f.data_length], &CMD_TIMEOUT_REG, sizeof(CMD_TIMEOUT_REG));
  f.data_length += sizeof(CMD_TIMEOUT_REG);
  f.footer = CMD_FRAME_FOOTER;
  this->write_cmd_frame_(f);
}

void LD2420Component::send_op_read_gate_(uint8_t gate) {
  CmdFrameT f;
  f.header = CMD_FRAME_HEADER;
  f.command = CMD_READ_ABD_PARAM;
  f.data_length = 0;
  memcpy(&f.data[f.data_length], &CMD_GATE_MOVE_THRESH[gate], sizeof(CMD_GATE_MOVE_THRESH[gate]));
  f.data_length += sizeof(CMD_GATE_MOVE_THRESH[gate]);
  memcpy(&f.data[f.data_length], &CMD_GATE_STILL_THRESH[gate], sizeof(CMD_GATE_STILL_THRESH[gate]));
  f.data_length += sizeof(CMD_GATE_STILL_THRESH[gate]);
  f.footer = CMD_FRAME_FOOTER;
  this->write_cmd_frame_(f);
}

void LD2420Component::send_op_write_min_max_() {
  CmdFrameT f;
  f.header = CMD_FRAME_HEADER;
  f.command = CMD_WRITE_ABD_PARAM;
  f.data_length = 0;
  auto append_word = [&](uint16_t reg, uint32_t val) {
    memcpy(&f.data[f.data_length], &reg, sizeof(reg));
    f.data_length += sizeof(reg);
    memcpy(&f.data[f.data_length], &val, sizeof(val));
    f.data_length += sizeof(val);
  };
  if (this->op_req_.has_min_gate)
    append_word(CMD_MIN_GATE_REG, this->expected_config_.min_gate);
  if (this->op_req_.has_max_gate)
    append_word(CMD_MAX_GATE_REG, this->expected_config_.max_gate);
  if (this->op_req_.has_unmanned_duration_s)
    append_word(CMD_TIMEOUT_REG, this->expected_config_.timeout);
  f.footer = CMD_FRAME_FOOTER;
  this->write_cmd_frame_(f);
}

void LD2420Component::send_op_write_gate_(uint8_t gate) {
  CmdFrameT f;
  f.header = CMD_FRAME_HEADER;
  f.command = CMD_WRITE_ABD_PARAM;
  f.data_length = 0;
  auto append_word = [&](uint16_t reg, uint32_t val) {
    memcpy(&f.data[f.data_length], &reg, sizeof(reg));
    f.data_length += sizeof(reg);
    memcpy(&f.data[f.data_length], &val, sizeof(val));
    f.data_length += sizeof(val);
  };
  if (this->op_req_.gate_move_mask & (1u << gate))
    append_word(CMD_GATE_MOVE_THRESH[gate], this->expected_config_.move_thresh[gate]);
  if (this->op_req_.gate_still_mask & (1u << gate))
    append_word(CMD_GATE_STILL_THRESH[gate], this->expected_config_.still_thresh[gate]);
  f.footer = CMD_FRAME_FOOTER;
  this->write_cmd_frame_(f);
}

bool LD2420Component::check_params_conflict_() const {
  if (this->op_req_.has_base_min_gate && this->scratch_config_.min_gate != this->op_req_.base_min_gate)
    return true;
  if (this->op_req_.has_base_max_gate && this->scratch_config_.max_gate != this->op_req_.base_max_gate)
    return true;
  if (this->op_req_.has_base_unmanned_duration_s &&
      this->scratch_config_.timeout != static_cast<uint16_t>(this->op_req_.base_unmanned_duration_s))
    return true;
  for (uint8_t i = 0; i < TOTAL_GATES; i++) {
    if ((this->op_req_.base_move_mask & (1u << i)) != 0 &&
        this->scratch_config_.move_thresh[i] != this->op_req_.base_move_val[i])
      return true;
    if ((this->op_req_.base_still_mask & (1u << i)) != 0 &&
        this->scratch_config_.still_thresh[i] != this->op_req_.base_still_val[i])
      return true;
  }
  return false;
}

bool LD2420Component::readback_matches_baseline_() const {
  if (this->scratch_config_.min_gate != this->baseline_config_.min_gate ||
      this->scratch_config_.max_gate != this->baseline_config_.max_gate ||
      this->scratch_config_.timeout != this->baseline_config_.timeout)
    return false;
  for (uint8_t i = 0; i < TOTAL_GATES; i++) {
    if (this->scratch_config_.move_thresh[i] != this->baseline_config_.move_thresh[i] ||
        this->scratch_config_.still_thresh[i] != this->baseline_config_.still_thresh[i])
      return false;
  }
  return true;
}

bool LD2420Component::compare_params_readback_() const {
  if (this->scratch_config_.min_gate != this->expected_config_.min_gate)
    return false;
  if (this->scratch_config_.max_gate != this->expected_config_.max_gate)
    return false;
  if (this->scratch_config_.timeout != this->expected_config_.timeout)
    return false;
  for (uint8_t i = 0; i < TOTAL_GATES; i++) {
    if (this->scratch_config_.move_thresh[i] != this->expected_config_.move_thresh[i])
      return false;
    if (this->scratch_config_.still_thresh[i] != this->expected_config_.still_thresh[i])
      return false;
  }
  return true;
}

void LD2420Component::start_op_cleanup_(uint32_t now, const char *err_code) {
  std::snprintf(this->op_error_code_, sizeof(this->op_error_code_), "%s", err_code);
  CmdFrameT f;
  f.header = CMD_FRAME_HEADER;
  f.command = CMD_DISABLE_CONF;
  f.data_length = 0;
  f.footer = CMD_FRAME_FOOTER;
  this->write_cmd_frame_(f);
  this->op_step_ = OpStep::kWaitCleanup;
  this->op_deadline_ms_ = now + 400;
  this->op_tries_ = 0;
}

void LD2420Component::advance_op_write_or_verify_(uint32_t now) {
  auto next_gate = [&](uint8_t start) -> int {
    const uint16_t mask = this->op_req_.gate_move_mask | this->op_req_.gate_still_mask;
    for (uint8_t g = start; g < TOTAL_GATES; g++)
      if (mask & (1u << g))
        return g;
    return -1;
  };
  this->baseline_config_ = this->current_config;
  this->expected_config_ = this->current_config;
  if (this->op_req_.has_min_gate)
    this->expected_config_.min_gate = this->op_req_.min_gate;
  if (this->op_req_.has_max_gate)
    this->expected_config_.max_gate = this->op_req_.max_gate;
  if (this->op_req_.has_unmanned_duration_s)
    this->expected_config_.timeout = static_cast<uint16_t>(this->op_req_.unmanned_duration_s);
  for (uint8_t g = 0; g < TOTAL_GATES; g++) {
    if (this->op_req_.gate_move_mask & (1u << g))
      this->expected_config_.move_thresh[g] = this->op_req_.gate_move_val[g];
    if (this->op_req_.gate_still_mask & (1u << g))
      this->expected_config_.still_thresh[g] = this->op_req_.gate_still_val[g];
  }
  if (this->expected_config_.min_gate > this->expected_config_.max_gate) {
    this->start_op_cleanup_(now, "INVALID_ARGUMENT");
    return;
  }
  if (this->op_req_.has_min_gate || this->op_req_.has_max_gate || this->op_req_.has_unmanned_duration_s) {
    this->op_writes_started_ = true;
    this->send_op_write_min_max_();
    this->op_step_ = OpStep::kWriteMinMax;
  } else {
    const int g = next_gate(0);
    if (g < 0) {
      this->send_op_read_min_max_();
      this->op_step_ = OpStep::kReadMinMax;
    } else {
      this->op_writes_started_ = true;
      this->op_gate_idx_ = static_cast<uint8_t>(g);
      this->send_op_write_gate_(this->op_gate_idx_);
      this->op_step_ = OpStep::kWriteGate;
    }
  }
  this->op_deadline_ms_ = now + 400;
  this->op_tries_ = 0;
  this->op_rev_++;
}

void LD2420Component::service_op_(uint32_t now) {
  if (this->op_step_ == OpStep::kIdle)
    return;
  if (this->op_step_ == OpStep::kWaitCleanup) {
    if ((this->op_ack_seen_ && this->op_ack_cmd_ == static_cast<uint8_t>(CMD_DISABLE_CONF)) ||
        static_cast<int32_t>(now - this->op_deadline_ms_) >= 0) {
      this->op_ack_seen_ = false;
      this->op_step_ = OpStep::kIdle;
      this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
      this->op_has_error_ = true;
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
    } else if (this->op_ack_seen_) {
      this->op_ack_seen_ = false;
    }
    return;
  }

  auto send_enable = [&]() {
    CmdFrameT f;
    f.header = CMD_FRAME_HEADER;
    f.command = CMD_ENABLE_CONF;
    f.data_length = sizeof(CMD_PROTOCOL_VER);
    memcpy(&f.data[0], &CMD_PROTOCOL_VER, sizeof(CMD_PROTOCOL_VER));
    f.footer = CMD_FRAME_FOOTER;
    this->write_cmd_frame_(f);
  };
  auto send_end = [&]() {
    CmdFrameT f;
    f.header = CMD_FRAME_HEADER;
    f.command = CMD_DISABLE_CONF;
    f.data_length = 0;
    f.footer = CMD_FRAME_FOOTER;
    this->write_cmd_frame_(f);
  };
  auto next_gate = [&](uint8_t start) -> int {
    const uint16_t mask = this->op_req_.gate_move_mask | this->op_req_.gate_still_mask;
    for (uint8_t g = start; g < TOTAL_GATES; g++)
      if (mask & (1u << g))
        return g;
    return -1;
  };

  const bool is_write_step = (this->op_step_ == OpStep::kWriteMinMax || this->op_step_ == OpStep::kWriteGate);

  if (!this->op_ack_seen_) {
    if (static_cast<int32_t>(now - this->op_deadline_ms_) < 0)
      return;
    if (!is_write_step && this->op_tries_++ < 1) {
      switch (this->op_step_) {
        case OpStep::kWaitEnable:
          send_enable();
          break;
        case OpStep::kPrereadMinMax:
        case OpStep::kReadMinMax:
          this->send_op_read_min_max_();
          break;
        case OpStep::kPrereadGate:
        case OpStep::kReadGate:
          this->send_op_read_gate_(this->op_gate_idx_);
          break;
        case OpStep::kWaitEnd:
          send_end();
          break;
        default:
          break;
      }
      this->op_deadline_ms_ = now + 400;
      return;
    }
    if (is_write_step) {
      this->op_write_ack_lost_ = true;
      if ((this->op_step_ == OpStep::kWriteMinMax && next_gate(0) >= 0) ||
          (this->op_step_ == OpStep::kWriteGate && next_gate(static_cast<uint8_t>(this->op_gate_idx_ + 1)) >= 0)) {
        this->op_write_partial_ = true;
      }
      this->scratch_config_ = RegConfigT{};
      this->send_op_read_min_max_();
      this->op_step_ = OpStep::kReadMinMax;
      this->op_deadline_ms_ = now + 400;
      this->op_tries_ = 0;
      this->op_rev_++;
      return;
    }
    if (this->op_step_ == OpStep::kWaitEnd) {
      this->op_step_ = OpStep::kIdle;
      std::snprintf(this->op_error_code_, sizeof(this->op_error_code_), "CONFIG_EXIT_FAILED");
      this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
      this->op_has_error_ = true;
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
      return;
    }
    this->start_op_cleanup_(now, (this->op_step_ == OpStep::kReadMinMax || this->op_step_ == OpStep::kReadGate) &&
                                         this->op_kind_ == OpKind::kParamsSet
                                     ? "VERIFY_READBACK_FAILED"
                                     : "ACK_TIMEOUT");
    return;
  }

  uint8_t expect = static_cast<uint8_t>(CMD_DISABLE_CONF);
  switch (this->op_step_) {
    case OpStep::kWaitEnable:
      expect = static_cast<uint8_t>(CMD_ENABLE_CONF);
      break;
    case OpStep::kPrereadMinMax:
    case OpStep::kPrereadGate:
    case OpStep::kReadMinMax:
    case OpStep::kReadGate:
      expect = static_cast<uint8_t>(CMD_READ_ABD_PARAM);
      break;
    case OpStep::kWriteMinMax:
    case OpStep::kWriteGate:
      expect = static_cast<uint8_t>(CMD_WRITE_ABD_PARAM);
      break;
    case OpStep::kWaitEnd:
      expect = static_cast<uint8_t>(CMD_DISABLE_CONF);
      break;
    default:
      break;
  }
  const uint8_t got_cmd = this->op_ack_cmd_;
  const bool got_ok = this->op_ack_ok_;
  this->op_ack_seen_ = false;
  if (got_cmd != expect)
    return;
  if (!got_ok) {
    if (is_write_step && this->op_writes_acked_ > 0) {
      this->op_write_partial_ = true;
      this->scratch_config_ = RegConfigT{};
      this->send_op_read_min_max_();
      this->op_step_ = OpStep::kReadMinMax;
      this->op_deadline_ms_ = now + 400;
      this->op_tries_ = 0;
      this->op_rev_++;
      return;
    }
    if (this->op_step_ == OpStep::kWaitEnd) {
      this->op_step_ = OpStep::kIdle;
      std::snprintf(this->op_error_code_, sizeof(this->op_error_code_), "CONFIG_EXIT_FAILED");
      this->op_result_ = mwcp_host::RadarOpPoll::kFailed;
      this->op_has_error_ = true;
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
      return;
    }
    this->start_op_cleanup_(now, "ACK_FAILED");
    return;
  }

  switch (this->op_step_) {
    case OpStep::kWaitEnable:
      this->scratch_config_ = RegConfigT{};
      if (this->op_kind_ == OpKind::kParamsRead) {
        this->send_op_read_min_max_();
        this->op_step_ = OpStep::kReadMinMax;
      } else {
        this->send_op_read_min_max_();
        this->op_step_ = OpStep::kPrereadMinMax;
      }
      this->op_deadline_ms_ = now + 400;
      this->op_tries_ = 0;
      this->op_rev_++;
      break;
    case OpStep::kPrereadMinMax:
      if (this->cmd_reply_.data_length != 3 || this->cmd_reply_.data[0] > 15 || this->cmd_reply_.data[1] > 15 ||
          this->cmd_reply_.data[0] > this->cmd_reply_.data[1] || this->cmd_reply_.data[2] > 65535u) {
        this->start_op_cleanup_(now, "ACK_INVALID");
        return;
      }
      this->scratch_config_.min_gate = static_cast<uint16_t>(this->cmd_reply_.data[0]);
      this->scratch_config_.max_gate = static_cast<uint16_t>(this->cmd_reply_.data[1]);
      this->scratch_config_.timeout = static_cast<uint16_t>(this->cmd_reply_.data[2]);
      this->op_gate_idx_ = 0;
      this->send_op_read_gate_(0);
      this->op_step_ = OpStep::kPrereadGate;
      this->op_deadline_ms_ = now + 400;
      this->op_tries_ = 0;
      break;
    case OpStep::kPrereadGate:
      if (this->cmd_reply_.data_length != 2 || this->cmd_reply_.data[0] > 1000000000ul ||
          this->cmd_reply_.data[1] > 1000000000ul) {
        this->start_op_cleanup_(now, "ACK_INVALID");
        return;
      }
      this->scratch_config_.move_thresh[this->op_gate_idx_] = this->cmd_reply_.data[0];
      this->scratch_config_.still_thresh[this->op_gate_idx_] = this->cmd_reply_.data[1];
      if (this->op_gate_idx_ + 1 < TOTAL_GATES) {
        this->op_gate_idx_++;
        this->send_op_read_gate_(this->op_gate_idx_);
        this->op_deadline_ms_ = now + 400;
        this->op_tries_ = 0;
      } else {
        this->current_config = this->scratch_config_;
        this->new_config = this->scratch_config_;
        this->params_loaded_ = true;
        this->params_read_ms_ = now;
        if (this->check_params_conflict_()) {
          this->start_op_cleanup_(now, "REVISION_CONFLICT");
          return;
        }
        this->advance_op_write_or_verify_(now);
      }
      break;
    case OpStep::kWriteMinMax: {
      this->op_writes_acked_++;
      const int g = next_gate(0);
      if (g >= 0) {
        this->op_gate_idx_ = static_cast<uint8_t>(g);
        this->send_op_write_gate_(this->op_gate_idx_);
        this->op_step_ = OpStep::kWriteGate;
      } else {
        this->scratch_config_ = RegConfigT{};
        this->send_op_read_min_max_();
        this->op_step_ = OpStep::kReadMinMax;
        this->op_rev_++;
      }
      this->op_deadline_ms_ = now + 400;
      this->op_tries_ = 0;
      break;
    }
    case OpStep::kWriteGate: {
      this->op_writes_acked_++;
      const int g = next_gate(static_cast<uint8_t>(this->op_gate_idx_ + 1));
      if (g >= 0) {
        this->op_gate_idx_ = static_cast<uint8_t>(g);
        this->send_op_write_gate_(this->op_gate_idx_);
      } else {
        this->scratch_config_ = RegConfigT{};
        this->send_op_read_min_max_();
        this->op_step_ = OpStep::kReadMinMax;
        this->op_rev_++;
      }
      this->op_deadline_ms_ = now + 400;
      this->op_tries_ = 0;
      break;
    }
    case OpStep::kReadMinMax:
      if (this->cmd_reply_.data_length != 3 || this->cmd_reply_.data[0] > 15 || this->cmd_reply_.data[1] > 15 ||
          this->cmd_reply_.data[0] > this->cmd_reply_.data[1] || this->cmd_reply_.data[2] > 65535u) {
        this->start_op_cleanup_(now, "ACK_INVALID");
        return;
      }
      this->scratch_config_.min_gate = static_cast<uint16_t>(this->cmd_reply_.data[0]);
      this->scratch_config_.max_gate = static_cast<uint16_t>(this->cmd_reply_.data[1]);
      this->scratch_config_.timeout = static_cast<uint16_t>(this->cmd_reply_.data[2]);
      this->op_gate_idx_ = 0;
      this->send_op_read_gate_(0);
      this->op_step_ = OpStep::kReadGate;
      this->op_deadline_ms_ = now + 400;
      this->op_tries_ = 0;
      break;
    case OpStep::kReadGate:
      if (this->cmd_reply_.data_length != 2 || this->cmd_reply_.data[0] > 1000000000ul ||
          this->cmd_reply_.data[1] > 1000000000ul) {
        this->start_op_cleanup_(now, "ACK_INVALID");
        return;
      }
      this->scratch_config_.move_thresh[this->op_gate_idx_] = this->cmd_reply_.data[0];
      this->scratch_config_.still_thresh[this->op_gate_idx_] = this->cmd_reply_.data[1];
      if (this->op_gate_idx_ + 1 < TOTAL_GATES) {
        this->op_gate_idx_++;
        this->send_op_read_gate_(this->op_gate_idx_);
        this->op_deadline_ms_ = now + 400;
        this->op_tries_ = 0;
      } else {
        this->current_config = this->scratch_config_;
        this->new_config = this->scratch_config_;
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
        send_end();
        this->op_step_ = OpStep::kWaitEnd;
        this->op_deadline_ms_ = now + 400;
        this->op_tries_ = 0;
        this->op_rev_++;
      }
      break;
    case OpStep::kWaitEnd:
      this->last_valid_ms_ = now;
      this->link_expired_sent_ = false;
      this->op_step_ = OpStep::kIdle;
      this->op_result_ = mwcp_host::RadarOpPoll::kSucceeded;
      this->op_has_error_ = false;
      this->op_error_code_[0] = '\0';
      this->op_kind_ = OpKind::kNone;
      this->op_rev_++;
      break;
    default:
      break;
  }
}

bool LD2420Component::mwcp_radar_start_op(const mwcp_host::RadarOpRequest &req, uint32_t now_ms, char *err_code,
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
  if (this->op_step_ != OpStep::kIdle)
    return fail_req("BUSY", "action_id", "Radar command session is busy");

  if (req.kind == mwcp_host::RadarOpKind::kParamsSet) {
    const bool any_basic = req.has_min_gate || req.has_max_gate || req.has_unmanned_duration_s;
    if (!any_basic && req.gate_move_mask == 0 && req.gate_still_mask == 0)
      return fail_req("INVALID_ARGUMENT", "params", "No writable LD2420 parameters provided");
    if (req.has_min_gate && req.min_gate > 15)
      return fail_req("INVALID_ARGUMENT", "min_gate", "min_gate must be 0..15");
    if (req.has_max_gate && req.max_gate > 15)
      return fail_req("INVALID_ARGUMENT", "max_gate", "max_gate must be 0..15");
    if (req.has_min_gate && req.has_max_gate && req.min_gate > req.max_gate)
      return fail_req("INVALID_ARGUMENT", "min_gate", "min_gate cannot exceed max_gate");
    if ((req.has_min_gate || req.has_max_gate) && this->params_loaded_) {
      const uint16_t eff_min = req.has_min_gate ? req.min_gate : this->current_config.min_gate;
      const uint16_t eff_max = req.has_max_gate ? req.max_gate : this->current_config.max_gate;
      if (eff_min > eff_max)
        return fail_req("INVALID_ARGUMENT", "min_gate", "min_gate cannot exceed max_gate");
    }
    if (req.has_unmanned_duration_s && req.unmanned_duration_s > 65535u)
      return fail_req("INVALID_ARGUMENT", "unmanned_duration_s", "timeout must be 0..65535");
    for (uint8_t i = 0; i < TOTAL_GATES; i++) {
      if ((req.gate_move_mask & (1u << i)) != 0 && req.gate_move_val[i] > 1000000000ul)
        return fail_req("INVALID_ARGUMENT", "move_threshold", "Threshold exceeds 1000000000");
      if ((req.gate_still_mask & (1u << i)) != 0 && req.gate_still_val[i] > 1000000000ul)
        return fail_req("INVALID_ARGUMENT", "still_threshold", "Threshold exceeds 1000000000");
    }
  } else if (req.kind != mwcp_host::RadarOpKind::kParamsRead) {
    return fail_req("UNSUPPORTED", "action_id", "Unsupported radar action");
  }

  this->op_req_ = req;
  this->op_kind_ = req.kind == mwcp_host::RadarOpKind::kParamsRead ? OpKind::kParamsRead : OpKind::kParamsSet;
  this->op_has_error_ = false;
  this->op_error_code_[0] = '\0';
  this->op_writes_started_ = false;
  this->op_writes_acked_ = 0;
  this->op_write_ack_lost_ = false;
  this->op_write_partial_ = false;
  this->op_result_ = mwcp_host::RadarOpPoll::kRunning;
  this->scratch_config_ = RegConfigT{};

  CmdFrameT f;
  f.header = CMD_FRAME_HEADER;
  f.command = CMD_ENABLE_CONF;
  f.data_length = sizeof(CMD_PROTOCOL_VER);
  memcpy(&f.data[0], &CMD_PROTOCOL_VER, sizeof(CMD_PROTOCOL_VER));
  f.footer = CMD_FRAME_FOOTER;
  this->write_cmd_frame_(f);
  this->op_step_ = OpStep::kWaitEnable;
  this->op_deadline_ms_ = now_ms + 400;
  this->op_tries_ = 0;
  this->op_rev_++;
  return true;
}

mwcp_host::RadarOpPoll LD2420Component::mwcp_radar_poll_op(uint32_t, char *stage, size_t stage_cap, char *err_code,
                                                           size_t err_code_cap) {
  if (stage && stage_cap > 0) {
    const char *st = "running";
    if (this->op_step_ == OpStep::kWaitEnable || this->op_step_ == OpStep::kPrereadMinMax ||
        this->op_step_ == OpStep::kPrereadGate)
      st = "opening";
    else if (this->op_step_ == OpStep::kWriteMinMax || this->op_step_ == OpStep::kWriteGate)
      st = "writing";
    else if (this->op_step_ == OpStep::kReadMinMax || this->op_step_ == OpStep::kReadGate)
      st = "verifying";
    else if (this->op_step_ == OpStep::kWaitEnd || this->op_step_ == OpStep::kWaitCleanup)
      st = "closing";
    std::snprintf(stage, stage_cap, "%s", st);
  }
  if (this->op_result_ == mwcp_host::RadarOpPoll::kFailed && err_code && err_code_cap > 0)
    std::snprintf(err_code, err_code_cap, "%s", this->op_error_code_[0] ? this->op_error_code_ : "INTERNAL_ERROR");
  return this->op_result_;
}

void LD2420Component::mwcp_on_session_end(uint32_t now_ms) { this->mwcp_radar_cancel_op(now_ms, "SESSION_ENDED"); }

void LD2420Component::mwcp_radar_cancel_op(uint32_t now_ms, const char *reason) {
  if (this->op_step_ != OpStep::kIdle && this->op_step_ != OpStep::kWaitCleanup) {
    this->start_op_cleanup_(now_ms, reason ? reason : "SESSION_ENDED");
  }
}

int LD2420Component::mwcp_radar_format_status(uint32_t, char *out, size_t cap) const {
  const char *ps = "unloaded";
  if (this->op_step_ == OpStep::kReadMinMax || this->op_step_ == OpStep::kReadGate)
    ps = (this->op_kind_ == OpKind::kParamsRead) ? "reading" : "verifying";
  else if (this->op_step_ != OpStep::kIdle)
    ps = (this->op_kind_ == OpKind::kParamsRead) ? "reading" : "writing";
  else if (this->op_has_error_)
    ps = "failed";
  else if (this->params_loaded_)
    ps = "ready";
  char p_err[48] = "null";
  if (this->op_error_code_[0] != '\0')
    std::snprintf(p_err, sizeof(p_err), "\"%s\"", this->op_error_code_);
  static char vals[760];
  std::snprintf(vals, sizeof(vals), "null");
  if (this->params_loaded_) {
    static char m_arr[240];
    static char s_arr[240];
    m_arr[0] = s_arr[0] = '\0';
    for (uint8_t i = 0; i < TOTAL_GATES; i++) {
      char item[16];
      std::snprintf(item, sizeof(item), "%s%lu", i ? "," : "",
                    static_cast<unsigned long>(this->current_config.move_thresh[i]));
      std::strcat(m_arr, item);
      std::snprintf(item, sizeof(item), "%s%lu", i ? "," : "",
                    static_cast<unsigned long>(this->current_config.still_thresh[i]));
      std::strcat(s_arr, item);
    }
    std::snprintf(vals, sizeof(vals),
                  "{\"min_gate\":%u,\"max_gate\":%u,\"unmanned_duration_s\":%u,"
                  "\"move_threshold\":[%s],\"still_threshold\":[%s]}",
                  static_cast<unsigned>(this->current_config.min_gate),
                  static_cast<unsigned>(this->current_config.max_gate),
                  static_cast<unsigned>(this->current_config.timeout), m_arr, s_arr);
  }
  char read_ms_buf[20] = "null";
  if (this->params_loaded_)
    std::snprintf(read_ms_buf, sizeof(read_ms_buf), "%lu", static_cast<unsigned long>(this->params_read_ms_));
  const bool eng_on = this->get_mode_() == CMD_SYSTEM_MODE_ENERGY;
  return std::snprintf(
      out, cap,
      "\"radar_engineering\":{\"supported\":false,\"active\":%s,\"state\":\"%s\",\"last_error\":null,"
      "\"updated_ms\":0},\"radar_params\":{\"supported\":true,\"model\":\"ld2420\",\"state\":\"%s\",\"read_ms\":%s,"
      "\"last_error\":%s,\"values\":%s}",
      eng_on ? "true" : "false", eng_on ? "energy_mode" : "simple_mode", ps, read_ms_buf, p_err, vals);
}

bool LD2420Component::mwcp_radar_sync_thresholds(mwcp_host::RadarView *view) const {
  if (!view || !this->params_loaded_)
    return false;
  view->has_gate_threshold = true;
  view->threshold_n = TOTAL_GATES;
  view->threshold_ms = this->params_read_ms_;
  for (uint8_t i = 0; i < TOTAL_GATES; i++) {
    view->gate_move_th[i] = this->current_config.move_thresh[i];
    view->gate_still_th[i] = this->current_config.still_thresh[i];
  }
  return true;
}

void LD2420Component::inject_mock_data(const std::string &data) {
  if (data == "0" || data == "reset") {
    this->mock_active_until_ = 0;
    ESP_LOGD(TAG, "Mock data disabled, resuming normal hardware UART");
    return;
  }

  this->mock_active_until_ = millis() + 10000;
  for (size_t i = 0; i + 1 < data.length(); i += 2) {
    while (i + 1 < data.length() && data[i] == ' ')
      i++;
    if (i + 1 >= data.length())
      break;
    const std::string byte_str = data.substr(i, 2);
    this->readline_((uint8_t) strtol(byte_str.c_str(), nullptr, 16), this->buffer_data_, MAX_LINE_LENGTH);
  }
}

}  // namespace esphome::ld2420
