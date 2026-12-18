#pragma once

#ifdef USE_ESP32

#include "esphome/core/component.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include <cstdint>
#include <string>

namespace esphome {
namespace ebike_dashboard {

// Serves a single self-contained HTML page. The page itself opens the web
// server's /events stream; this class only tells it which entity names to
// look for, so nothing here runs per sensor update.
class EbikeDashboard : public AsyncWebHandler, public Component {
 public:
  explicit EbikeDashboard(web_server_base::WebServerBase *base) : base_(base) {}

  void set_path(const char *path) { this->path_ = path; }
  void set_history_seconds(uint32_t seconds) { this->history_s_ = seconds; }
  void set_speed_sensor(sensor::Sensor *s) { this->speed_ = s; }
  void set_cadence_sensor(sensor::Sensor *s) { this->cadence_ = s; }
  void set_power_sensor(sensor::Sensor *s) { this->power_ = s; }
  void set_torque_sensor(sensor::Sensor *s) { this->torque_ = s; }
  void set_battery_sensor(sensor::Sensor *s) { this->battery_ = s; }
  void set_odometer_sensor(sensor::Sensor *s) { this->odometer_ = s; }
  void set_connected_sensor(binary_sensor::BinarySensor *s) { this->connected_ = s; }
  void set_system_stats(bool enabled) { this->system_stats_ = enabled; }

  void setup() override;
  void dump_config() override;
  // After web_server_base, like the web_server component itself.
  float get_setup_priority() const override { return setup_priority::WIFI - 1.0f; }

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  void sample_cpu_();
  void send_page_(AsyncWebServerRequest *request);
  void send_sys_(AsyncWebServerRequest *request);

  web_server_base::WebServerBase *base_;
  const char *path_{"/dash"};
  uint32_t history_s_{300};
  sensor::Sensor *speed_{nullptr};
  sensor::Sensor *cadence_{nullptr};
  sensor::Sensor *power_{nullptr};
  sensor::Sensor *torque_{nullptr};
  sensor::Sensor *battery_{nullptr};
  sensor::Sensor *odometer_{nullptr};
  binary_sensor::BinarySensor *connected_{nullptr};
  bool system_stats_{false};
  std::string sys_path_;
  // CPU load per core in percent (-1 = not measured yet / unsupported),
  // derived from the idle task run time between two samples.
  int8_t cpu_load_[2]{-1, -1};
  uint32_t last_idle_[2]{0, 0};
  uint32_t last_time_{0};
};

}  // namespace ebike_dashboard
}  // namespace esphome

#endif  // USE_ESP32
