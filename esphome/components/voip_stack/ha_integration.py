# From https://github.com/n-IA-hane/esphome-voip-stack
# If my work has helped you, please consider a donation.
# Your support helps me maintain this project and build new ones.
# https://github.com/sponsors/n-IA-hane

"""Native HA surface for a VoIP endpoint, independent of audio and UI profiles."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.core import CORE
from esphome.const import CONF_ID, CONF_NAME

from .registration import engine_enabled

CONF_HA_INTEGRATION = "ha_integration"
LEGACY_PACKAGE = "legacy_ha_package"
ACTIONS = {
    "start_call", "start_call_on_line", "hangup_call_if_id", "answer_call", "decline_call", "hangup_call",
    "set_ha_peer_name", "add_contact",
    "remove_contact", "flush_contacts", "send_dtmf", "call_mailbox", "pickup_contact",
}
# ESPHome device discovery uses the short state entity. SIP Contact and SDP
# describe routing and media without a private endpoint descriptor.
ROLES = ("state", "caller", "destination", "last_reason", "contacts")
TEXT_ROLES = ("extension",)


def enabled(config):
    value = config.get(CONF_HA_INTEGRATION)
    if value is False:
        return False
    return value is not None or "api" in (CORE.raw_config or {})


def schema(value):
    from . import text as texts, text_sensor as sensors

    if value is False:
        return False
    if value is True:
        value = {}
    fields = {}
    fields[cv.Optional("auto_register", default=False)] = cv.boolean
    fields[cv.Optional("compile_custom_services", default=False)] = cv.boolean
    for role in ROLES:
        fields[cv.Optional(role, default={})] = lambda conf, role=role: sensors.CONFIG_SCHEMA({
            CONF_ID: f"voip_{role}", CONF_NAME: sensors.TYPES[role][0], "type": role, **conf,
        })
    for role in TEXT_ROLES:
        fields[cv.Optional(role, default={})] = lambda conf, role=role: texts.CONFIG_SCHEMA({
            CONF_ID: f"voip_{role}", CONF_NAME: texts.TYPES[role][0], "type": role, **conf,
        })
    for role in ("ring_groups", "queues", "conference_groups", "conference_ring"):
        fields[cv.Optional(role)] = cv.invalid(
            "Group memberships and conference ringing are configured on the phone account in Home Assistant. "
            "Remove firmware group entities."
        )
    return cv.Schema(fields)(value)


def prepare(config):
    config = dict(config)
    if CONF_HA_INTEGRATION not in config:
        config[CONF_HA_INTEGRATION] = {} if "api" in (CORE.raw_config or {}) else False
    ha = config.get(CONF_HA_INTEGRATION)
    if isinstance(ha, dict) and cv.boolean(ha.get("auto_register", False)):
        registration = dict(config.get("registration") or {})
        registration.setdefault("default_line", "ha")
        config["registration"] = registration
    return config


def action_support(config, full):
    """VoIP and managed LDAP use the same host API, never a second server."""
    if "api" not in full:
        return False
    if full["api"].get("custom_services", False):
        return True
    ha = config.get(CONF_HA_INTEGRATION) or {}
    if not ha.get("compile_custom_services"):
        return False
    raw = (CORE.raw_config or {}).get("api") or {}
    if "custom_services" in raw and not cv.boolean(raw["custom_services"]):
        raise cv.Invalid("api.custom_services is explicitly disabled by the host")
    return True


def validate(config, full):
    if config[CONF_HA_INTEGRATION] is False:
        return
    if "api" not in full:
        raise cv.Invalid("voip_stack.ha_integration requires api:; use ha_integration: false for standalone SIP")
    if not action_support(config, full):
        raise cv.Invalid("Native VoIP actions require api: custom_services: true. No VoIP HA package is needed.")
    for action in full["api"].get("actions", []):
        name = action.get("action", action.get("service", ""))
        registration_actions = {"get_sip_accounts", "set_account", "remove_account", "reset_account", "register_account", "unregister_account", "select_line", "start_call_on_line"} if engine_enabled(config) else set()
        managed_actions = {"set_ha_display_name", "register_ha_account"} if config[CONF_HA_INTEGRATION]["auto_register"] else set()
        if name in ACTIONS | registration_actions | managed_actions:
            raise cv.Invalid(f"API action '{name}' is now provided by voip_stack. Remove the old VoIP HA package or copied action.")
    for item in full.get("text_sensor", []):
        if item.get("platform") == "voip_stack" and item.get("type") in ROLES:
            raise cv.Invalid(f"VoIP {item['type']} is now managed by ha_integration. Remove the old HA package; move entity customizations under voip_stack.ha_integration.")
    for item in full.get("text", []):
        if item.get("platform") == "voip_stack" and item.get("type") in TEXT_ROLES:
            raise cv.Invalid("VoIP routing text entities are now managed by ha_integration; remove the old HA package")


async def to_code(parent, config):
    if config[CONF_HA_INTEGRATION] is False:
        return
    from . import text as texts, text_sensor as sensors

    if config[CONF_HA_INTEGRATION]["compile_custom_services"]:
        # ESPHome 2026.11 api.to_code gates CustomAPIDevice::register_service
        # on both features. Request them for this build only. The existing
        # API still owns encryption, authentication, and its own actions.
        cg.add_define("USE_API_USER_DEFINED_ACTIONS")
        cg.add_define("USE_API_CUSTOM_SERVICES")
    cg.add_define("USE_VOIP_HA_INTEGRATION")
    if engine_enabled(config):
        cg.add_define("USE_API_USER_DEFINED_ACTION_RESPONSES")
        cg.add_define("USE_API_USER_DEFINED_ACTION_RESPONSES_JSON")
    adapter = cg.new_Pvariable(config["ha_adapter_id"])
    cg.add(adapter.set_parent(parent))
    await cg.register_component(adapter, {})
    if config[CONF_HA_INTEGRATION]["auto_register"]:
        cg.add_define("USE_VOIP_HA_AUTO_REGISTER")
    for role in ROLES:
        await sensors.to_code(config[CONF_HA_INTEGRATION][role])
    for role in TEXT_ROLES:
        if config[CONF_HA_INTEGRATION][role] is not False:
            await texts.to_code(config[CONF_HA_INTEGRATION][role])
