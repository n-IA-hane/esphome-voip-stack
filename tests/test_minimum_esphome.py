"""Check the component gates independently of any YAML min_version."""

from importlib import import_module
from pathlib import Path

import esphome.components
import esphome.config_validation as cv
import pytest


@pytest.mark.parametrize("component", ["voip_stack", "ldap_directory"])
def test_standalone_builder_minimum(monkeypatch, component):
    components = Path(__file__).resolve().parents[1] / "esphome/components"
    monkeypatch.setattr(esphome.components, "__path__", [str(components), *esphome.components.__path__])
    schema = import_module(f"esphome.components.{component}").CONFIG_SCHEMA
    monkeypatch.setattr(cv, "ESPHOME_VERSION", "2026.11.9")
    with pytest.raises(cv.Invalid, match=r"at least ESPHome version 2026\.12\.0"):
        schema({})
    for version in ("2026.12.0b3", "2026.12.0"):
        monkeypatch.setattr(cv, "ESPHOME_VERSION", version)
        assert schema.validators[0]({}) == {}
