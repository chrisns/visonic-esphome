# Mirrors the reference tree's configuration engine and entity list.
"""The few facts the table generator takes from outside the map files.

They are written out here so that a build reads nothing outside this repo.
`tests/test_reference.py` compares each of them with the reference integration.
"""

from __future__ import annotations

import re

# The download code: two bytes at this address in every panel's memory. Seven maps do not
# list a setting there, so the gate carries the address as a constant.
DOWNLOAD_CODE_ADDR = 0x20E
DOWNLOAD_CODE_BYTES = 2

# Address ranges (start, one past the end) that hold a code on every panel, whatever its map.
GATE_RANGES = ((DOWNLOAD_CODE_ADDR, DOWNLOAD_CODE_ADDR + DOWNLOAD_CODE_BYTES),)

# B0 setting indexes and table ids that hold a code, a password or a key. One list for every
# panel. They are never read or written, and a reply that carries one never goes to the cloud.
GATE_INDEXES = (0x08, 0x0F, 0x1F, 0x3F, 0x40, 0x54, 0x55, 0x56, 0x82, 0x83, 0x9F, 0xA2, 0xAA, 0xE5, 0x11D, 0x13D)

# A setting whose base key ends like this is part of a device record. Only enrol and remove
# change it.
RECORD_FIELD = re.compile(r"_(RFID|ENROLLED|SUBTYPE)$")

# The three zone settings the engine asks for by name.
ZONE_BASICS = ("EE_ZONE_TYPE", "EE_ZONE_DESCRIPT", "EE_ZONE_CHIME")

# Settings that are entities today, per zone and for the panel. Each gets a build-time name,
# so firmware code can find it without comparing strings.
ZONE_NAMED = (
    "EE_ZONE_CHIME",
    "EE_ZONE_DESCRIPT",
    "EE_ZONE_TYPE",
    "EE_SOAK_TEST_ZONE_ENABLE_TBL",
    "EE_DETECTOR_MOTION_ALARM_LED",
    "EE_DETECTOR_CONTACT_ALARM_LED",
    "EE_DETECTOR_SHOCK_ALARM_LED",
    "EE_DETECTOR_MOTION_EVENT_COUNTER",
    "EE_DETECTOR_MOTION_CAM_IMAGE_COLOUR",
    "EE_DETECTOR_MOTION_CAM_IMAGE_RESOLUTION",
    "EE_DET_MOTION_IMAGE_QUALITY",
    "EE_DETECTOR_MOTION_CAM_IMAGE_BRIGHTNESS",
    "EE_DETECTOR_MOTION_CAM_IMAGE_CONTRAST",
    "EE_DETECTOR_MOTION_CAM_MICROPFONE",
    "EE_DETECTOR_SHOCK_LOCAL_LOW_INTEGR",
    "EE_DETECTOR_SHOCK_SENSITIVITY",
    "EE_DETECTOR_SHOCK_REED_SW",
    "EE_DET_CONT_REED_SWITCH_N1",
    "EE_DETECTOR_SHOCK_EXT_INPUT",
    "EE_DETECTOR_CONTACT_INPUT_1",
    "EE_DET_TEMP_VERY_HOT",
    "EE_DET_TEMP_COLD",
    "EE_DET_TEMP_FREEZING",
    "EE_DET_TEMP_FREEZER",
)
PANEL_NAMED = (
    "EE_ENTRY_DELAY1",
    "EE_ENTRY_DELAY2",
    "EE_EXIT_DELAY",
    "EE_BELL_TIME",
    "EE_ABORT_TIME",
    "EE_ALARM_CANCEL_TIME",
    "EE_ZONE_SWING_COUNT",
    "EE_KP_BEEPS_VOL_LEVEL",
    "EE_CHIME_SIGNAL_VOL_LEVEL",
    "EE_EXIT_ENTRY_BEEPS_VOL_LEVEL",
    "EE_CONFIRM_BEEPS_VOL_LEVEL",
    "EE_TROUBLE_BEEPS_VOL_LEVEL",
    "EE_VOICE_VOLUME_VOL_LEVEL",
    "EE_VOICE_OPTIONS",
    "EE_SQUAWK_OPTION",
    "EE_SCREEN_SAVER",
    "EE_NONE_ACTIVE_TIME",
    "EE_STROBE_TIMER",
    "EE_FLAGS7_QUICK_ARM",
    "EE_FLAGS8_BYPASS_MODE",
    "EE_FLAGS8_PIEZO_SIREN",
    "EE_PIAZZO_MODE_PART_1",
    "EE_FLAGS4_AUTO_ARM_OPTION",
)

# Per-device sensor settings by a short name (docs/sensor-settings.md), written once: the
# generator turns this into the firmware's alias table and enum (visonic_map::ZoneAlias),
# and the ESPHome schema reads it for the YAML (components/visonic/ha_codegen.py).
# Append only: the YAML and the docs use the names.
#   (alias, entity name after "Zone NN", switch (True) or select (False), map settings)
# The map settings are the candidates in order: the first whose show_if rule takes the
# zone's device class is the one used. At most three,  A select's
# candidates must share their options: the entity's labels are set at boot, before the
# class is known. A candidate the reference's entity list lacks goes to ALIAS_NAMED.
ZONE_ALIASES = (
    ("reed_switch", "reed switch", True, ("EE_DET_CONT_REED_SWITCH_N1", "EE_DETECTOR_SHOCK_REED_SW")),
    (
        "alarm_led",
        "alarm LED",
        True,
        ("EE_DETECTOR_MOTION_ALARM_LED", "EE_DETECTOR_CONTACT_ALARM_LED", "EE_DETECTOR_SHOCK_ALARM_LED"),
    ),
    ("aux_input", "aux input", False, ("EE_DETECTOR_CONTACT_INPUT_1",)),
    ("shock_aux_input", "shock aux input", False, ("EE_DETECTOR_SHOCK_EXT_INPUT",)),
    ("shock_sensitivity", "shock sensitivity", False, ("EE_DETECTOR_SHOCK_SENSITIVITY",)),
    ("shock_accumulated", "shock accumulated", True, ("EE_DETECTOR_SHOCK_LOCAL_LOW_INTEGR",)),
    ("motion_sensitivity", "motion sensitivity", False, ("EE_DETECTOR_MOTION_EVENT_COUNTER",)),
    ("pir_sensitivity", "PIR sensitivity", False, ("EE_DET_MOTION_PIR_SENSITIVITY",)),
)
ZONE_ALIAS_CANDIDATES = 3

# The inputs of one contact device. A write that would leave every one of them off (value 0:
# "Disable" for the reed switch, "Disabled" for the wired input) is refused: the contact
# would report nothing at all. A shock device keeps its shock sensor, so it has no pair here.
CONTACT_INPUTS = (("EE_DET_CONT_REED_SWITCH_N1", "EE_DETECTOR_CONTACT_INPUT_1"),)
CONTACT_INPUT_OFF = 0

# Map settings an alias names that the reference's entity list (ZONE_NAMED) does not have.
ALIAS_NAMED = tuple(
    name for _a, _l, _s, names in ZONE_ALIASES for name in names if name not in ZONE_NAMED
)

# The order fixes the numbers of the generated `Named` enum: zone basics first, then the
# zone list, then the panel list, then the alias extras, each name once.
NAMED = tuple(dict.fromkeys((*ZONE_BASICS, *ZONE_NAMED, *PANEL_NAMED, *ALIAS_NAMED)))
