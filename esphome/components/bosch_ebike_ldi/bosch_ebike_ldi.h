#pragma once

#ifdef USE_ESP32

#include "esphome/core/component.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "livedata_decoder.h"
#include <string>
#include <utility>
#include <vector>
#include <cstdint>

namespace esphome {
namespace bosch_ebike_ldi {

extern const uint8_t LDI_SERVICE_UUID128[16];
extern const uint8_t LDI_LIVE_DATA_CHR_UUID128[16];
static constexpr uint16_t LDI_APPEARANCE_CYCLING = 0x0480;

// Values from the phone-style read cycle that map to one data ID each; the
// IDs and scales are in EXTRA_DEFS in bosch_ebike_ldi.cpp.
enum ExtraValue : uint8_t {
  EXTRA_OPERATING_HOURS,         // 0x1819
  EXTRA_CAPACITY,                // 0x00b4
  EXTRA_HEALTH,                  // 0x00d8
  EXTRA_CHARGE_CYCLES,           // 0x0096
  EXTRA_CYCLES_ON_BIKE,          // 0x00b0
  EXTRA_CYCLES_OFF_BIKE,         // 0x00b1
  EXTRA_REMAINING_ENERGY,        // 0x0092
  EXTRA_REMAINING_ENERGY_RIDER,  // 0x0091
  EXTRA_PACK_VOLTAGE,            // 0x008c
  EXTRA_THERMAL_PROTECTION,      // 0x009d
  EXTRA_ASSIST_MODE,             // 0x1809 (published via the text sensor)
  EXTRA_COUNT,
};

class BoschEbikeLdi : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override;

  void set_device_name(const std::string &name) { this->device_name_ = name; }
  void set_energy_read_interval(uint32_t ms) { this->energy_read_interval_ms_ = ms; }
  void set_energy_first_delay(uint32_t ms) { this->energy_first_delay_ms_ = ms; }
  void set_energy_retry_interval(uint32_t ms) { this->energy_retry_interval_ms_ = ms; }
  void set_energy_retry_count(uint8_t n) { this->energy_retry_count_ = n; }

  // ---- Sensor wiring (set from sensor.py / binary_sensor.py codegen) ----
  void set_speed_sensor(sensor::Sensor *s)              { speed_sensor_ = s; }
  void set_cadence_sensor(sensor::Sensor *s)            { cadence_sensor_ = s; }
  void set_rider_power_sensor(sensor::Sensor *s)        { rider_power_sensor_ = s; }
  void set_rider_torque_sensor(sensor::Sensor *s)       { rider_torque_sensor_ = s; }
  void set_ambient_brightness_sensor(sensor::Sensor *s) { ambient_brightness_sensor_ = s; }
  void set_battery_soc_sensor(sensor::Sensor *s)        { battery_soc_sensor_ = s; }
  void set_odometer_sensor(sensor::Sensor *s)           { odometer_sensor_ = s; }
  void set_energy_delivered_sensor(sensor::Sensor *s)   { energy_delivered_sensor_ = s; }
  void set_live_data_age_sensor(sensor::Sensor *s)      { live_data_age_sensor_ = s; }
  // Battery / drive unit values from the same phone-style read cycle.
  void set_operating_hours_sensor(sensor::Sensor *s)    { extra_sensors_[EXTRA_OPERATING_HOURS] = s; }
  void set_battery_capacity_sensor(sensor::Sensor *s)   { extra_sensors_[EXTRA_CAPACITY] = s; }
  void set_battery_health_sensor(sensor::Sensor *s)     { extra_sensors_[EXTRA_HEALTH] = s; }
  void set_charge_cycles_sensor(sensor::Sensor *s)      { extra_sensors_[EXTRA_CHARGE_CYCLES] = s; }
  void set_charge_cycles_on_bike_sensor(sensor::Sensor *s)  { extra_sensors_[EXTRA_CYCLES_ON_BIKE] = s; }
  void set_charge_cycles_off_bike_sensor(sensor::Sensor *s) { extra_sensors_[EXTRA_CYCLES_OFF_BIKE] = s; }
  void set_remaining_energy_sensor(sensor::Sensor *s)   { extra_sensors_[EXTRA_REMAINING_ENERGY] = s; }
  void set_remaining_energy_for_rider_sensor(sensor::Sensor *s) {
    extra_sensors_[EXTRA_REMAINING_ENERGY_RIDER] = s;
  }
  void set_pack_voltage_sensor(sensor::Sensor *s)       { extra_sensors_[EXTRA_PACK_VOLTAGE] = s; }
  void set_thermal_protection_time_sensor(sensor::Sensor *s) {
    extra_sensors_[EXTRA_THERMAL_PROTECTION] = s;
  }
  // Current assist mode name (text_sensor.py).
  void set_assist_mode_text_sensor(text_sensor::TextSensor *s) { assist_mode_text_sensor_ = s; }
  // Motor energy in one assist mode (0x108c field 2, probably Wh).
  void add_assist_mode_energy_sensor(const std::string &mode, sensor::Sensor *s) {
    mode_energy_sensors_.emplace_back(mode, s);
  }
  // Distance ridden in one assist mode; `mode` is the display name (e.g.
  // "ECO+", "OFF") or the internal mode ID (e.g. "A100ECOP37").
  void add_assist_mode_distance_sensor(const std::string &mode, sensor::Sensor *s) {
    mode_distance_sensors_.emplace_back(mode, s);
  }

