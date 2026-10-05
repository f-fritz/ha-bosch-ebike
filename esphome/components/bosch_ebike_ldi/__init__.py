"""Bosch eBike Live Data Interface (LDI) BLE Bridge - ESPHome External Component."""
from esphome import core
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components.esp32 import add_idf_sdkconfig_option
from esphome.const import CONF_ID

try:
    # ESPHome >= 2026.9.0 excludes the ESP-IDF "bt" component from the build
    # by default (compile-time optimization) unless something asks for it
    # back via this call - without it, esp_bt.h is no longer on the include
    # path at all and the build fails with "esp_bt.h: No such file or
    # directory" (issue #81), even though every CONFIG_BT_* sdkconfig option
    # below is still set correctly; sdkconfig options and which component
    # directories get compiled are now two separate mechanisms. Older
    # ESPHome versions never excluded "bt" in the first place, so this
    # import fails there and the call is simply skipped.
    from esphome.components.esp32 import request_bluetooth
except ImportError:
    request_bluetooth = None

CODEOWNERS = ["@Xunil99"]
DEPENDENCIES = ["esp32"]
AUTO_LOAD = ["binary_sensor", "sensor", "text_sensor"]
MULTI_CONF = False

bosch_ebike_ldi_ns = cg.esphome_ns.namespace("bosch_ebike_ldi")
BoschEbikeLdi = bosch_ebike_ldi_ns.class_("BoschEbikeLdi", cg.Component)

CONF_DEVICE_NAME = "device_name"
CONF_ENERGY_READ_INTERVAL = "energy_read_interval"
CONF_ENERGY_FIRST_DELAY = "energy_first_delay"
CONF_ENERGY_RETRY_INTERVAL = "energy_retry_interval"
CONF_ENERGY_RETRY_COUNT = "energy_retry_count"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(BoschEbikeLdi),
        cv.Optional(CONF_DEVICE_NAME, default="HA eBike Bridge"): cv.string,
        # How often the phone-style values (energy delivered, assist mode
        # distances, battery data) are read; each read pauses the live data
        # for ~5 s, so keep this well above that.
        cv.Optional(CONF_ENERGY_READ_INTERVAL, default="60s"): cv.All(
            cv.positive_time_period_milliseconds,
            cv.Range(min=core.TimePeriod(seconds=30)),
        ),
        # First read after the bike connects (LDI setup must be done by then).
        cv.Optional(CONF_ENERGY_FIRST_DELAY, default="12s"): cv.All(
            cv.positive_time_period_milliseconds,
            cv.Range(min=core.TimePeriod(seconds=5)),
        ),
        # Until a read has succeeded on this connection, failed reads are
        # retried this often, at most energy_retry_count times.
        cv.Optional(CONF_ENERGY_RETRY_INTERVAL, default="10s"): cv.All(
            cv.positive_time_period_milliseconds,
            cv.Range(min=core.TimePeriod(seconds=10)),
        ),
        cv.Optional(CONF_ENERGY_RETRY_COUNT, default=5): cv.int_range(min=0, max=255),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_device_name(config[CONF_DEVICE_NAME]))
    cg.add(var.set_energy_read_interval(config[CONF_ENERGY_READ_INTERVAL]))
    cg.add(var.set_energy_first_delay(config[CONF_ENERGY_FIRST_DELAY]))
    cg.add(var.set_energy_retry_interval(config[CONF_ENERGY_RETRY_INTERVAL]))
    cg.add(var.set_energy_retry_count(config[CONF_ENERGY_RETRY_COUNT]))

    # ESP-IDF only - NimBLE is the host stack we depend on
    cg.add_build_flag("-DBOSCH_EBIKE_LDI_NIMBLE")

    # Issue #81: keep the ESP-IDF "bt" component in the build on ESPHome
    # versions that exclude it by default. No-op on older ESPHome.
    if request_bluetooth is not None:
        request_bluetooth()

    # NimBLE sdkconfig requirements (issue #59): declare these ourselves so
    # the bridge builds and runs correctly out of the box, instead of users
    # having to discover and copy this exact block into their own YAML by
    # trial and error - core components like esp32_ble_tracker do the same.
    # Matches the block every example/factory YAML in this repo already
    # sets manually. The three CONFIG_BTDM_CTRL_MODE_* options are
    # deliberately left out here: they only exist on dual-mode (BT Classic +
    # BLE) chips like the classic ESP32, not on BLE-only ones (C3/C6/S3),
    # so those stay in each YAML's own esp32: block instead.
    add_idf_sdkconfig_option("CONFIG_BT_ENABLED", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ENABLED", True)
    add_idf_sdkconfig_option("CONFIG_BT_BLUEDROID_ENABLED", False)
    add_idf_sdkconfig_option("CONFIG_BT_CONTROLLER_ENABLED", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_MAX_CONNECTIONS", 1)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ROLE_PERIPHERAL", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ROLE_BROADCASTER", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ROLE_CENTRAL", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ROLE_OBSERVER", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_SM_LEGACY", False)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_SM_SC", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_NVS_PERSIST", True)
    add_idf_sdkconfig_option("CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU", 247)
