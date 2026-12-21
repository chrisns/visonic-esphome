"""Make Home Assistant's own esphome integration importable in the 6b virtualenv.

The virtualenv holds Home Assistant 2026.11.0, the native API client it pins (46.25.0) and
the esphome integration's other two requirements (tests/ha6b/requirements.txt). The
integration also imports, at module level, components whose own requirements are not
installed (USB, serial, voice, Bluetooth adapters): nothing the entity contract touches. A
package that is missing is replaced by a stub; a package that is installed always wins
(the stub finder is last on the import path). Lifted from spike B2 (tests/ha/ha_shims.py),
where it also stood in for the client; here the client is the real one.
"""

from __future__ import annotations

import enum
import importlib.abc
import importlib.machinery
import sys
import types

# Top-level packages to fake. Filled in from what the import of the integration asks for.
STUB_ROOTS = {
    "bleak_esphome",
    "esphome_dashboard_api",
    "serialx",
    "aiousbwatcher",
    "hassil",
    "home_assistant_intents",
    "pymicro_vad",
    "pyspeex_noise",
    "haffmpeg",
    "mutagen",
    "av",
    "numpy",
    "turbojpeg",
    "hass_web_proxy_lib",
    "mcp",
    "aiohasupervisor",
    "matter_server",
    "pyudev",
}
STUBBED: set[str] = set()


# Home Assistant components that the esphome integration imports at module level but that
# cannot be imported in this virtualenv (their own requirements are missing or too old).
# Each is tried for real first and only replaced by a stub when that import fails.
HA_COMPONENT_CANDIDATES = [
    "homeassistant.components.bluetooth",
    "homeassistant.components.usb",
    "homeassistant.components.tag",
    "homeassistant.components.zeroconf",
    "homeassistant.components.assist_pipeline",
    "homeassistant.components.assist_satellite",
    "homeassistant.components.ffmpeg",
    "homeassistant.components.intent",
    "homeassistant.components.tts",
    "homeassistant.components.stt",
    "homeassistant.components.media_player",
    "homeassistant.components.media_source",
    "homeassistant.components.conversation",
    "homeassistant.components.hassio",
]
FORCED: set[str] = set()
IMPORT_ERRORS: dict[str, str] = {}


def _entity_meta() -> type:
    # Stub classes get mixed into real entity classes (EsphomeAssistSatellite derives from a
    # stubbed AssistSatelliteEntity), so their metaclass must be the entity metaclass.
    from homeassistant.helpers.entity import ABCCachedProperties

    return ABCCachedProperties


class _StubMeta(_entity_meta()):
    """Stub classes answer any class attribute with another stub class."""

    def __getattr__(cls, name: str):
        if name.startswith("__"):
            raise AttributeError(name)
        value = _StubMeta(name, (), {"__init__": lambda self, *a, **k: None})
        setattr(cls, name, value)
        return value

    def __call__(cls, *args, **kwargs):
        try:
            return super().__call__(*args, **kwargs)
        except TypeError:
            return super().__call__()

    def __iter__(cls):  # a stubbed enum has no members
        return iter(())

    def __getitem__(cls, item):  # Generic[...] style subscripting
        return cls


class _StubModule(types.ModuleType):
    __path__: list[str] = []

    def __getattr__(self, name: str):
        if name.startswith("__"):
            raise AttributeError(name)
        value = _StubMeta(name, (), {"__init__": lambda self, *a, **k: None, "__module__": self.__name__})
        setattr(self, name, value)
        return value


def _forced(fullname: str) -> bool:
    return any(fullname == f or fullname.startswith(f + ".") for f in FORCED)


class _StubFinder(importlib.abc.MetaPathFinder, importlib.abc.Loader):
    def __init__(self, forced_only: bool) -> None:
        self.forced_only = forced_only

    def find_spec(self, fullname, path=None, target=None):
        if self.forced_only:
            if _forced(fullname):
                return importlib.machinery.ModuleSpec(fullname, self, is_package=True)
            return None
        if fullname.split(".")[0] in STUB_ROOTS:
            return importlib.machinery.ModuleSpec(fullname, self, is_package=True)
        return None

    def create_module(self, spec):
        STUBBED.add(spec.name if self.forced_only else spec.name.split(".")[0])
        return _StubModule(spec.name)

    def exec_module(self, module):
        pass


def install() -> None:
    if not any(isinstance(f, _StubFinder) for f in sys.meta_path):
        sys.meta_path.append(_StubFinder(forced_only=False))  # last: a real package always wins
        sys.meta_path.insert(0, _StubFinder(forced_only=True))  # first, but only for FORCED names

    import aioesphomeapi
    from aioesphomeapi import model

    if not hasattr(aioesphomeapi, "DeviceRelation"):

        class DeviceRelation(enum.IntEnum):
            """Stand-in for the enum newer aioesphomeapi versions have."""

            VIA = 0
            CHILD = 1

        aioesphomeapi.DeviceRelation = DeviceRelation
        model.DeviceRelation = DeviceRelation
        # ESPHome 2026.10.2 firmware sends no relation: every sub-device is the classic kind.
        model.SubDeviceInfo.relation = property(lambda self: DeviceRelation.VIA)

    import importlib

    for name in HA_COMPONENT_CANDIDATES:
        before = set(sys.modules)
        try:
            importlib.import_module(name)
        except Exception as err:  # noqa: BLE001
            IMPORT_ERRORS[name] = f"{type(err).__name__}: {str(err)[:160]}"
            # drop the half-imported pieces, then force the stub
            for mod in set(sys.modules) - before:
                if mod == name or mod.startswith(name + "."):
                    del sys.modules[mod]
            FORCED.add(name)
            mod = importlib.import_module(name)
            if name == "homeassistant.components.bluetooth":
                # config_flow builds a selector from these values at import time
                mod.BluetoothScanningMode = enum.Enum(
                    "BluetoothScanningMode", {"AUTO": "auto", "ACTIVE": "active", "PASSIVE": "passive"}
                )
