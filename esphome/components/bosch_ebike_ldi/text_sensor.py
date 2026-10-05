"""Text sensors for Bosch eBike LDI bridge."""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import text_sensor

from . import BoschEbikeLdi

CONF_BOSCH_EBIKE_LDI_ID = "bosch_ebike_ldi_id"

# Name of the current assist mode (e.g. "ECO+"), read in the phone-style read
# cycle (data ID 0x1809 = slot index, names from 0x180c), so it updates once
# per read cycle, not live. See ENERGY.md.
CONF_ASSIST_MODE = "assist_mode"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_BOSCH_EBIKE_LDI_ID): cv.use_id(BoschEbikeLdi),
        cv.Optional(CONF_ASSIST_MODE): text_sensor.text_sensor_schema(
            icon="mdi:speedometer",
        ),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_BOSCH_EBIKE_LDI_ID])
    if CONF_ASSIST_MODE in config:
        sens = await text_sensor.new_text_sensor(config[CONF_ASSIST_MODE])
        cg.add(parent.set_assist_mode_text_sensor(sens))
