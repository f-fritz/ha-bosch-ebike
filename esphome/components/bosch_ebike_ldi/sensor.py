"""Numeric sensors for Bosch eBike LDI bridge (v0.2)."""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import sensor
from esphome.const import (
    DEVICE_CLASS_BATTERY,
    DEVICE_CLASS_DISTANCE,
    DEVICE_CLASS_ENERGY,
    DEVICE_CLASS_ILLUMINANCE,
    DEVICE_CLASS_POWER,
    DEVICE_CLASS_SPEED,
    ENTITY_CATEGORY_DIAGNOSTIC,
    STATE_CLASS_MEASUREMENT,
    STATE_CLASS_TOTAL_INCREASING,
    UNIT_KILOMETER,
    UNIT_KILOWATT_HOURS,
    UNIT_LUX,
    UNIT_PERCENT,
    UNIT_WATT,
)

from . import BoschEbikeLdi

CONF_BOSCH_EBIKE_LDI_ID = "bosch_ebike_ldi_id"

CONF_SPEED = "speed"
CONF_CADENCE = "cadence"
CONF_RIDER_POWER = "rider_power"
CONF_RIDER_TORQUE = "rider_torque"
CONF_AMBIENT_BRIGHTNESS = "ambient_brightness"
CONF_BATTERY_SOC = "battery_soc"
CONF_ODOMETER = "odometer"
CONF_ENERGY_DELIVERED = "energy_delivered"
CONF_LIVE_DATA_AGE = "live_data_age"
CONF_ASSIST_MODE_DISTANCES = "assist_mode_distances"
CONF_DRIVE_UNIT_OPERATING_HOURS = "drive_unit_operating_hours"
CONF_BATTERY_CAPACITY = "battery_capacity"
CONF_BATTERY_HEALTH = "battery_health"
CONF_CHARGE_CYCLES = "charge_cycles"
CONF_CHARGE_CYCLES_ON_BIKE = "charge_cycles_on_bike"
CONF_CHARGE_CYCLES_OFF_BIKE = "charge_cycles_off_bike"
CONF_REMAINING_ENERGY = "remaining_energy"
CONF_REMAINING_ENERGY_FOR_RIDER = "remaining_energy_for_rider"
CONF_PACK_VOLTAGE = "pack_voltage"
CONF_THERMAL_PROTECTION_TIME = "thermal_protection_time"
CONF_ASSIST_MODE_ENERGIES = "assist_mode_energies"
CONF_MODE = "mode"

