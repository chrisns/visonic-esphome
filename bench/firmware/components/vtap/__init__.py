"""vtap: passive two-wire serial tap for the bench capture (see bench/README.md).

The schema is strict on purpose. This firmware must never transmit on a tap pin and must
never join a network, so the checks below refuse a config that could do either.
"""

import esphome.codegen as cg
from esphome.components.esp32 import (
    add_idf_sdkconfig_option,
    get_esp32_variant,
    include_builtin_idf_component,
)
from esphome.components.esp32.const import VARIANT_ESP32, VARIANT_ESP32S3
import esphome.config_validation as cv
from esphome.const import CONF_ID
from esphome.core import CORE
import esphome.final_validate as fv

CODEOWNERS = []
DEPENDENCIES = ["esp32"]

CONF_TAP_A_PIN = "tap_a_pin"
CONF_TAP_B_PIN = "tap_b_pin"
CONF_OUTPUT = "output"
CONF_OUTPUT_BAUD = "output_baud"
CONF_INITIAL_BAUD = "initial_baud"
CONF_EDGE_CAPTURE = "edge_capture"
CONF_LOOPBACK = "loopback"
CONF_TX_A_PIN = "tx_a_pin"
CONF_TX_B_PIN = "tx_b_pin"

OUTPUT_UART0 = "uart0"
OUTPUT_USB_SERIAL_JTAG = "usb_serial_jtag"

vtap_ns = cg.esphome_ns.namespace("vtap")
VtapComponent = vtap_ns.class_("VtapComponent", cg.Component)

# Pins a tap or test pin may never use: boot straps, flash, the USB serial port.
FORBIDDEN_PINS = {
    VARIANT_ESP32: {0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 15, 16, 17, 20, 24, 28, 29, 30, 31, 37, 38},
    VARIANT_ESP32S3: {0, 3, 19, 20, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 43, 44, 45, 46},
}
# On the classic ESP32 these pins have no output driver at all, which is what a tap wants.
INPUT_ONLY_PINS = {34, 35, 36, 39}

# Blocks that would give the tap a network, a second writer on the USB port, or a UART with
# a transmit pin.
BANNED_BLOCKS = (
    "wifi", "ethernet", "api", "ota", "mqtt", "web_server", "captive_portal", "mdns",
    "network", "uart", "stream_server", "bluetooth_proxy", "esp32_ble", "espnow", "openthread",
)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(VtapComponent),
            cv.Required(CONF_TAP_A_PIN): cv.int_range(min=0, max=48),
            cv.Required(CONF_TAP_B_PIN): cv.int_range(min=0, max=48),
            cv.Required(CONF_OUTPUT): cv.one_of(OUTPUT_UART0, OUTPUT_USB_SERIAL_JTAG, lower=True),
            cv.Optional(CONF_OUTPUT_BAUD, default=921600): cv.int_range(min=115200, max=3000000),
            cv.Optional(CONF_INITIAL_BAUD, default=9600): cv.one_of(9600, 19200, 38400, 57600, 115200, int=True),
            cv.Optional(CONF_EDGE_CAPTURE, default=True): cv.boolean,
            cv.Optional(CONF_LOOPBACK): cv.Schema(
                {
                    cv.Required(CONF_TX_A_PIN): cv.int_range(min=0, max=48),
                    cv.Required(CONF_TX_B_PIN): cv.int_range(min=0, max=48),
                }
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on_esp32,
)


def _final_validate(config):
    variant = get_esp32_variant()
    if variant not in FORBIDDEN_PINS:
        raise cv.Invalid("vtap is written for the ESP32 and the ESP32-S3 only")
    full = fv.full_config.get()

    name = full["esphome"]["name"]
    if not name.startswith("vtap"):
        raise cv.Invalid(f"the node name must start with 'vtap' (it is '{name}')")
    for block in BANNED_BLOCKS:
        if block in full:
            raise cv.Invalid(f"a tap build must not contain '{block}:'. The tap is USB only and receive only")
    logger = full.get("logger")
    if logger is not None and logger.get("baud_rate", 0) != 0:
        raise cv.Invalid("logger: baud_rate must be 0, the USB port carries the record stream")

    taps = [config[CONF_TAP_A_PIN], config[CONF_TAP_B_PIN]]
    tests = []
    if CONF_LOOPBACK in config:
        tests = [config[CONF_LOOPBACK][CONF_TX_A_PIN], config[CONF_LOOPBACK][CONF_TX_B_PIN]]
    pins = taps + tests
    if len(set(pins)) != len(pins):
        raise cv.Invalid("tap pins and test pins must all be different pins")
    for pin in pins:
        if pin in FORBIDDEN_PINS[variant]:
            raise cv.Invalid(f"GPIO{pin} is a strapping, flash or USB serial pin and cannot be used here")
    for pin in tests:
        if variant == VARIANT_ESP32 and pin in INPUT_ONLY_PINS:
            raise cv.Invalid(f"GPIO{pin} is input only and cannot be a test transmitter")
    if config[CONF_OUTPUT] == OUTPUT_USB_SERIAL_JTAG and variant == VARIANT_ESP32:
        raise cv.Invalid("the classic ESP32 has no native USB port: use output: uart0")
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_tap_pins(config[CONF_TAP_A_PIN], config[CONF_TAP_B_PIN]))
    cg.add(var.set_output_baud(config[CONF_OUTPUT_BAUD]))
    cg.add(var.set_initial_baud(config[CONF_INITIAL_BAUD]))

    if config[CONF_EDGE_CAPTURE]:
        cg.add_define("VTAP_EDGES")
        include_builtin_idf_component("esp_driver_mcpwm")
        # Lets the capture interrupt share a line with the UART interrupts if it has to.
        add_idf_sdkconfig_option("CONFIG_MCPWM_ISR_CACHE_SAFE", True)
    if config[CONF_OUTPUT] == OUTPUT_USB_SERIAL_JTAG:
        cg.add_define("VTAP_OUT_USB_JTAG")
    if CONF_LOOPBACK in config:
        # Test builds only. The capture builds have no code that drives any pin.
        cg.add_define("VTAP_LOOPBACK")
        cg.add(var.set_test_pins(config[CONF_LOOPBACK][CONF_TX_A_PIN], config[CONF_LOOPBACK][CONF_TX_B_PIN]))
