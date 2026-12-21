"""emu_probe: measurements from inside the image, for the emulated target only (Phase 7).

Logs, every `report_every`, the heap (free, lowest free since boot, largest free block, of
internal 8-bit memory as ESPHome's debug component counts it), the stack high water of every
FreeRTOS task, and the longest the main loop stood still between two passes, both since boot
and since `settle` after boot. tests/emu/run_emu.py reads the lines and applies the gates.
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

CODEOWNERS = []
emu_probe_ns = cg.esphome_ns.namespace("emu_probe")
EmuProbe = emu_probe_ns.class_("EmuProbe", cg.Component)

CONF_REPORT_EVERY = "report_every"
CONF_SETTLE = "settle"
# robust: a fixed wall clock set at boot, so that the cloud uplink (which seals nothing
# before the time is known, rule R17) dials in an image that has no time source.
CONF_WALL_CLOCK = "wall_clock"

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(EmuProbe),
            cv.Optional(CONF_REPORT_EVERY, default="5s"): cv.positive_time_period_milliseconds,
            cv.Optional(CONF_SETTLE, default="20s"): cv.positive_time_period_milliseconds,
            cv.Optional(CONF_WALL_CLOCK): cv.positive_int,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on_esp32,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_report_every(config[CONF_REPORT_EVERY].total_milliseconds))
    cg.add(var.set_settle(config[CONF_SETTLE].total_milliseconds))
    if CONF_WALL_CLOCK in config:
        cg.add(var.set_wall_clock(config[CONF_WALL_CLOCK]))
