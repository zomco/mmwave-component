#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vector>
namespace esphome { namespace uart {
class UARTDevice {
 public:
  void test_supply(const uint8_t *data, size_t count) { buffer_.insert(buffer_.end(), data, data + count); }
  size_t available() { return buffer_.size(); }
  bool read_byte(uint8_t *out) {
    if (buffer_.empty()) return false;
    *out = buffer_.front();
    buffer_.erase(buffer_.begin());
    return true;
  }
 private:
  std::vector<uint8_t> buffer_;
};
}}
