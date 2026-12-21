"""A stand-in for the real `stream_server` component, for the build-rule tests only.

It has the real component's configuration shape (a list of servers, each with `uart_id`
and `port`) and no C++. The tests only run `esphome config` on it: nothing here is ever
compiled, so the rule "no stream_server on the panel UART" can be tested without the
real component.
"""

from esphome.components import uart
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_PORT
import esphome.codegen as cg

DEPENDENCIES = ["uart"]
MULTI_CONF = True

StreamServerStub = cg.global_ns.class_("StreamServerStub", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(StreamServerStub),
        cv.Optional(CONF_PORT, default=6638): cv.port,
    }
).extend(uart.UART_DEVICE_SCHEMA)


async def to_code(config):
    raise NotImplementedError("the stream_server stub is for `esphome config` only")
