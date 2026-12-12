#pragma once
#include <stdint.h>
namespace esphome {
inline uint32_t &host_test_millis() {
  static uint32_t now = 5000;
  return now;
}
inline uint32_t millis() { return host_test_millis(); }
class Component {
 public:
  virtual ~Component() = default;
  virtual void setup() {}
  virtual void loop() {}
  virtual void dump_config() {}
};
}
