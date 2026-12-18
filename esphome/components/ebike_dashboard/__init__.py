"""Live ride dashboard page served by the bridge's own web server.

Adds one extra page (default /dash) next to the regular ESPHome web UI. The
page is plain ES5 + canvas so it runs on old tablets (e.g. iPad Air 1 /
iOS 12) and reads the values from the web server's existing /events stream,
so it updates as soon as a sensor publishes.

Optionally it also shows the bridge's own CPU and memory load. Those come from
a small JSON endpoint of this component (<path>/sys), not from sensors, so
they never reach MQTT or Home Assistant.
"""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import core
from esphome.components import binary_sensor, sensor, web_server_base
from esphome.components.esp32 import add_idf_sdkconfig_option
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
from esphome.const import CONF_ID, CONF_PATH

CODEOWNERS = ["@f-fritz"]
# web_server provides the /events stream the page reads from.
DEPENDENCIES = ["esp32", "web_server"]
AUTO_LOAD = ["web_server_base", "sensor", "binary_sensor"]

ebike_dashboard_ns = cg.esphome_ns.namespace("ebike_dashboard")
EbikeDashboard = ebike_dashboard_ns.class_("EbikeDashboard", cg.Component)

CONF_HISTORY = "history"
CONF_SPEED = "speed"
CONF_CADENCE = "cadence"
CONF_POWER = "power"
CONF_TORQUE = "torque"
CONF_BATTERY = "battery"
CONF_ODOMETER = "odometer"
CONF_CONNECTED = "connected"
CONF_SYSTEM_STATS = "system_stats"

_SENSORS = {
    CONF_SPEED: "set_speed_sensor",
    CONF_CADENCE: "set_cadence_sensor",
    CONF_POWER: "set_power_sensor",
    CONF_TORQUE: "set_torque_sensor",
    CONF_BATTERY: "set_battery_sensor",
    CONF_ODOMETER: "set_odometer_sensor",
}


def _validate_path(value):
    value = cv.string_strict(value)
    if not value.startswith("/") or value == "/":
        raise cv.Invalid("path must start with '/' and must not be '/' itself")
    return value


CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(EbikeDashboard),
        cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(
            web_server_base.WebServerBase
        ),
        cv.Optional(CONF_PATH, default="/dash"): _validate_path,
        # Time span of the small history graphs (kept in the browser only).
        cv.Optional(CONF_HISTORY, default="5min"): cv.All(
            cv.positive_time_period_seconds,
            cv.Range(min=core.TimePeriod(seconds=30), max=core.TimePeriod(minutes=30)),
        ),
        cv.Optional(CONF_SPEED): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_CADENCE): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_POWER): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_TORQUE): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_BATTERY): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_ODOMETER): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_CONNECTED): cv.use_id(binary_sensor.BinarySensor),
        # CPU load per core and heap usage of the bridge, shown in the top bar.
        cv.Optional(CONF_SYSTEM_STATS, default=True): cv.boolean,
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
    var = cg.new_Pvariable(config[CONF_ID], base)
    await cg.register_component(var, config)
    cg.add(var.set_path(config[CONF_PATH]))
    cg.add(var.set_history_seconds(config[CONF_HISTORY].total_seconds))
    for key, setter in _SENSORS.items():
        if key in config:
            sens = await cg.get_variable(config[key])
            cg.add(getattr(var, setter)(sens))
    if config[CONF_SYSTEM_STATS]:
        cg.add(var.set_system_stats(True))
        # CPU load is derived from the FreeRTOS idle tasks' run time.
        add_idf_sdkconfig_option("CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS", True)
    if CONF_CONNECTED in config:
        bs = await cg.get_variable(config[CONF_CONNECTED])
        cg.add(var.set_connected_sensor(bs))
