"""The made-up setup code and page password of the test builds, from where the builds get them."""

import pathlib
import re

_FILE = pathlib.Path(__file__).resolve().parents[1] / "esphome" / "dummy_secrets.sh"


def dummy(name: str) -> str:
    return re.search(rf'^{name}\|\w+\|"(.*?)"', _FILE.read_text(), re.M)[1]


SETUP_CODE, PAGE_LOGIN = dummy("vcore_setup_code"), dummy("vcore_web_password")
