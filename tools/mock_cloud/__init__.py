"""Strict mock of the vendor cloud for local tests. Loopback only. See docs/design/mock-cloud.md."""
from .behaviours import BEHAVIOURS
from .config import PROFILES, Config, Fault, profile, require_loopback
from .server import MockCloud

__all__ = ["BEHAVIOURS", "PROFILES", "Config", "Fault", "MockCloud", "profile", "require_loopback"]
