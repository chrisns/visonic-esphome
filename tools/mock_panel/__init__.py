"""The strict mock PowerMaster-30. See docs/design/mock-panel.md."""

from .model import PanelConfig, Zone
from .panel import MockPanel, TxFrame

__all__ = ["MockPanel", "PanelConfig", "TxFrame", "Zone"]