UNIT_KMH = "km/h"
UNIT_RPM = "rpm"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_BOSCH_EBIKE_LDI_ID): cv.use_id(BoschEbikeLdi),
        cv.Optional(CONF_SPEED): sensor.sensor_schema(
            unit_of_measurement=UNIT_KMH,
            accuracy_decimals=2,
            device_class=DEVICE_CLASS_SPEED,
            state_class=STATE_CLASS_MEASUREMENT,
        ),
        cv.Optional(CONF_CADENCE): sensor.sensor_schema(
            unit_of_measurement=UNIT_RPM,
            accuracy_decimals=0,
            state_class=STATE_CLASS_MEASUREMENT,
            icon="mdi:rotate-right",
        ),
        cv.Optional(CONF_RIDER_POWER): sensor.sensor_schema(
            unit_of_measurement=UNIT_WATT,
            accuracy_decimals=0,
            device_class=DEVICE_CLASS_POWER,
            state_class=STATE_CLASS_MEASUREMENT,
        ),
        # Computed on the bridge, not sent by the bike: rider power divided
        # by crank angular velocity (average over a crank turn). Reads 0
        # below 10 rpm.
        cv.Optional(CONF_RIDER_TORQUE): sensor.sensor_schema(
            unit_of_measurement="Nm",
            accuracy_decimals=1,
            state_class=STATE_CLASS_MEASUREMENT,
            icon="mdi:axis-z-rotate-clockwise",
        ),
        cv.Optional(CONF_AMBIENT_BRIGHTNESS): sensor.sensor_schema(
            unit_of_measurement=UNIT_LUX,
            accuracy_decimals=1,
            device_class=DEVICE_CLASS_ILLUMINANCE,
            state_class=STATE_CLASS_MEASUREMENT,
        ),
        cv.Optional(CONF_BATTERY_SOC): sensor.sensor_schema(
            unit_of_measurement=UNIT_PERCENT,
            accuracy_decimals=0,
            device_class=DEVICE_CLASS_BATTERY,
            state_class=STATE_CLASS_MEASUREMENT,
        ),
        cv.Optional(CONF_ODOMETER): sensor.sensor_schema(
            unit_of_measurement=UNIT_KILOMETER,
            accuracy_decimals=1,
            device_class=DEVICE_CLASS_DISTANCE,
            state_class=STATE_CLASS_TOTAL_INCREASING,
            icon="mdi:counter",
        ),
        # Diagnostic: seconds since the bike last sent live data (published
        # every 10 s). Stays low while data flows; climbs when it stalls even
        # though "Connected" is still on.
        cv.Optional(CONF_LIVE_DATA_AGE): sensor.sensor_schema(
            unit_of_measurement="s",
            accuracy_decimals=0,
            device_class="duration",
            state_class=STATE_CLASS_MEASUREMENT,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            icon="mdi:timer-sand",
        ),
        # Lifetime energy the battery has delivered. Not part of the LDI spec;
        # read from Bosch's proprietary 0x0010 service over a short,
        # phone-style connection to the bike (esphome/ENERGY.md).
        cv.Optional(CONF_ENERGY_DELIVERED): sensor.sensor_schema(
            unit_of_measurement=UNIT_KILOWATT_HOURS,
            accuracy_decimals=3,
            device_class=DEVICE_CLASS_ENERGY,
            state_class=STATE_CLASS_TOTAL_INCREASING,
            icon="mdi:battery-arrow-down",
        ),
        # Distance ridden in each assist mode (incl. OFF), read in the same
        # phone-style read cycle as energy_delivered. `mode` is the name shown
        # on the display (e.g. "ECO+") or the internal mode ID; the log lists
        # all modes the bike reports.
        # Battery / drive unit values from the same read cycle (ENERGY.md).
        cv.Optional(CONF_DRIVE_UNIT_OPERATING_HOURS): sensor.sensor_schema(
            unit_of_measurement="h",
            accuracy_decimals=0,
            device_class="duration",
            state_class=STATE_CLASS_TOTAL_INCREASING,
            icon="mdi:engine",
        ),
        cv.Optional(CONF_BATTERY_CAPACITY): sensor.sensor_schema(
            unit_of_measurement="Wh",
            accuracy_decimals=1,
            device_class="energy_storage",
            state_class=STATE_CLASS_MEASUREMENT,
            icon="mdi:battery-high",
        ),
        cv.Optional(CONF_BATTERY_HEALTH): sensor.sensor_schema(
            unit_of_measurement=UNIT_PERCENT,
            accuracy_decimals=0,
            state_class=STATE_CLASS_MEASUREMENT,
            icon="mdi:battery-heart-variant",
        ),
        cv.Optional(CONF_CHARGE_CYCLES): sensor.sensor_schema(
            accuracy_decimals=1,
            state_class=STATE_CLASS_TOTAL_INCREASING,
            icon="mdi:battery-sync",
        ),
        cv.Optional(CONF_CHARGE_CYCLES_ON_BIKE): sensor.sensor_schema(
            accuracy_decimals=1,
            state_class=STATE_CLASS_TOTAL_INCREASING,
            icon="mdi:battery-sync",
        ),
        cv.Optional(CONF_CHARGE_CYCLES_OFF_BIKE): sensor.sensor_schema(
            accuracy_decimals=1,
            state_class=STATE_CLASS_TOTAL_INCREASING,
            icon="mdi:battery-sync-outline",
        ),
        # Energy left in the battery, and the part usable by the rider
        # (smaller: excludes a reserve).
        cv.Optional(CONF_REMAINING_ENERGY): sensor.sensor_schema(
            unit_of_measurement="Wh",
            accuracy_decimals=1,
            device_class="energy_storage",
            state_class=STATE_CLASS_MEASUREMENT,
            icon="mdi:battery-medium",
        ),
        cv.Optional(CONF_REMAINING_ENERGY_FOR_RIDER): sensor.sensor_schema(
            unit_of_measurement="Wh",
            accuracy_decimals=1,
            device_class="energy_storage",
            state_class=STATE_CLASS_MEASUREMENT,
            icon="mdi:battery-medium",
        ),
        # Unverified over BLE so far (only seen via USB diagnosis).
        cv.Optional(CONF_PACK_VOLTAGE): sensor.sensor_schema(
            unit_of_measurement="V",
            accuracy_decimals=2,
            device_class="voltage",
            state_class=STATE_CLASS_MEASUREMENT,
        ),
        cv.Optional(CONF_THERMAL_PROTECTION_TIME): sensor.sensor_schema(
            unit_of_measurement="s",
            accuracy_decimals=0,
            device_class="duration",
            state_class=STATE_CLASS_TOTAL_INCREASING,
            icon="mdi:thermometer-alert",
        ),
        # Motor energy per assist mode (0x108c field 2, most likely Wh;
        # unverified). Same `mode` matching as assist_mode_distances.
        cv.Optional(CONF_ASSIST_MODE_ENERGIES): cv.ensure_list(
            sensor.sensor_schema(
                unit_of_measurement="Wh",
                accuracy_decimals=0,
                device_class="energy",
                state_class=STATE_CLASS_TOTAL_INCREASING,
                icon="mdi:lightning-bolt",
            ).extend({cv.Required(CONF_MODE): cv.string_strict})
        ),
        cv.Optional(CONF_ASSIST_MODE_DISTANCES): cv.ensure_list(
            sensor.sensor_schema(
                unit_of_measurement=UNIT_KILOMETER,
                accuracy_decimals=1,
                device_class=DEVICE_CLASS_DISTANCE,
                state_class=STATE_CLASS_TOTAL_INCREASING,
                icon="mdi:map-marker-distance",
            ).extend({cv.Required(CONF_MODE): cv.string_strict})
        ),
    }
)

