#pragma once
namespace esphome { namespace binary_sensor {
class BinarySensor {
 public:
  void publish_state(bool next) { state = next; known_ = true; }
  bool has_state() const { return known_; }
  bool state = false;
 private:
  bool known_ = false;
};
}}
