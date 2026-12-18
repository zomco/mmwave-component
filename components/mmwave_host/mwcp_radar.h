#pragma once
#ifndef MWCP_HOST_MWCP_RADAR_H
#define MWCP_HOST_MWCP_RADAR_H

#include "mwcp_service.h"

#include <cctype>
#include <cstdio>
#include <cstring>

namespace esphome {
namespace mmwave_host {

/// Format Hi-Link 8-byte 0x00A0 version payload (2B major + 4B minor BCD bytes).
inline bool format_hilink_fw_bcd(char *out, size_t cap, uint8_t major_hi, uint8_t major_lo, uint8_t m3, uint8_t m2,
                                 uint8_t m1, uint8_t m0) {
  if (out == nullptr || cap == 0)
    return false;
  const int n = std::snprintf(out, cap, "V%X.%02X.%02X%02X%02X%02X", major_hi, major_lo, m3, m2, m1, m0);
  if (n <= 0 || static_cast<size_t>(n) >= cap) {
    out[0] = '\0';
    return false;
  }
  return true;
}

/// Format major.minor.patch numeric version (e.g. "V1.1.0" or "4.2.3").
inline bool format_fw_triplet(char *out, size_t cap, const char *prefix, uint16_t major, uint16_t minor,
                              uint16_t patch) {
  if (out == nullptr || cap == 0)
    return false;
  const int n = std::snprintf(out, cap, "%s%u.%u.%u", prefix != nullptr ? prefix : "", static_cast<unsigned>(major),
                              static_cast<unsigned>(minor), static_cast<unsigned>(patch));
  if (n <= 0 || static_cast<size_t>(n) >= cap) {
    out[0] = '\0';
    return false;
  }
  return true;
}

/// Trim ASCII whitespace / trailing NUL from raw payload and accept printable ASCII only.
inline bool sanitize_ascii_fw(const uint8_t *raw, size_t raw_len, char *out, size_t cap) {
  if (out == nullptr || cap == 0)
    return false;
  out[0] = '\0';
  if (raw == nullptr || raw_len == 0)
    return false;
  size_t len = 0;
  while (len < raw_len && raw[len] != '\0')
    len++;
  auto is_ws = [](uint8_t b) { return b == ' ' || b == '\t' || b == '\r' || b == '\n'; };
  size_t start = 0;
  while (start < len && is_ws(raw[start]))
    start++;
  size_t end = len;
  while (end > start && is_ws(raw[end - 1]))
    end--;
  if (end <= start)
    return false;
  const size_t n = end - start;
  if (n >= cap)
    return false;
  for (size_t i = start; i < end; i++) {
    if (raw[i] < 0x20 || raw[i] >= 0x7F)
      return false;
  }
  std::memcpy(out, raw + start, n);
  out[n] = '\0';
  return true;
}

/// Model adapter. Session, codec, jobs and storage stay in the host.
/// A model reports one legal frame through mwcp_set_observer; it does not
/// invent a second protocol.
class MwcpRadar {
 public:
  virtual ~MwcpRadar() = default;
  virtual const char *mwcp_configured_model() const = 0;
  virtual const char *mwcp_dimension() const = 0;
  virtual int mwcp_max_targets() const = 0;
  virtual uint32_t mwcp_features() const = 0;
  virtual void mwcp_set_observer(mwcp_host::MwcpObserver fn, void *user) = 0;
  virtual bool mwcp_is_r60() const { return false; }
  virtual void mwcp_set_applying(bool) {}
  virtual void mwcp_apply_install(float, float, float, float, float, float) {}
  virtual void mwcp_apply_range(const mwcp_host::RangeConfig &) {}
  virtual void mwcp_clear_boundary() {}
  virtual void mwcp_add_boundary_point(float, float) {}
  virtual void mwcp_clear_area(uint8_t) {}
  virtual void mwcp_add_area_point(uint8_t, float, float) {}
  virtual bool mwcp_export_legacy(mwcp_host::LegacyInstall *) { return false; }
  /// 0 after the model accepted a reset command. -1 when this model has no reset.
  virtual int mwcp_reset_module() { return -1; }
  /// Cached radar module firmware version string, or nullptr when unavailable.
  virtual const char *mwcp_radar_firmware_version() const { return nullptr; }
  /// Monotonic counter bumped whenever the cached radar firmware version changes.
  virtual uint32_t mwcp_radar_firmware_revision() const { return 0; }
  /// Bitmask of mwcp_host::kRadarOp* actions supported by this radar adapter.
  virtual uint32_t mwcp_radar_op_caps() const { return 0; }
  /// Start a non-blocking radar action (engineering toggle, params read, validated write+readback).
  virtual bool mwcp_radar_start_op(const mwcp_host::RadarOpRequest &, uint32_t, char *err_code, size_t err_code_cap,
                                   char *, size_t, char *, size_t) {
    if (err_code != nullptr && err_code_cap > 0)
      std::snprintf(err_code, err_code_cap, "UNSUPPORTED");
    return false;
  }
  virtual mwcp_host::RadarOpPoll mwcp_radar_poll_op(uint32_t, char *, size_t, char *, size_t) {
    return mwcp_host::RadarOpPoll::kIdle;
  }
  virtual void mwcp_on_session_end(uint32_t) {}
  virtual void mwcp_radar_cancel_op(uint32_t, const char *) {}
  virtual uint32_t mwcp_radar_op_revision() const { return 0; }
  virtual int mwcp_radar_format_status(uint32_t, char *, size_t) const { return 0; }
  virtual bool mwcp_radar_sync_thresholds(mwcp_host::RadarView *) const { return false; }
};

}  // namespace mmwave_host
}  // namespace esphome
#endif