_SETTERS = {
    CONF_SPEED: "set_speed_sensor",
    CONF_CADENCE: "set_cadence_sensor",
    CONF_RIDER_POWER: "set_rider_power_sensor",
    CONF_RIDER_TORQUE: "set_rider_torque_sensor",
    CONF_AMBIENT_BRIGHTNESS: "set_ambient_brightness_sensor",
    CONF_BATTERY_SOC: "set_battery_soc_sensor",
    CONF_ODOMETER: "set_odometer_sensor",
    CONF_ENERGY_DELIVERED: "set_energy_delivered_sensor",
    CONF_LIVE_DATA_AGE: "set_live_data_age_sensor",
    CONF_DRIVE_UNIT_OPERATING_HOURS: "set_operating_hours_sensor",
    CONF_BATTERY_CAPACITY: "set_battery_capacity_sensor",
    CONF_BATTERY_HEALTH: "set_battery_health_sensor",
    CONF_CHARGE_CYCLES: "set_charge_cycles_sensor",
    CONF_CHARGE_CYCLES_ON_BIKE: "set_charge_cycles_on_bike_sensor",
    CONF_CHARGE_CYCLES_OFF_BIKE: "set_charge_cycles_off_bike_sensor",
    CONF_REMAINING_ENERGY: "set_remaining_energy_sensor",
    CONF_REMAINING_ENERGY_FOR_RIDER: "set_remaining_energy_for_rider_sensor",
    CONF_PACK_VOLTAGE: "set_pack_voltage_sensor",
    CONF_THERMAL_PROTECTION_TIME: "set_thermal_protection_time_sensor",
}


async def to_code(config):
    parent = await cg.get_variable(config[CONF_BOSCH_EBIKE_LDI_ID])
    for key, setter in _SETTERS.items():
        if key in config:
            sens = await sensor.new_sensor(config[key])
            cg.add(getattr(parent, setter)(sens))
    for conf in config.get(CONF_ASSIST_MODE_DISTANCES, []):
        sens = await sensor.new_sensor(conf)
        cg.add(parent.add_assist_mode_distance_sensor(conf[CONF_MODE], sens))
    for conf in config.get(CONF_ASSIST_MODE_ENERGIES, []):
        sens = await sensor.new_sensor(conf)
        cg.add(parent.add_assist_mode_energy_sensor(conf[CONF_MODE], sens))
