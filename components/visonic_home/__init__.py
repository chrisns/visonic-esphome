"""visonic_home: Apple Home's accessory server and the board's own page.

Plain C++20 with no ESPHome includes. It has no options of its own: `visonic:` loads it when it
has `apple_home:` or `web:`, and joins it to the panel (components/visonic/va_home.cpp).
monocypher*.c and .h are Monocypher 4.0.2, unchanged (MONOCYPHER_LICENCE.md).
"""

import esphome.config_validation as cv

CODEOWNERS = ["@chrisns"]

CONFIG_SCHEMA = cv.Schema({})


async def to_code(config):
    # Nothing to generate: the sources are the component.
    return
