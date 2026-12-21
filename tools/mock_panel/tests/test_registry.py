"""Checks on the behaviour registry: it must stay in step with the code and the tests."""

from __future__ import annotations

import unittest

from mock_panel import MockPanel, PanelConfig, registry
from mock_panel.tests import test_panel


class Registry(unittest.TestCase):
    def test_ids_are_unique(self) -> None:
        ids = [row.id for row in registry.ROWS]
        self.assertEqual(len(ids), len(set(ids)))

    def test_every_rule_names_a_test_that_exists(self) -> None:
        for row in registry.ROWS:
            if row.test:
                self.assertTrue(hasattr(test_panel.StrictRules, row.test), f"{row.id}: no test called {row.test}")

    def test_every_rule_row_has_a_test(self) -> None:
        for row in registry.ROWS:
            if row.area == "rule":
                self.assertTrue(row.test, f"{row.id} is a rule for the master and has no failing-master test")

    def test_every_strict_rules_test_is_in_the_registry(self) -> None:
        named = {row.test for row in registry.ROWS if row.test}
        for name in dir(test_panel.StrictRules):
            if name.startswith("test_"):
                self.assertIn(name, named, f"{name} proves a rule that the registry does not list")

    def test_every_switch_exists(self) -> None:
        cfg = PanelConfig()
        for row in registry.ROWS:
            if row.switch == "-":
                continue
            for name in row.switch.split(", "):
                if name.endswith("()"):
                    self.assertTrue(hasattr(MockPanel, name[:-2]), f"{row.id}: MockPanel has no method {name}")
                else:
                    self.assertTrue(hasattr(cfg, name), f"{row.id}: PanelConfig has no switch {name}")

    def test_every_config_switch_is_in_the_registry(self) -> None:
        listed = {name for row in registry.ROWS for name in row.switch.split(", ")}
        identity = {"panel_ident", "download_code", "user_codes", "installer_code", "master_installer_code"}
        for name in vars(PanelConfig()):
            if name not in identity:
                self.assertIn(name, listed, f"PanelConfig.{name} is not a row of the registry")

    def test_the_design_document_table_is_the_registry(self) -> None:
        import os

        doc = os.path.join(os.path.dirname(__file__), "..", "..", "..", "docs", "design", "mock-panel.md")
        with open(doc, encoding="utf-8") as f:
            text = f.read()
        body = text.split("<!-- table:begin -->")[1].split("<!-- table:end -->")[0]
        self.assertIn(registry.markdown_table(), body, "run: cd tools && python3 -B -m mock_panel table --write")
        self.assertIn(registry.counts_line(), body)

    def test_the_design_document_profile_table_is_the_profile(self) -> None:
        import os

        doc = os.path.join(os.path.dirname(__file__), "..", "..", "..", "docs", "design", "mock-panel.md")
        with open(doc, encoding="utf-8") as f:
            text = f.read()
        body = text.split("<!-- profile:begin -->")[1].split("<!-- profile:end -->")[0]
        self.assertTrue(registry.profile_table() in body, "run: cd tools && python3 -B -m mock_panel table --write")

    def test_every_violation_the_panel_can_record_is_named_in_the_design_document(self) -> None:
        import os
        import re

        here = os.path.dirname(__file__)
        with open(os.path.join(here, "..", "panel.py"), encoding="utf-8") as f:
            code = f.read()
        with open(os.path.join(here, "..", "..", "..", "docs", "design", "mock-panel.md"), encoding="utf-8") as f:
            doc = f.read()
        names = set(re.findall(r'_violation\(\s*"([a-z0-9_]+)"', code)) | {"b0_during_image", "a2_during_image"}
        self.assertGreater(len(names), 20)
        for name in sorted(names):
            self.assertTrue(f"`{name}`" in doc, f"the violation {name} is not in docs/design/mock-panel.md")

    def test_tags_are_known(self) -> None:
        for row in registry.ROWS:
            self.assertIn(row.tag, registry.TAG_TEXT)
        self.assertEqual(sum(registry.counts().values()), len(registry.ROWS))


if __name__ == "__main__":
    unittest.main()
