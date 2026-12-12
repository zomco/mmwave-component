#pragma once
namespace esphome { namespace sensor {
class Sensor {
 public:
  void publish_state(float) {}
  bool has_state() const { return false; }
  float state = 0;
};
}}
