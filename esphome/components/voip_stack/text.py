# From https://github.com/n-IA-hane/esphome-voip-stack
# If my work has helped you, please consider a donation.
# Your support helps me maintain this project and build new ones.
# https://github.com/sponsors/n-IA-hane

"""Optional native text for the phone's local extension alias."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import text
from esphome.const import CONF_ICON, CONF_NAME

from . import CONF_VOIP_STACK_ID, VoipStack, voip_stack_ns, resolve_parent_id

DEPENDENCIES = ["voip_stack"]
CONF_TYPE = "type"
TYPE_EXTENSION = "extension"

VoipStackExtensionText = voip_stack_ns.class_(
    "VoipStackExtensionText", text.Text, cg.Parented.template(VoipStack)
)
TYPES = {
    TYPE_EXTENSION: ("VoIP Extension", "mdi:phone-dial", 32, r"^[^|,;\r\n]*$"),
}


def _apply_type_defaults(config):
    config = dict(config)
    default_name, default_icon, _, _ = TYPES[config[CONF_TYPE]]
    config.setdefault(CONF_NAME, default_name)
    config.setdefault(CONF_ICON, default_icon)
    return config


CONFIG_SCHEMA = cv.All(
    text.text_schema(VoipStackExtensionText, mode="TEXT").extend(
        {
            cv.Required(CONF_TYPE): cv.one_of(*TYPES, lower=True),
            cv.Optional(CONF_VOIP_STACK_ID): cv.use_id(VoipStack),
        }
    ),
    _apply_type_defaults,
)


async def to_code(config):
    parent = await cg.get_variable(resolve_parent_id(config))
    _, _, max_length, pattern = TYPES[config[CONF_TYPE]]
    var = await text.new_text(config, max_length=max_length, pattern=pattern)
    cg.add(var.set_parent(parent))
    cg.add(parent.set_extension_text(var))
    cg.add(var.publish_state(parent.get_extension()))
