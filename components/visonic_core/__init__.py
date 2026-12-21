"""visonic_core: the portable core of the Visonic firmware.

Plain C++20 with no ESPHome includes. It has no user options. The `visonic` component
loads it with AUTO_LOAD, which makes ESPHome copy the files of this directory into the build.

The core never includes `esphome/core/defines.h`, so `cg.add_define` cannot reach it. Core
options travel as compiler flags (`cg.add_build_flag("-DVCORE_...")`), set by `visonic`.
"""

import esphome.config_validation as cv

CODEOWNERS = ["@chrisns"]

CONFIG_SCHEMA = cv.Schema({})


async def to_code(config):
    # Nothing to generate: the sources are the component.
    return