  void set_connected_sensor(binary_sensor::BinarySensor *s)         { connected_sensor_ = s; }
  void set_light_sensor(binary_sensor::BinarySensor *s)             { light_sensor_ = s; }
  void set_system_locked_sensor(binary_sensor::BinarySensor *s)     { system_locked_sensor_ = s; }
  void set_charger_connected_sensor(binary_sensor::BinarySensor *s) { charger_connected_sensor_ = s; }
  void set_light_reserve_sensor(binary_sensor::BinarySensor *s)     { light_reserve_sensor_ = s; }
  void set_diagnosis_active_sensor(binary_sensor::BinarySensor *s)  { diagnosis_active_sensor_ = s; }
  void set_bike_in_motion_sensor(binary_sensor::BinarySensor *s)    { bike_in_motion_sensor_ = s; }

  // ---- Called from NimBLE callback context ----
  void on_connect_state_change(bool connected);
  void on_live_data_notify(const uint8_t *data, size_t len);
  // Battery data ID 0x009c (lifetime energy delivered, Wh), read over a
  // short phone-style connection to the bike, see esphome/ENERGY.md.
  void on_energy_delivered_wh(uint32_t wh);

  void clear_bonding();

  // Open the discoverable pairing window (default 5 min). While it is open the
  // bridge advertises with the LDI service solicitation so a Flow app can add
  // it; outside the window the bridge advertises privately (no solicitation,
  // non-discoverable, whitelist) so it is invisible to other users' Flow apps
  // while the bonded bike can still reconnect. Exposed as an HA button.
  void start_pairing();
  // True while the pairing window is open (for an HA status binary_sensor).
  bool is_pairing();

  // Master advertising toggle (HA switch, default ON). When OFF the bridge
  // only advertises during a pairing window (boot 5 min / button) and is
  // otherwise fully silent; when ON it additionally does private reconnect
  // advertising to the bonded bike. The 5-minute boot window runs regardless.
  void set_advertising_enabled(bool enabled);
  bool advertising_enabled();

 protected:
  std::string device_name_{"HA eBike Bridge"};
  uint32_t energy_read_interval_ms_{60 * 1000};
  uint32_t energy_first_delay_ms_{12000};
  uint32_t energy_retry_interval_ms_{10000};
  uint8_t energy_retry_count_{5};

  // Connection state plumbing
  bool pending_connected_state_{false};
  bool last_published_connected_{false};
  bool connection_dirty_{false};

  // Last decoded values (held across notifications since fields may be sparse)
  LiveData latest_;
  LiveData published_;  // what was last published, to skip repeats
  bool data_dirty_{false};
  uint32_t energy_delivered_wh_{0};
  bool energy_dirty_{false};
  // millis() of the last decoded live-data notification (0 = none yet).
  // Written from the NimBLE host task, read in loop().
  volatile uint32_t last_live_data_ms_{0};
  uint32_t last_age_publish_ms_{0};

  // Sensors
  sensor::Sensor *speed_sensor_{nullptr};
  sensor::Sensor *cadence_sensor_{nullptr};
  sensor::Sensor *rider_power_sensor_{nullptr};
  sensor::Sensor *rider_torque_sensor_{nullptr};
  sensor::Sensor *ambient_brightness_sensor_{nullptr};
  sensor::Sensor *battery_soc_sensor_{nullptr};
  sensor::Sensor *odometer_sensor_{nullptr};
  sensor::Sensor *energy_delivered_sensor_{nullptr};
  sensor::Sensor *live_data_age_sensor_{nullptr};
  std::vector<std::pair<std::string, sensor::Sensor *>> mode_distance_sensors_;
  std::vector<std::pair<std::string, sensor::Sensor *>> mode_energy_sensors_;
  sensor::Sensor *extra_sensors_[EXTRA_COUNT]{};
  text_sensor::TextSensor *assist_mode_text_sensor_{nullptr};

  binary_sensor::BinarySensor *connected_sensor_{nullptr};
  binary_sensor::BinarySensor *light_sensor_{nullptr};
  binary_sensor::BinarySensor *system_locked_sensor_{nullptr};
  binary_sensor::BinarySensor *charger_connected_sensor_{nullptr};
  binary_sensor::BinarySensor *light_reserve_sensor_{nullptr};
  binary_sensor::BinarySensor *diagnosis_active_sensor_{nullptr};
  binary_sensor::BinarySensor *bike_in_motion_sensor_{nullptr};

  void publish_decoded_();
  // Lifetime-energy read cycle (pause LDI -> read -> resume), from loop().
  void energy_loop_();
  void publish_mode_distances_();
  void publish_extra_values_();
  uint16_t extra_read_mask_() const;
  bool wants_modes_() const;
  bool wants_phone_style_reads_() const;
};

}  // namespace bosch_ebike_ldi
}  // namespace esphome

#endif
