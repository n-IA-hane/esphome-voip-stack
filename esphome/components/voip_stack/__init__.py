# From https://github.com/n-IA-hane/esphome-voip-stack
# If my work has helped you, please consider a donation.
# Your support helps me maintain this project and build new ones.
# https://github.com/sponsors/n-IA-hane

import logging
import re

import esphome.codegen as cg
import esphome.config_validation as cv
import esphome.final_validate as fv
from esphome import automation
from esphome.core import CORE
from esphome.const import (
    CONF_ID,
    CONF_MICROPHONE,
    CONF_SPEAKER,
    CONF_NAME,
)
from esphome.components import audio, esp32, microphone, psram, speaker, wifi

from . import ha_integration, registration, blf
from esphome.components import esp32_camera as esp32_camera_component

CODEOWNERS = ["@n-IA-hane"]
DEPENDENCIES = ["esp32"]


def AUTO_LOAD(config):
    from .ha_integration import enabled
    components = ["ring_buffer"]
    if enabled(config):
        components.extend(("text_sensor", "text", "switch"))
        ha_config = config.get("ha_integration")
        if "registration" in config or (isinstance(ha_config, dict) and ha_config.get("auto_register")):
            components.append("json")
    if config.get("video", {}).get("codec") == "h264":
        components.append("video_renderer")
    return components

_LOGGER = logging.getLogger(__name__)


def add_h264_component():
    """Share the same codec dependency owner with optional video renderers."""
    from esphome.components.video_renderer import add_h264_component as add_component
    add_component()


CONF_VOIP_STACK_ID = "voip_stack_id"
CONF_DC_OFFSET_REMOVAL = "dc_offset_removal"
CONF_TASK_STACKS_IN_PSRAM = "task_stacks_in_psram"
CONF_AUDIO_TASK_STACKS_IN_PSRAM = "audio_task_stacks_in_psram"
CONF_TX_TASK_STACK_SIZE = "tx_task_stack_size"
CONF_TX_NOISE_SUPPRESSION = "tx_noise_suppression"
CONF_TX_TASK_CORE = "tx_task_core"
CONF_RX_TASK_STACK_SIZE = "rx_task_stack_size"
CONF_BUFFERS_IN_PSRAM = "buffers_in_psram"
CONF_SIGNALING_BUFFERS_IN_PSRAM = "signaling_buffers_in_psram"
CONF_MICROPHONE_SOURCE = "microphone_source"

CONF_PROCESSOR_ID = "processor_id"


def _validate_signaling_buffers_in_psram(value):
    value = cv.boolean(value)
    if value:
        cv.requires_component(psram.DOMAIN)(value)
    return value


CONF_AEC_REF_DELAY_MS = "aec_reference_delay_ms"
CONF_RINGING_TIMEOUT = "ringing_timeout"
CONF_CALLING_TIMEOUT = "calling_timeout"


def _validate_calling_timeout(value):
    value = cv.positive_time_period_milliseconds(value)
    if value.total_milliseconds > 0x7FFFFFFF:
        raise cv.Invalid("calling_timeout must not exceed 2147483647ms for wrap-safe SIP deadlines")
    return value


CONF_ON_DESTINATION_CHANGED = "on_destination_changed"
CONF_ON_PEER_CHANGED = "on_peer_changed"
CONF_CALLER_IMAGES = "caller_images"
CONF_DISTINCTIVE_RINGTONES = "distinctive_ringtones"
CONF_ON_PHONEBOOK_UPDATE = "on_phonebook_update"

CONF_ON_RINGING = "on_ringing"
CONF_ON_IN_CALL = "on_in_call"
CONF_ON_IDLE = "on_idle"
CONF_ON_DTMF = "on_dtmf"
CONF_ON_VIDEO_START = "on_video_start"
CONF_ON_VIDEO_END = "on_video_end"
# FSM triggers
CONF_ON_CALLING = "on_calling"
CONF_ON_DEST_RINGING = "on_dest_ringing"
CONF_ON_CALL_PROGRESS = "on_call_progress"
CONF_TONE_COUNTRY = "tone_country"
TONE_COUNTRIES = ("ITU", "IT", "CH", "AT", "DE", "PT", "FR", "NL", "CZ", "BR", "ES", "SA", "US", "CA", "GB", "AU", "OFF")
CONF_ON_INCOMING_CALL = "on_incoming_call"
CONF_ON_OUTGOING_CALL = "on_outgoing_call"
CONF_ON_BRIDGE_REQUEST = "on_bridge_request"
CONF_ON_HANGUP = "on_hangup"
CONF_ON_CALL_FAILED = "on_call_failed"
CONF_REASON = "reason"

# SIP signaling transport selection. RTP media is always UDP.
CONF_TRANSPORT = "transport"
CONF_SIP_PORT = "sip_port"
CONF_RTP_PORT = "rtp_port"
CONF_INITIAL_CONTACT = "initial_contact"
CONF_AUDIO_DEBUG = "audio_debug"
CONF_AUDIO = "audio"
CONF_VIDEO = "video"
CONF_VIDEO_DEBUG = "video_debug"
CONF_CODEC = "codec"
CONF_SOURCE = "source"
CONF_SINK = "sink"
CONF_CAMERA_ID = "camera_id"
CONF_WIDTH = "width"
CONF_HEIGHT = "height"
CONF_FRAMERATE = "framerate"
CONF_OFFER_PAYLOAD_TYPE = "offer_payload_type"
CONF_MAX_RTP_PAYLOAD = "max_rtp_payload"
CONF_TX = "tx"
CONF_RX = "rx"
CONF_TX_FORMATS = "tx_formats"
CONF_RX_FORMATS = "rx_formats"
CONF_SAMPLE_RATE = "sample_rate"
CONF_PCM_FORMAT = "pcm_format"
CONF_CHANNELS = "channels"
CONF_FRAME_MS = "frame_ms"
CONF_AUDIO_CODEC = "codec"
CONF_AUDIO_CODECS = "codecs"
CONF_NETWORK_SOCKET_HEADROOM = "network_socket_headroom"
CONF_UDP_MAX_PAYLOAD = "udp_max_payload"
CONF_STATIC_CONTACTS = "static_contacts"
CONF_ENTRY = "entry"
CONF_CONTACT = "contact"
CONF_EXTENSION = "extension"
CONF_PAGING_AUTO_ANSWER_PEERS = "paging_auto_answer_peers"
CONF_IP = "ip"
CONF_PORT = "port"
CONF_RTP_PORT_ACTION = "rtp_port"
CONF_TX_USES_ESP_AUDIO_STACK = "_tx_uses_esp_audio_stack"

TRANSPORT_TCP = "tcp"
TRANSPORT_UDP = "udp"
VIDEO_CODEC_JPEG = "jpeg"
VIDEO_CODEC_H264 = "h264"
AUDIO_CODEC_PCM = "pcm"
AUDIO_CODEC_OPUS = "opus"
AUDIO_CODEC_G722 = "g722"

voip_stack_ns = cg.esphome_ns.namespace("voip_stack")
VoipStack = voip_stack_ns.class_("VoipStack", cg.Component)
SipRingtone = voip_stack_ns.struct("SipRingtone")
TransportType = voip_stack_ns.enum("TransportType", is_class=True)
ToneCountry = voip_stack_ns.enum("ToneCountry", is_class=True)
PcmFormat = voip_stack_ns.enum("PcmFormat", is_class=True)
AudioCodec = voip_stack_ns.enum("AudioCodec", is_class=True)
EncodedVideoSource = voip_stack_ns.class_("EncodedVideoSource")
EncodedVideoSink = voip_stack_ns.class_("EncodedVideoSink")
EncodedFrameRenderer = cg.esphome_ns.namespace("video_renderer").class_("EncodedFrameRenderer")
RendererVideoSink = voip_stack_ns.class_("RendererVideoSink", EncodedVideoSink)
S3RendererVideoSink = voip_stack_ns.class_("S3RendererVideoSink", RendererVideoSink)
P4RendererVideoSink = voip_stack_ns.class_("P4RendererVideoSink", RendererVideoSink)
CONF_RENDERER_SINK_ID = "renderer_sink_adapter_id"
VideoCodec = voip_stack_ns.enum("VideoCodec", is_class=True)

PCM_FORMAT_IDS = {
    "s16le": 1,
    "s24le": 2,
    "s24le_in_s32": 3,
    "s32le": 4,
}
AUDIO_CODEC_IDS = {
    AUDIO_CODEC_PCM: 0,
    AUDIO_CODEC_OPUS: 1,
    AUDIO_CODEC_G722: 2,
}

SUPPORTED_PHONE_SAMPLE_RATES = (8000, 12000, 16000, 24000, 32000, 44100, 48000)
UDP_SAFE_PAYLOAD_BYTES = 1200
UDP_IMPLEMENTATION_MAX_PAYLOAD_BYTES = 1488


def _validate_endpoint_label(value):
    value = cv.string(value)
    if len(value.encode("utf-8")) > 32:
        raise cv.Invalid("must be at most 32 UTF-8 bytes")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or ch in "|,;" for ch in value):
        raise cv.Invalid("must not contain control characters, |, comma or semicolon")
    return value


def _validate_contact_name(value):
    value = _validate_endpoint_label(value)
    if not value:
        raise cv.Invalid("must not be empty")
    return value


def resolve_parent_id(config):
    if CONF_VOIP_STACK_ID in config:
        return config[CONF_VOIP_STACK_ID]
    try:
        full_config = fv.full_config.get()
    except LookupError:
        full_config = CORE.config
    voip_configs = full_config.get("voip_stack", [])
    if isinstance(voip_configs, dict):
        voip_configs = [voip_configs]
    if len(voip_configs) != 1:
        raise cv.Invalid("voip_stack_id is required when zero or multiple voip_stack components are configured")
    return voip_configs[0]["id"]


def _validate_voip_audio_format(value):
    if (value[CONF_SAMPLE_RATE] * value[CONF_FRAME_MS]) % 1000 != 0:
        raise cv.Invalid(
            f"sample_rate {value[CONF_SAMPLE_RATE]} and frame_ms {value[CONF_FRAME_MS]} "
            "do not form whole PCM frames"
        )
    if value[CONF_AUDIO_CODEC] == AUDIO_CODEC_OPUS:
        if value[CONF_SAMPLE_RATE] not in (8000, 12000, 16000, 24000, 48000):
            raise cv.Invalid("Opus supports sample_rate 8000, 12000, 16000, 24000 or 48000")
        if value[CONF_PCM_FORMAT] != "s16le" or value[CONF_CHANNELS] != 1:
            raise cv.Invalid("Opus RTP requires mono s16le PCM at the ESP audio boundary")
        if value[CONF_FRAME_MS] not in (10, 20):
            raise cv.Invalid("Opus RTP currently supports frame_ms 10 or 20")
    if value[CONF_AUDIO_CODEC] == AUDIO_CODEC_G722:
        if (value[CONF_SAMPLE_RATE], value[CONF_PCM_FORMAT], value[CONF_CHANNELS]) != (16000, "s16le", 1):
            raise cv.Invalid("G722 requires mono s16le PCM at 16000 Hz; its RTP clock is 8000 Hz")
        if value[CONF_FRAME_MS] not in (10, 20):
            raise cv.Invalid("G722 currently supports frame_ms 10 or 20 at 64 kbit/s")
    return value


def _validate_voip_audio_config(value):
    seen = set()
    formats = {CONF_TX: [], CONF_RX: []}
    for codec in value[CONF_AUDIO_CODECS]:
        name = codec[CONF_AUDIO_CODEC]
        if name in seen:
            raise cv.Invalid(f"audio.codecs contains more than one {name} entry")
        seen.add(name)
        if not codec[CONF_TX] and not codec[CONF_RX]:
            raise cv.Invalid(f"audio.codecs {name} must declare tx, rx, or both")
        for direction in (CONF_TX, CONF_RX):
            for declared in codec[direction]:
                fmt = _validate_voip_audio_format({**declared, CONF_AUDIO_CODEC: name})
                if fmt in formats[direction]:
                    raise cv.Invalid(f"audio.codecs contains a duplicate {direction} format")
                formats[direction].append(fmt)
    for direction, extra in ((CONF_TX, CONF_TX_FORMATS), (CONF_RX, CONF_RX_FORMATS)):
        if len(formats[direction]) > 8:
            raise cv.Invalid(f"audio.codecs supports at most 8 {direction} formats across all codecs")
        value[direction] = formats[direction][0] if formats[direction] else None
        value[extra] = formats[direction][1:]
    return value


def _reject_legacy_audio_config(value):
    if isinstance(value, dict) and any(key in value for key in (CONF_TX, CONF_RX, CONF_TX_FORMATS, CONF_RX_FORMATS)):
        raise cv.Invalid("Legacy audio.tx/rx/tx_formats/rx_formats were replaced by audio.codecs. "
                         "Declare a list of codec objects, each with codec and ordered tx/rx format lists.")
    return value


def _validate_tx_reframe_formats(tx_fmt: dict, tx_formats: list[dict]) -> None:
    for fmt in tx_formats:
        if fmt[CONF_CHANNELS] != tx_fmt[CONF_CHANNELS]:
            raise cv.Invalid("TX alternatives must use the microphone channel count")
        if fmt[CONF_SAMPLE_RATE] == tx_fmt[CONF_SAMPLE_RATE] and fmt[CONF_PCM_FORMAT] == tx_fmt[CONF_PCM_FORMAT]:
            continue
        if fmt[CONF_PCM_FORMAT] != "s16le" or tx_fmt[CONF_PCM_FORMAT] != "s16le":
            raise cv.Invalid("TX sample-rate conversion requires s16le microphone PCM and alternatives")


def _format_rtp_mapping_key(fmt: dict):
    if fmt[CONF_AUDIO_CODEC] == AUDIO_CODEC_OPUS:
        return (AUDIO_CODEC_OPUS, 48000, 2, None)
    if fmt[CONF_AUDIO_CODEC] == AUDIO_CODEC_G722:
        return (AUDIO_CODEC_G722, 8000, 1, None)
    samples = fmt[CONF_SAMPLE_RATE] * fmt[CONF_FRAME_MS] // 1000 * fmt[CONF_CHANNELS]
    wire_bits = _format_rtp_payload_bytes(fmt) * 8 // samples
    return (AUDIO_CODEC_PCM, fmt[CONF_SAMPLE_RATE], fmt[CONF_CHANNELS], wire_bits)


def _validate_rtp_duplex_mapping(audio: dict) -> None:
    if audio[CONF_TX] is None or audio[CONF_RX] is None:
        return
    transmitted = {_format_rtp_mapping_key(fmt) for fmt in (audio[CONF_TX], *audio[CONF_TX_FORMATS])}
    received = {_format_rtp_mapping_key(fmt) for fmt in (audio[CONF_RX], *audio[CONF_RX_FORMATS])}
    if transmitted.isdisjoint(received):
        raise cv.Invalid(
            "Bidirectional SIP audio requires at least one RTP mapping supported by both tx and rx. "
            "Declare real alternatives in both directions; ptime may differ."
        )


CODEC_PCM_FORMAT_SCHEMA = cv.Schema({
    cv.Required(CONF_SAMPLE_RATE): cv.one_of(*SUPPORTED_PHONE_SAMPLE_RATES, int=True),
    cv.Optional(CONF_PCM_FORMAT, default="s16le"): cv.one_of(*PCM_FORMAT_IDS.keys(), lower=True),
    cv.Optional(CONF_CHANNELS, default=1): cv.one_of(1, 2, int=True),
    cv.Required(CONF_FRAME_MS): cv.one_of(10, 16, 20, 32, int=True),
})
PHONE_CODECS_SCHEMA = cv.All(
    _reject_legacy_audio_config,
    cv.Schema({cv.Required(CONF_AUDIO_CODECS): cv.All(cv.ensure_list(cv.Schema({
        cv.Required(CONF_AUDIO_CODEC): cv.one_of(*AUDIO_CODEC_IDS.keys(), lower=True),
        cv.Optional(CONF_TX, default=[]): cv.ensure_list(CODEC_PCM_FORMAT_SCHEMA),
        cv.Optional(CONF_RX, default=[]): cv.ensure_list(CODEC_PCM_FORMAT_SCHEMA),
    })), cv.Length(min=1))}),
    _validate_voip_audio_config,
)

def _validate_video_payload_type(value):
    value = cv.int_(value)
    if value == 26 or 96 <= value <= 127:
        return value
    raise cv.Invalid("must be RTP/JPEG static payload type 26 or a dynamic payload type from 96 to 127")


def _validate_video_config(value):
    codec = value[CONF_CODEC]
    if CONF_SOURCE in value and CONF_CAMERA_ID in value:
        raise cv.Invalid(
            "Use only one of voip_stack.video.source or voip_stack.video.camera_id."
        )
    if codec == VIDEO_CODEC_H264 and CONF_CAMERA_ID in value:
        raise cv.Invalid(
            "voip_stack.video.codec: h264 requires an encoded source; camera_id "
            "is the standard JPEG camera adapter."
        )
    if CONF_OFFER_PAYLOAD_TYPE not in value:
        value[CONF_OFFER_PAYLOAD_TYPE] = (
            26 if codec == VIDEO_CODEC_JPEG else 103
        )
    if codec == VIDEO_CODEC_JPEG and value[CONF_OFFER_PAYLOAD_TYPE] != 26:
        raise cv.Invalid(
            "voip_stack.video.codec: jpeg uses the static RTP/JPEG assignment and requires "
            "offer_payload_type: 26."
        )
    if codec == VIDEO_CODEC_H264 and not (
        96 <= value[CONF_OFFER_PAYLOAD_TYPE] <= 127
    ):
        raise cv.Invalid(
            "voip_stack.video.codec: h264 requires a dynamic offer_payload_type "
            "from 96 to 127."
        )
    if codec == VIDEO_CODEC_JPEG and (
        value[CONF_WIDTH] > 2040 or value[CONF_HEIGHT] > 2040
    ):
        raise cv.Invalid(
            "RTP/JPEG dimensions are encoded in 8-pixel blocks and cannot "
            "exceed 2040x2040."
        )
    return value


PHONE_VIDEO_SCHEMA = cv.All(cv.Schema(
    {
        cv.Required(CONF_CODEC): cv.one_of(
            VIDEO_CODEC_JPEG, VIDEO_CODEC_H264, lower=True
        ),
        cv.Optional(CONF_SOURCE): cv.use_id(EncodedVideoSource),
        # ESP32Camera implements camera::Camera in C++, but its Python codegen
        # declaration does not include that base. Use the real declared ID type.
        cv.Optional(CONF_CAMERA_ID): cv.use_id(esp32_camera_component.ESP32Camera),
        # Final validation accepts the actual declared sink or neutral renderer
        # type. The union cannot be expressed by use_id's single base type.
        cv.Optional(CONF_SINK): cv.use_id(None),
        cv.GenerateID(CONF_RENDERER_SINK_ID): cv.declare_id(RendererVideoSink),
        cv.Optional(CONF_WIDTH, default=640): cv.int_range(min=8, max=2048),
        cv.Optional(CONF_HEIGHT, default=480): cv.int_range(min=8, max=2048),
        cv.Optional(CONF_FRAMERATE, default=10): cv.int_range(min=1, max=60),
        cv.Optional(CONF_RTP_PORT, default=40002): cv.port,
        cv.Optional(CONF_OFFER_PAYLOAD_TYPE): _validate_video_payload_type,
        cv.Optional(CONF_MAX_RTP_PAYLOAD, default=1200): cv.int_range(
            min=576, max=1400
        ),
    }
), _validate_video_config)


def _format_container_bits(fmt: dict) -> int:
    pcm = fmt[CONF_PCM_FORMAT]
    if pcm == "s16le":
        return 16
    if pcm == "s24le":
        return 24
    return 32


def _validate_opus_geometry(formats: list[dict], *, receive: bool) -> None:
    opus = [fmt for fmt in formats if fmt[CONF_AUDIO_CODEC] == AUDIO_CODEC_OPUS]
    if not opus:
        return
    # A single preallocated decoder/encoder serves every packet duration at
    # this PCM geometry. Opus's fixed 48 kHz RTP clock is not the PCM rate.
    keys = (CONF_SAMPLE_RATE, CONF_PCM_FORMAT, CONF_CHANNELS)
    geometry = tuple(opus[0][key] for key in keys)
    if any(tuple(fmt[key] for key in keys) != geometry for fmt in opus):
        raise cv.Invalid("voip_stack Opus formats in one direction require the same PCM sample_rate, pcm_format and channels")
    if receive and any(tuple(fmt[key] for key in keys) != geometry for fmt in formats):
        raise cv.Invalid("voip_stack mixed PCM/Opus receive formats require the same decoded PCM sample_rate, pcm_format and channels")


def _format_rtp_payload_bytes(fmt: dict) -> int:
    if fmt[CONF_AUDIO_CODEC] == AUDIO_CODEC_OPUS:
        return 0
    if fmt[CONF_AUDIO_CODEC] == AUDIO_CODEC_G722:
        return 8 * fmt[CONF_FRAME_MS]  # 64 kbit/s, independently of 16 kHz PCM.
    samples = (fmt[CONF_SAMPLE_RATE] * fmt[CONF_FRAME_MS]) // 1000
    sample_bytes = 3 if fmt[CONF_PCM_FORMAT] == "s24le_in_s32" else (_format_container_bits(fmt) // 8)
    return samples * fmt[CONF_CHANNELS] * sample_bytes


def _declared_config_for_id(id_value):
    fconf = fv.full_config.get()
    path = fconf.get_path_for_id(id_value)[:-1]
    return fconf.get_config_for_path(path)


def _speaker_output_feedback_provider(speaker_id):
    """Resolve output-credit support at validation time, never a runtime graph."""
    fconf = fv.full_config.get()

    def references(value, target):
        if isinstance(value, dict):
            return sum(references(item, target) for key, item in value.items()
                       if not str(key).startswith("_speaker_output_feedback"))
        if isinstance(value, (list, tuple)):
            return sum(references(item, target) for item in value)
        return int(getattr(value, "id", None) == getattr(target, "id", None)
                   and not getattr(value, "is_declaration", True))

    current = speaker_id
    scoped = False
    seen = set()
    try:
        for _ in range(8):
            if str(current) in seen:
                return None
            seen.add(str(current))
            if not scoped and references(fconf, current) > 1:
                return None
            path = fconf.get_path_for_id(current)[:-1]
            node = fconf.get_config_for_path(path)
            if "source_speakers" in path:
                parent = fconf.get_config_for_path(path[:path.index("source_speakers")])
                if parent.get("platform") != "mixer":
                    return None
                scoped = True  # SourceSpeaker accounts only its own frames.
                current = parent["output_speaker"]
            elif node.get("platform") == "resampler":
                current = node["output_speaker"]
            else:
                if node.get("platform") == "esp_audio_stack" and not scoped:
                    parent_id = getattr(node.get("esp_audio_stack_id"), "id", None)
                    for other in fconf.get(CONF_SPEAKER, []):
                        if other is not node and other.get("platform") == "esp_audio_stack" and parent_id is not None:
                            if getattr(other.get("esp_audio_stack_id"), "id", None) == parent_id:
                                return None  # Direct callbacks would include another wrapper's frames.
                return current if node.get("platform") in ("esp_audio_stack", "i2s_audio") else None
    except (KeyError, ValueError, AttributeError, TypeError):
        return None  # Custom providers keep their existing admission contract.
    return None


def _speaker_master_volume_provider(speaker_id):
    """Resolve the Audio Stack master once, through existing speaker adapters."""
    fconf = fv.full_config.get()
    current = speaker_id
    seen = set()
    try:
        for _ in range(8):
            if str(current) in seen:
                return None
            seen.add(str(current))
            path = fconf.get_path_for_id(current)[:-1]
            node = fconf.get_config_for_path(path)
            if "source_speakers" in path:
                parent = fconf.get_config_for_path(path[:path.index("source_speakers")])
                if parent.get("platform") != "mixer":
                    return None
                current = parent["output_speaker"]
            elif node.get("platform") == "resampler":
                current = node["output_speaker"]
            else:
                return node.get("esp_audio_stack_id") if node.get("platform") == "esp_audio_stack" else None
    except (KeyError, ValueError, AttributeError, TypeError):
        return None
    return None


def _master_volume_number_for_provider(provider_id):
    """Use the existing canonical Audio control, never create another number."""
    provider_name = getattr(provider_id, "id", None)
    if provider_name is None:
        return None
    numbers = fv.full_config.get().get("number", [])
    if isinstance(numbers, dict):
        numbers = [numbers]
    matches = [entry["master_volume"][CONF_ID] for entry in numbers
               if entry.get("platform") == "esp_audio_stack" and "master_volume" in entry
               and getattr(entry.get("esp_audio_stack_id"), "id", None) == provider_name]
    if len(matches) > 1:
        raise cv.Invalid("The Native Master alias requires one master_volume number per Audio Stack")
    return matches[0] if matches else None


def _esp_audio_stack_parent_config(declaration: dict):
    parent_id = declaration.get("esp_audio_stack_id")
    if parent_id is None:
        return None
    return _declared_config_for_id(parent_id)


def _tx_uses_esp_audio_stack(config: dict) -> bool:
    if CONF_MICROPHONE in config:
        mic_config = _declared_config_for_id(config[CONF_MICROPHONE])
        return mic_config.get("platform") == "esp_audio_stack"
    if CONF_MICROPHONE_SOURCE in config:
        source = config[CONF_MICROPHONE_SOURCE]
        mic_config = _declared_config_for_id(source[CONF_MICROPHONE])
        return _esp_audio_stack_parent_config(mic_config) is not None
    return False


# === Action classes (for YAML: voip_stack.next_contact, etc.) ===
NextContactAction = voip_stack_ns.class_("NextContactAction", automation.Action)
PrevContactAction = voip_stack_ns.class_("PrevContactAction", automation.Action)
StartAction = voip_stack_ns.class_("StartAction", automation.Action)
StopAction = voip_stack_ns.class_("StopAction", automation.Action)
DumpDiagnosticsAction = voip_stack_ns.class_("DumpDiagnosticsAction", automation.Action)
AnswerCallAction = voip_stack_ns.class_("AnswerCallAction", automation.Action)
DeclineCallAction = voip_stack_ns.class_("DeclineCallAction", automation.Action)
CallToggleAction = voip_stack_ns.class_("CallToggleAction", automation.Action)
PublishEntityStatesAction = voip_stack_ns.class_("PublishEntityStatesAction", automation.Action)

# Parameterized actions
SetVolumeAction = voip_stack_ns.class_("SetVolumeAction", automation.Action)
SetMicGainDbAction = voip_stack_ns.class_("SetMicGainDbAction", automation.Action)
SetVideoSendAction = voip_stack_ns.class_("SetVideoSendAction", automation.Action)
SetContactAction = voip_stack_ns.class_("SetContactAction", automation.Action)
SendDtmfAction = voip_stack_ns.class_("SendDtmfAction", automation.Action)
VoipCanSendDtmfCondition = voip_stack_ns.class_("VoipCanSendDtmfCondition", automation.Condition)
CallAction = voip_stack_ns.class_("CallAction", automation.Action)
SetRemoteEndpointAction = voip_stack_ns.class_("SetRemoteEndpointAction", automation.Action)
AddContactAction = voip_stack_ns.class_("AddContactAction", automation.Action)
RemoveContactAction = voip_stack_ns.class_("RemoveContactAction", automation.Action)
FlushContactsAction = voip_stack_ns.class_("FlushContactsAction", automation.Action)
SetHaPeerNameAction = voip_stack_ns.class_("SetHaPeerNameAction", automation.Action)

# === Condition classes (for YAML: voip_stack.is_idle, etc.) ===
VoipIsActiveCondition = voip_stack_ns.class_("VoipIsActiveCondition", automation.Condition)
VoipIsIdleCondition = voip_stack_ns.class_("VoipIsIdleCondition", automation.Condition)
VoipIsRingingCondition = voip_stack_ns.class_("VoipIsRingingCondition", automation.Condition)
VoipIsInCallCondition = voip_stack_ns.class_("VoipIsInCallCondition", automation.Condition)
VoipIsCallingCondition = voip_stack_ns.class_("VoipIsCallingCondition", automation.Condition)
VoipIsRemoteRingingCondition = voip_stack_ns.class_("VoipIsRemoteRingingCondition", automation.Condition)
VoipIsIncomingCondition = voip_stack_ns.class_("VoipIsIncomingCondition", automation.Condition)
VoipDestinationIsCondition = voip_stack_ns.class_("VoipDestinationIsCondition", automation.Condition)
VoipIsHaDestinationCondition = voip_stack_ns.class_("VoipIsHaDestinationCondition", automation.Condition)

PHONEBOOK_CONTACT_SCHEMA = cv.Schema(
    {
        cv.Optional(CONF_ENTRY): cv.string,
        cv.Optional(CONF_NAME): _validate_contact_name,
        cv.Optional(CONF_IP): cv.ipv4address,
        cv.Optional("route"): cv.string_strict,
        cv.Optional("contact_id"): cv.string_strict,
        cv.Optional("kind"): cv.one_of("unknown", "esphome", "sip_account", "browser", "contact", "automation", "group", "service", "media_player", lower=True),
        cv.Optional("account_id"): registration.account_id,
        cv.Optional("auto_blf"): cv.boolean,
        cv.Optional(CONF_PORT, default=5060): cv.port,
        cv.Optional(CONF_RTP_PORT_ACTION, default=40000): cv.port,
        cv.Optional(CONF_TRANSPORT): cv.one_of(TRANSPORT_UDP, TRANSPORT_TCP, lower=True),
    }
)


def _validate_static_contact(value):
    value = PHONEBOOK_CONTACT_SCHEMA(value)
    for key, limit in (("route", 96), ("contact_id", 96), ("account_id", 32)):
        if key in value:
            value[key] = registration.bounded(value[key], limit)
            if any(ch in value[key] for ch in "|,;"):
                raise cv.Invalid(f"{key} cannot contain phonebook delimiters")
    if CONF_ENTRY in value:
        return value
    if CONF_NAME not in value:
        raise cv.Invalid("static contact requires name")
    if "route" in value and not value.get(CONF_IP):
        raise cv.Invalid("a static route requires an explicit SIP endpoint; use set_blf_watches for PBX-only resources")
    return value


def _static_contact_entry(contact, default_transport: str) -> str:
    if CONF_ENTRY in contact:
        return contact[CONF_ENTRY]
    name = contact[CONF_NAME]
    ip = contact.get(CONF_IP, "")
    if not ip:
        return name
    transport = contact.get(CONF_TRANSPORT) or default_transport
    transport = "sip_tcp" if transport == TRANSPORT_TCP else "sip_udp"
    if "route" in contact:
        return f"{name}|{contact['route']}|{ip}|{contact[CONF_PORT]}|{contact[CONF_RTP_PORT_ACTION]}|{transport}"
    return f"{name}|{ip}|{contact[CONF_PORT]}|{contact[CONF_RTP_PORT_ACTION]}|{transport}"

def _distinctive_ringtones(value):
    """Only named, embedded audio files can be selected by an incoming INVITE."""
    if not isinstance(value, dict):
        raise cv.Invalid("distinctive_ringtones must map Alert-Info keys to audio_file IDs")
    result = {}
    for key, file_id in value.items():
        if not isinstance(key, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,31}", key):
            raise cv.Invalid("Use a 1 to 32 character Alert-Info key starting with a letter or digit")
        key = key.lower()
        normalized = key.replace("_", "").replace("-", "")
        if any(word in normalized for word in ("autoanswer", "answerafter", "intercom", "paging", "autopickup")):
            raise cv.Invalid("Auto-answer and intercom keys are reserved")
        if key in result:
            raise cv.Invalid("Duplicate Alert-Info key (case insensitive)")
        result[key] = cv.use_id(audio.AudioFile)(cv.string_strict(file_id))
    return result


VoipHAIntegration = voip_stack_ns.class_("VoipHAIntegration", cg.Component, cg.Parented.template(VoipStack))

CONFIG_SCHEMA = cv.All(cv.require_esphome_version(2026, 12, 0), ha_integration.prepare, cv.Schema(
    {
        cv.Optional("ha_integration"): ha_integration.schema,
        cv.Optional("registration"): registration.SCHEMA,
        cv.Optional(CONF_CALLER_IMAGES, default=False): cv.boolean,
        cv.Optional(CONF_DISTINCTIVE_RINGTONES): _distinctive_ringtones,
        cv.Optional("blf"): blf.SCHEMA,
        cv.Optional("on_blf_state"): automation.validate_automation(),
        cv.Optional("on_registration_state"): automation.validate_automation(),
        cv.GenerateID("ha_adapter_id"): cv.declare_id(VoipHAIntegration),
        cv.Optional("legacy_ha_package"): cv.invalid("This VoIP HA package is retired in 2026.10.0. Remove its packages entry and enable api: custom_services: true; voip_stack now provides discovery, actions and phonebook integration."),
        cv.GenerateID(): cv.declare_id(VoipStack),
        # SIP signaling transport. Use transport: tcp for SIP/TCP or
        # transport: udp for SIP/UDP. Audio remains RTP/UDP.
        cv.Optional(CONF_TRANSPORT, default=TRANSPORT_UDP): cv.one_of(
            TRANSPORT_TCP, TRANSPORT_UDP, lower=True
        ),
        cv.Optional(CONF_UDP_MAX_PAYLOAD, default=UDP_SAFE_PAYLOAD_BYTES): cv.int_range(
            min=576, max=UDP_IMPLEMENTATION_MAX_PAYLOAD_BYTES
        ),
        cv.Optional(CONF_SIP_PORT, default=5060): cv.port,
        cv.Optional(CONF_RTP_PORT, default=40000): cv.port,
        cv.Optional(CONF_STATIC_CONTACTS, default=[]): cv.ensure_list(
            _validate_static_contact
        ),
        cv.Optional(CONF_EXTENSION, default=""): _validate_endpoint_label,
        **{cv.Optional(field): cv.invalid(
            "Group memberships and conference ringing are configured on the phone account in Home Assistant. "
            "Remove firmware group declarations."
        ) for field in ("ring_groups", "queues", "conference_groups", "conference_ring")},
        cv.Optional(CONF_PAGING_AUTO_ANSWER_PEERS, default=[]): cv.ensure_list(cv.ipv4address),
        # A normal SIP destination, independent of directory provider or UI.
        cv.Optional(CONF_INITIAL_CONTACT, default=""): lambda value: registration.bounded(cv.string(value).strip(), 2048),
        cv.Optional("use_ha_as_first_contact"): cv.invalid(
            "use_ha_as_first_contact is retired. Use initial_contact with a SIP username, "
            "number or URI; leave it empty for the first alphabetical contact."
        ),
        cv.Optional("delete_contact_missing_from"): cv.invalid(
            "delete_contact_missing_from is retired. Use ldap_directory for synchronized directories, "
            "or remove_contact/flush_contacts for explicit local contact changes."
        ),
        # Targeted diagnostics: logs PCM peak/RMS on VoIP TX/RX.
        # Keep disabled by default; enable only on devices under audio-level test.
        cv.Optional(CONF_AUDIO_DEBUG, default=False): cv.boolean,
        # VoIP wire PCM contract. `tx` is microphone/source -> wire;
        # `rx` is wire -> speaker/sink. They are intentionally independent:
        # an AFE mic can publish 16 kHz while the speaker sink accepts 48 kHz.
        cv.Required(CONF_AUDIO): PHONE_CODECS_SCHEMA,
        cv.Optional(CONF_VIDEO): PHONE_VIDEO_SCHEMA,
        # Compile-time gate for per-frame/packet diagnostics. Disabled builds
        # contain neither hot-path log branches nor their format strings.
        cv.Optional(CONF_VIDEO_DEBUG, default=False): cv.boolean,
        # Preferred path: use the native ESPHome microphone directly. Maintained
        # esp_audio_stack profiles already expose 16 kHz / 16-bit / mono audio,
        # so MicrophoneSource would only add an avoidable copy/conversion pass.
        cv.Optional(CONF_MICROPHONE): cv.use_id(microphone.Microphone),
        # Compatibility/advanced path for raw microphones that need channel,
        # bit-depth, or integer gain conversion before voip_stack sees them.
        cv.Optional(CONF_MICROPHONE_SOURCE): microphone.microphone_source_schema(
            min_bits_per_sample=16,
            max_bits_per_sample=32,
            min_channels=1,
            max_channels=2,
        ),
        cv.Optional(CONF_SPEAKER): cv.use_id(speaker.Speaker),
        # DC offset removal for mics with significant DC bias (e.g., SPH0645)
        cv.Optional(CONF_DC_OFFSET_REMOVAL, default=False): cv.boolean,
        # Place VoIP network task stacks in PSRAM. The TX task exists only
        # when a microphone is configured; transport/control tasks are owned by
        # the selected transport. Default false keeps stacks in internal RAM,
        # required on plain ESP32 boards without PSRAM. Set true on heavy S3/P4
        # builds when PSRAM stacks are enabled in sdkconfig.
        cv.Optional(CONF_TASK_STACKS_IN_PSRAM, default=False): cv.boolean,
        # Realtime audio task stacks can remain in internal RAM while the
        # signaling/video workers follow task_stacks_in_psram. Realtime audio
        # defaults to internal RAM even when the other task stacks use PSRAM.
        cv.Optional(CONF_AUDIO_TASK_STACKS_IN_PSRAM, default=False): cv.boolean,
        # Byte sizes for the realtime audio workers. Defaults preserve the
        # historical budget; constrained profiles may reduce them only after
        # measuring task high-water marks under full concurrent load.
        cv.Optional(CONF_TX_NOISE_SUPPRESSION): cv.one_of("nsnet2", "nsnet3", lower=True),
        cv.Optional(CONF_TX_TASK_CORE, default=0): cv.int_range(min=0, max=1),
        cv.Optional(CONF_TX_TASK_STACK_SIZE, default=12288): cv.int_range(
            min=4096, max=32768
        ),
        cv.Optional(CONF_RX_TASK_STACK_SIZE, default=12288): cv.int_range(
            min=4096, max=32768
        ),
        # Standalone VoIP DSP/AEC was removed. Use native ESPHome mic/speaker
        # directly, or put software AEC/AFE on esp_audio_stack and pass its
        # microphone/speaker facade here.
        cv.Optional(CONF_PROCESSOR_ID): cv.invalid(
            "voip_stack.processor_id was removed. Use native ESPHome "
            "microphone/speaker directly, or put processor_id on esp_audio_stack "
            "for software AEC/AFE."
        ),
        cv.Optional(CONF_AEC_REF_DELAY_MS): cv.invalid(
            "voip_stack.aec_reference_delay_ms was removed with standalone "
            "VoIP AEC. Configure AEC on esp_audio_stack instead."
        ),
        # Place VoIP staging buffers in PSRAM. This applies only to buffers
        # still owned by voip_stack: the optional mic ring, TX chunk, and mic
        # processing scratch. Software AEC/AFE buffers belong to esp_audio_stack.
        cv.Optional(CONF_BUFFERS_IN_PSRAM, default=False): cv.boolean,
        # SIP/SDP transaction payloads are retained for RFC retransmission and
        # dialog recovery but never touched by the realtime media path.
        cv.Optional(
            CONF_SIGNALING_BUFFERS_IN_PSRAM, default=False
        ): _validate_signaling_buffers_in_psram,
        # Components supply no application ringing policy. Omission and zero
        # are unlimited; maintained packages explicitly configure outgoing time.
        cv.Optional(CONF_RINGING_TIMEOUT): cv.positive_time_period_milliseconds,
        cv.Optional(CONF_CALLING_TIMEOUT): _validate_calling_timeout,
        # Trigger when incoming call (auto_answer OFF)
        cv.Optional(CONF_ON_RINGING): automation.validate_automation(single=True),
        # Trigger when in_call starts
        cv.Optional(CONF_ON_IN_CALL): automation.validate_automation(single=True),
        # Trigger when state returns to idle
        cv.Optional(CONF_ON_IDLE): automation.validate_automation(single=True),
        cv.Optional(CONF_ON_DTMF): automation.validate_automation(single=True),
        cv.Optional("on_message_waiting"): automation.validate_automation(),
        # Trigger on negotiated video media lifecycle edges
        cv.Optional(CONF_ON_VIDEO_START): automation.validate_automation(single=True),
        cv.Optional(CONF_ON_VIDEO_END): automation.validate_automation(single=True),
        # FSM triggers
        cv.Optional(CONF_ON_CALLING): automation.validate_automation(single=True),
        cv.Optional(CONF_ON_CALL_PROGRESS): automation.validate_automation(single=True),
        cv.Optional(CONF_TONE_COUNTRY, default="ITU"): cv.All(
            lambda value: "OFF" if value is False else value, cv.one_of(*TONE_COUNTRIES, upper=True)
        ),
        cv.Optional(CONF_ON_DEST_RINGING): automation.validate_automation(single=True),
        cv.Optional(CONF_ON_INCOMING_CALL): automation.validate_automation(single=True),
        cv.Optional(CONF_ON_OUTGOING_CALL): automation.validate_automation(single=True),
        cv.Optional(CONF_ON_BRIDGE_REQUEST): automation.validate_automation(single=True),
        cv.Optional(CONF_ON_HANGUP): automation.validate_automation(single=True),
        cv.Optional(CONF_ON_CALL_FAILED): automation.validate_automation(single=True),
        cv.Optional(CONF_ON_DESTINATION_CHANGED): automation.validate_automation(single=True),
        cv.Optional(CONF_ON_PEER_CHANGED): automation.validate_automation(single=True),
        # Fires after every real phonebook mutation: LDAP commit, manual
        # add/remove/set/flush.
        cv.Optional(CONF_ON_PHONEBOOK_UPDATE): automation.validate_automation(single=True),
        # Additional TCP socket headroom for full-experience firmware where HA
        # API/logging, media HTTP, TTS/announcement HTTP and VoIP calls can overlap.
        # Validation-only: no runtime code is generated by this option.
        cv.Optional(CONF_NETWORK_SOCKET_HEADROOM, default=0): cv.int_range(
            min=0, max=32
        ),
    }
).extend(cv.COMPONENT_SCHEMA))


def _consume_voip_sockets(config):
    """Reserve SIP/RTP sockets, including a bounded REFER handoff.

    The current TCP dialog and its replacement can coexist until commit or
    rollback. A third client slot allows the listener to accept and reject an
    unrelated connection without borrowing either dialog's socket.
    """
    from esphome.components import socket

    # SIP signaling can be UDP or TCP; audio remains RTP/UDP. The third UDP
    # socket is a private event-driven wake channel included in the SIP
    # select() set, so command handling never needs a polling timeout.
    socket.consume_sockets(3, "voip_stack_sip", socket.SocketType.UDP)(config)
    socket.consume_sockets(3, "voip_stack_sip_tcp")(config)
    socket.consume_sockets(1, "voip_stack_sip", socket.SocketType.TCP_LISTEN)(config)
    if registration.engine_enabled(config):
        # Runtime provisioning can fill every compiled slot with a TCP account.
        # UDP registrations reuse the existing bound signaling socket. One
        # additional accepted stream can coexist with both dialog owners;
        # retain the existing transient accept/reject socket reserve.
        socket.consume_sockets(config["registration"]["max_accounts"] + 1, "voip_stack_registration")(config)
    if CONF_VIDEO in config:
        # Separate RTP/RTCP sockets plus a private event-driven wake socket.
        # They exist only in video builds; audio-only firmware pays nothing.
        socket.consume_sockets(3, "voip_stack_video", socket.SocketType.UDP)(config)
    extra = config.get(CONF_NETWORK_SOCKET_HEADROOM, 0)
    if extra:
        socket.consume_sockets(extra, "voip_stack_headroom")(config)
    return config


def _final_validate(config):
    """Cross-component validation + socket reservation."""
    if (
        CONF_CALLING_TIMEOUT not in config
        and CONF_RINGING_TIMEOUT in config
        and config[CONF_RINGING_TIMEOUT].total_milliseconds > 0
    ):
        _LOGGER.warning(
            "voip_stack.ringing_timeout now applies only to incoming calls. "
            "Set calling_timeout explicitly to limit outgoing calls and REFER "
            "attempts; an omitted value or 0s leaves them unlimited."
        )
    registration.final_validate(config)
    if tones := config.get(CONF_DISTINCTIVE_RINGTONES):
        # Only the top-level audio_file component registers audio-file:// IDs.
        named = {str(item[CONF_ID]) for item in fv.full_config.get().get("audio_file", [])}
        if any(str(file_id) not in named for file_id in tones.values()):
            raise cv.Invalid("distinctive_ringtones requires a top-level audio_file ID for each sound")
    ha_integration.validate(config, fv.full_config.get())
    blf.final_validate(config, fv.full_config.get())
    protocol = config.get(CONF_TRANSPORT, TRANSPORT_UDP)
    audio_task_stacks_in_psram = config[CONF_AUDIO_TASK_STACKS_IN_PSRAM]
    if config[CONF_TASK_STACKS_IN_PSRAM] or audio_task_stacks_in_psram:
        if "psram" not in fv.full_config.get():
            raise cv.Invalid(
                "voip_stack task stacks in PSRAM require the psram component"
            )
        if esp32.get_esp32_variant() == esp32.VARIANT_ESP32:
            raise cv.Invalid(
                "voip_stack task stacks in PSRAM are unsafe on the original ESP32 because "
                "the SIP/RTP tasks call Wi-Fi/lwIP code while flash cache can be disabled. "
                "Keep task stacks in internal RAM on ESP32; ESP32-S3/P4 are supported."
            )
    if CONF_MICROPHONE in config and CONF_MICROPHONE_SOURCE in config:
        raise cv.Invalid(
            "Use only one of voip_stack.microphone or voip_stack.microphone_source."
        )
    if (
        CONF_MICROPHONE not in config
        and CONF_MICROPHONE_SOURCE not in config
        and CONF_SPEAKER not in config
    ):
        raise cv.Invalid(
            "voip_stack requires at least one audio direction: configure a "
            "microphone/microphone_source, a speaker, or both."
        )
    if CONF_VIDEO in config:
        video = config[CONF_VIDEO]
        if CONF_SINK in video:
            if video[CONF_SINK].id is None:
                raise cv.Invalid("video.sink requires an explicit renderer or sink ID", path=[CONF_VIDEO, CONF_SINK])
            full = fv.full_config.get()
            declaration = full.get_config_for_path(full.get_path_for_id(video[CONF_SINK]))
            declared_type = declaration.type
            if not (hasattr(declared_type, "inherits_from") and (declared_type.inherits_from(EncodedVideoSink) or declared_type.inherits_from(EncodedFrameRenderer))):
                raise cv.Invalid("video.sink must reference an encoded video sink or video renderer", path=[CONF_VIDEO, CONF_SINK])
            video[CONF_SINK].type = declared_type
            if declared_type.inherits_from(EncodedFrameRenderer):
                video[CONF_RENDERER_SINK_ID].type = (P4RendererVideoSink if str(declared_type) == "p4_video_renderer::P4VideoRenderer" else S3RendererVideoSink if str(declared_type) == "esp_video_renderer::EspVideoRenderer" else RendererVideoSink)
        if (
            CONF_SOURCE not in video
            and CONF_CAMERA_ID not in video
            and CONF_SINK not in video
        ):
            raise cv.Invalid(
                "voip_stack.video requires at least one of source, camera_id or sink."
            )
        if video[CONF_RTP_PORT] == config[CONF_RTP_PORT]:
            raise cv.Invalid(
                "voip_stack.video.rtp_port must differ from the audio rtp_port."
            )
        if video[CONF_RTP_PORT] + 1 == config[CONF_RTP_PORT]:
            raise cv.Invalid(
                "voip_stack.video RTCP port overlaps the audio RTP port."
            )
        if video[CONF_RTP_PORT] >= 65535:
            raise cv.Invalid(
                "voip_stack.video.rtp_port must leave the following UDP port "
                "available for RTCP."
            )
    elif config[CONF_VIDEO_DEBUG]:
        raise cv.Invalid("voip_stack.video_debug requires voip_stack.video.")

    audio_cfg = config[CONF_AUDIO]
    if CONF_MICROPHONE not in config and CONF_MICROPHONE_SOURCE not in config:
        audio_cfg[CONF_TX] = None
        audio_cfg[CONF_TX_FORMATS] = []
    if CONF_SPEAKER not in config:
        audio_cfg[CONF_RX] = None
        audio_cfg[CONF_RX_FORMATS] = []
    if audio_cfg[CONF_TX] is None and audio_cfg[CONF_RX] is None:
        raise cv.Invalid("audio.codecs must declare a format for at least one configured microphone or speaker direction")
    config[CONF_TX_USES_ESP_AUDIO_STACK] = audio_cfg[CONF_TX] is not None and _tx_uses_esp_audio_stack(config)
    tx_fmt = audio_cfg[CONF_TX]
    rx_fmt = audio_cfg[CONF_RX]
    if CONF_TX_NOISE_SUPPRESSION in config:
        esp32.only_on_variant(
            supported=[esp32.VARIANT_ESP32S3, esp32.VARIANT_ESP32P4],
            msg_prefix="voip_stack tx_noise_suppression",
        )(config)
        cv.requires_component(psram.DOMAIN)(config)
        if not config[CONF_TX_USES_ESP_AUDIO_STACK] or CONF_MICROPHONE not in config:
            raise cv.Invalid("tx_noise_suppression requires an ESP Audio Stack microphone")
        if (tx_fmt[CONF_SAMPLE_RATE], tx_fmt[CONF_CHANNELS], tx_fmt[CONF_PCM_FORMAT]) != (16000, 1, "s16le"):
            raise cv.Invalid("tx_noise_suppression requires 16 kHz mono s16le microphone PCM")
        mic = _declared_config_for_id(config[CONF_MICROPHONE])
        if "wake_filter" in mic:
            raise cv.Invalid("Use the ordinary processed microphone for TX, not the wake filter")
    if config[CONF_TX_TASK_CORE] == 1:
        if tx_fmt is None:
            raise cv.Invalid("tx_task_core requires an active microphone TX format")
        esp32.only_on_variant(
            supported=[esp32.VARIANT_ESP32S3, esp32.VARIANT_ESP32P4],
            msg_prefix="voip_stack tx_task_core: 1",
        )(config)
        if esp32.user_sdkconfig_bool("CONFIG_FREERTOS_UNICORE"):
            raise cv.Invalid("tx_task_core: 1 requires dual-core FreeRTOS")
    if tx_fmt is not None:
        _validate_tx_reframe_formats(tx_fmt, audio_cfg[CONF_TX_FORMATS])

    if protocol in (TRANSPORT_UDP, TRANSPORT_TCP):
        audio_cfg = config[CONF_AUDIO]
        max_payload = config[CONF_UDP_MAX_PAYLOAD]
        checks = []
        for key, extra in ((CONF_TX, CONF_TX_FORMATS), (CONF_RX, CONF_RX_FORMATS)):
            if audio_cfg[key] is not None:
                checks.append((key, audio_cfg[key]))
                checks.extend((extra, fmt) for fmt in audio_cfg[extra])
        for direction, fmt in checks:
            if fmt[CONF_PCM_FORMAT] == "s32le":
                raise cv.Invalid(
                    f"voip_stack audio.{direction} uses s32le, which has no standard RTP L16/L24 mapping. "
                    "Use s24le_in_s32 for 24-bit samples stored in 32-bit containers."
                )
            payload_bytes = _format_rtp_payload_bytes(fmt)
            receive = direction in (CONF_RX, CONF_RX_FORMATS)
            payload_limit = 2036 if receive else max_payload
            decoded_bytes = ((fmt[CONF_SAMPLE_RATE] * fmt[CONF_FRAME_MS]) // 1000
                             * fmt[CONF_CHANNELS] * (_format_container_bits(fmt) // 8))
            if receive and decoded_bytes > 2048:
                raise cv.Invalid("RTP receive PCM exceeds the fixed 2048-byte decode buffer")
            if payload_bytes > payload_limit:
                raise cv.Invalid(
                    f"voip_stack RTP audio.{direction} payload is {payload_bytes} bytes, "
                    f"above the {direction} RTP payload limit of {payload_limit}. "
                    "ESPHome editor action required: lower audio sample_rate, channels, pcm_format, "
                    "or frame_ms for this SIP/RTP profile. "
                    + ("Receive wire/decoded buffers are fixed independently of udp_max_payload." if receive else
                       "Only raise udp_max_payload when this LAN is intentionally configured for larger datagrams; "
                       "the default limit is 1200 bytes.")
                )
        _validate_rtp_duplex_mapping(audio_cfg)
        if audio_cfg[CONF_RX] is not None:
            received = [audio_cfg[CONF_RX], *audio_cfg[CONF_RX_FORMATS]]
            for fmt in received:
                maximum = max(other[CONF_FRAME_MS] for other in received
                              if _format_rtp_mapping_key(other) == _format_rtp_mapping_key(fmt))
                decoded = (fmt[CONF_SAMPLE_RATE] * maximum // 1000 * fmt[CONF_CHANNELS]
                           * (_format_container_bits(fmt) // 8))
                if decoded > 2048:
                    raise cv.Invalid("RTP receive mapping exceeds the fixed 2048-byte decode buffer at its declared maximum duration")

    opus_tx = tx_fmt is not None and any(
        fmt[CONF_AUDIO_CODEC] == AUDIO_CODEC_OPUS for fmt in (tx_fmt, *audio_cfg[CONF_TX_FORMATS])
    )
    opus_rx = rx_fmt is not None and any(
        fmt[CONF_AUDIO_CODEC] == AUDIO_CODEC_OPUS for fmt in (rx_fmt, *audio_cfg[CONF_RX_FORMATS])
    )
    if opus_tx or opus_rx:
        for key, extra in ((CONF_TX, CONF_TX_FORMATS), (CONF_RX, CONF_RX_FORMATS)):
            if audio_cfg[key] is not None:
                _validate_opus_geometry([audio_cfg[key], *audio_cfg[extra]], receive=key == CONF_RX)
        if esp32.get_esp32_variant() == "ESP32P4":
            raise cv.Invalid("ESP32-P4 profiles use PCM; Opus is excluded on P4")
        if any(name in fv.full_config.get() for name in ("voice_assistant", "micro_wake_word", "sendspin")):
            raise cv.Invalid("Opus is reserved for VoIP-only profiles; full profiles use PCM")
        if "psram" not in fv.full_config.get():
            raise cv.Invalid("voip_stack Opus requires PSRAM for codec state and working memory")

    if CONF_MICROPHONE in config and tx_fmt is not None:
        try:
            audio.final_validate_audio_schema(
                "voip_stack",
                audio_device=CONF_MICROPHONE,
                bits_per_sample=_format_container_bits(tx_fmt),
                channels=tx_fmt[CONF_CHANNELS],
                sample_rate=tx_fmt[CONF_SAMPLE_RATE],
                audio_device_issue=True,
            )(config)
        except AssertionError:
            _LOGGER.warning(
                "voip_stack could not validate the referenced microphone audio "
                "format because that microphone component does not publish ESPHome "
                "audio stream limits. Continuing with the explicitly declared "
                "voip_stack.audio.tx format."
            )

    if CONF_MICROPHONE_SOURCE in config and tx_fmt is not None:
        microphone.final_validate_microphone_source_schema(
            "voip_stack", sample_rate=tx_fmt[CONF_SAMPLE_RATE]
        )(config[CONF_MICROPHONE_SOURCE])

    if CONF_SPEAKER in config and rx_fmt is not None:
        config["_master_volume_provider"] = _speaker_master_volume_provider(config[CONF_SPEAKER])
        config["_master_volume_number"] = _master_volume_number_for_provider(config["_master_volume_provider"])
        config["_speaker_output_feedback"] = _speaker_output_feedback_provider(config[CONF_SPEAKER])
        try:
            audio.final_validate_audio_schema(
                "voip_stack",
                audio_device=CONF_SPEAKER,
                bits_per_sample=_format_container_bits(rx_fmt),
                channels=rx_fmt[CONF_CHANNELS],
                sample_rate=rx_fmt[CONF_SAMPLE_RATE],
                audio_device_issue=True,
            )(config)
        except AssertionError:
            _LOGGER.warning(
                "voip_stack speaker format was not declared by the referenced "
                "speaker component, so ESPHome cannot check it at compile time. "
                "Continuing with the explicitly declared voip_stack.audio.rx format."
            )

    # Check if esp_audio_stack is also configured
    audio_stack_configs = fv.full_config.get().get("esp_audio_stack", [])

    if audio_stack_configs:
        # Warn about DC offset double-filtering
        if config.get(CONF_DC_OFFSET_REMOVAL, False):
            for audio_stack in (audio_stack_configs if isinstance(audio_stack_configs, list) else [audio_stack_configs]):
                if isinstance(audio_stack, dict) and audio_stack.get("correct_dc_offset", False):
                    raise cv.Invalid(
                        "Both voip_stack.dc_offset_removal and esp_audio_stack.correct_dc_offset are enabled. "
                        "Double DC-block filtering causes instability. "
                        "Use correct_dc_offset on esp_audio_stack only."
                    )

    if "wifi" in fv.full_config.get():
        wifi.enable_runtime_roaming_suppression()
    _consume_voip_sockets(config)
    if opus_tx or opus_rx:
        # Request the shared codec before ESPHome generates its audio component.
        audio.request_opus_support()
    if opus_tx and esp32.get_esp32_variant() == esp32.VARIANT_ESP32S3:
        # The S3 floating-point encoder can exhaust voip_tx and miss the packet deadline.
        opus = fv.full_config.get().get(CONF_AUDIO, {}).get(CONF_AUDIO_CODECS, {}).get(AUDIO_CODEC_OPUS, {})
        floating_point = opus.get("floating_point", esp32.user_sdkconfig_bool("CONFIG_OPUS_FLOATING_POINT"))
        if floating_point is None:
            esp32.add_idf_sdkconfig_option("CONFIG_OPUS_FLOATING_POINT", False)
        elif floating_point:
            _LOGGER.warning(
                "ESP32-S3 Opus transmission with floating_point enabled can overflow voip_tx "
                "and interrupt calls. Set audio.codecs.opus.floating_point to false."
            )
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


async def _add_core_settings(var, config):
    if config[CONF_CALLER_IMAGES]:
        cg.add_define("USE_ESPHOME_VOIP_CALLER_IMAGES")
    if tones := config.get(CONF_DISTINCTIVE_RINGTONES):
        cg.add_define("USE_ESPHOME_VOIP_DISTINCTIVE_RINGTONES")
        table = cg.static_const_array(cg.unique_global_id("voip_ringtones", SipRingtone), [
            cg.StructInitializer(SipRingtone, ("key", key), ("url", f"audio-file://{file_id}"))
            for key, file_id in tones.items()
        ])
        cg.add(var.set_distinctive_ringtones(table, len(tones)))

    if CONF_MICROPHONE in config and config[CONF_AUDIO][CONF_TX] is not None:
        cg.add_define("USE_ESPHOME_VOIP_STACK_MIC")
        mic = await cg.get_variable(config[CONF_MICROPHONE])
        cg.add(var.set_microphone(mic))

    if CONF_MICROPHONE_SOURCE in config and config[CONF_AUDIO][CONF_TX] is not None:
        cg.add_define("USE_ESPHOME_VOIP_STACK_MIC")
        mic_source = await microphone.microphone_source_to_code(config[CONF_MICROPHONE_SOURCE])
        cg.add(var.set_microphone_source(mic_source))

    if config.get(CONF_TX_USES_ESP_AUDIO_STACK, False):
        cg.add_define("USE_ESPHOME_VOIP_STACK_AUDIO_STACK_MIC")

    if CONF_SPEAKER in config and config[CONF_AUDIO][CONF_RX] is not None:
        cg.add_define("USE_ESPHOME_VOIP_STACK_SPEAKER")
        cg.add_define("USE_ESPHOME_VOIP_EARLY_MEDIA")
        if config[CONF_TONE_COUNTRY] != "OFF":
            cg.add_define("USE_ESPHOME_VOIP_TONES")
            cg.add(var.set_tone_country(getattr(ToneCountry, f"PLAN_{config[CONF_TONE_COUNTRY]}")))
        spk = await cg.get_variable(config[CONF_SPEAKER])
        cg.add(var.set_speaker(spk))
        if config.get("_master_volume_provider") is not None:
            cg.add_define("USE_ESPHOME_VOIP_STACK_MASTER_ALIAS")
            master = await cg.get_variable(config["_master_volume_provider"])
            cg.add(var.set_master_volume_control(master))
            if config.get("_master_volume_number") is not None:
                cg.add_define("USE_ESPHOME_VOIP_STACK_MASTER_NUMBER_ALIAS")
                master_number = await cg.get_variable(config["_master_volume_number"])
                cg.add(var.set_master_volume_number(master_number))
        if config.get("_speaker_output_feedback", False):
            provider = await cg.get_variable(config["_speaker_output_feedback"])
            cg.add(var.set_speaker_output_feedback(provider))

    if config[CONF_DC_OFFSET_REMOVAL] and config[CONF_AUDIO][CONF_TX] is not None:
        cg.add_define("USE_ESPHOME_VOIP_STACK_DC_OFFSET_REMOVAL")
        cg.add(var.set_dc_offset_removal(True))
    cg.add(var.set_task_stacks_in_psram(config[CONF_TASK_STACKS_IN_PSRAM]))
    cg.add(
        var.set_audio_task_stacks_in_psram(
            config[CONF_AUDIO_TASK_STACKS_IN_PSRAM]
        )
    )
    if config[CONF_TX_TASK_CORE] == 1:
        cg.add_define("USE_ESPHOME_VOIP_TX_CORE_1")
    cg.add(var.set_tx_task_stack_size(config[CONF_TX_TASK_STACK_SIZE]))
    cg.add(var.set_rx_task_stack_size(config[CONF_RX_TASK_STACK_SIZE]))
    cg.add(var.set_buffers_in_psram(config[CONF_BUFFERS_IN_PSRAM]))
    if config[CONF_SIGNALING_BUFFERS_IN_PSRAM]:
        cg.add_define("USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM")
    if CONF_VIDEO in config:
        video = config[CONF_VIDEO]
        cg.add_define("USE_ESPHOME_VOIP_STACK_VIDEO")
        codec = video[CONF_CODEC]
        if codec == VIDEO_CODEC_JPEG:
            cg.add_define("USE_ESPHOME_VOIP_STACK_VIDEO_JPEG")
            codec_enum = VideoCodec.JPEG
        else:
            cg.add_define("USE_ESPHOME_VOIP_STACK_VIDEO_H264")
            codec_enum = VideoCodec.H264
        cg.add(var.set_video_codec(codec_enum))
        # A high-resolution JPEG frame and an H.264 keyframe both arrive as
        # short RTP bursts. Espressif's P4 + ESP-Hosted throughput profile uses
        # the maximum 64-entry UDP mailbox; smaller mailboxes discard fragments
        # before the video worker can drain a complete access unit. Keep the
        # setting compile-time gated to firmware that actually enables video.
        esp32.add_idf_sdkconfig_option("CONFIG_LWIP_UDP_RECVMBOX_SIZE", 64)
        if CONF_SOURCE in video:
            source = await cg.get_variable(video[CONF_SOURCE])
            cg.add(var.set_video_source(source))
        if CONF_CAMERA_ID in video:
            cg.add_define("USE_ESPHOME_VOIP_STACK_VIDEO_CAMERA")
            video_camera = await cg.get_variable(video[CONF_CAMERA_ID])
            cg.add(
                var.set_video_camera(
                    video_camera,
                    video[CONF_WIDTH],
                    video[CONF_HEIGHT],
                    video[CONF_FRAMERATE],
                )
            )
        if CONF_SINK in video:
            sink = await cg.get_variable(video[CONF_SINK])
            if video[CONF_SINK].type.inherits_from(EncodedFrameRenderer):
                cg.add_define("USE_ESPHOME_VOIP_STACK_VIDEO_RENDERER")
                cg.add_global(cg.RawStatement('#include "esphome/components/voip_stack/video_renderer_adapter.h"'))
                sink = cg.new_Pvariable(video[CONF_RENDERER_SINK_ID], sink)
                if config[CONF_VIDEO_DEBUG] and str(video[CONF_RENDERER_SINK_ID].type) == str(P4RendererVideoSink):
                    cg.add_define("USE_P4_VIDEO_RENDERER_DEBUG")
            cg.add(var.set_video_sink(sink))
        cg.add(var.set_video_rtp_port(video[CONF_RTP_PORT]))
        cg.add(var.set_video_offer_payload_type(video[CONF_OFFER_PAYLOAD_TYPE]))
        cg.add(var.set_video_max_rtp_payload(video[CONF_MAX_RTP_PAYLOAD]))
        if "esp32_hosted" in (CORE.config or {}):
            # ESP-Hosted routes audio and video through one bounded blocking
            # SDIO queue. Let each successfully queued audio RTP packet release
            # one video packet so camera bursts cannot starve realtime audio.
            # Native-WiFi video builds do not carry this scheduler or semaphore.
            cg.add_define(
                "USE_ESPHOME_VOIP_STACK_VIDEO_HOSTED_AUDIO_PACING"
            )
        if config[CONF_VIDEO_DEBUG]:
            cg.add_define("USE_ESPHOME_VOIP_STACK_VIDEO_DEBUG")
            if "esp32_hosted" in (CORE.config or {}):
                # Reuse the same explicit debug gate for Espressif's own SDIO
                # counters. Production video builds incur no reporting task or
                # periodic wakeup when video_debug is disabled.
                esp32.add_idf_sdkconfig_option(
                    "CONFIG_ESP_HOSTED_PKT_STATS", True
                )
                esp32.add_idf_sdkconfig_option(
                    "CONFIG_ESP_HOSTED_PKT_STATS_INTERVAL_SEC", 5
                )
    cg.add(var.set_extension(config[CONF_EXTENSION]))
    if config[CONF_PAGING_AUTO_ANSWER_PEERS]:
        cg.add_define("USE_ESPHOME_VOIP_PAGING")
        cg.add(var.set_paging_auto_answer_peers([str(ip) for ip in config[CONF_PAGING_AUTO_ANSWER_PEERS]]))
    cg.add(var.set_initial_contact(config[CONF_INITIAL_CONTACT]))
    cg.add(var.set_audio_debug(config[CONF_AUDIO_DEBUG]))
    if config[CONF_AUDIO_DEBUG]:
        cg.add_define("USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG")
    audio_cfg = config[CONF_AUDIO]
    for key, setter in (
        (CONF_TX, var.set_tx_audio_format),
        (CONF_RX, var.set_rx_audio_format),
    ):
        fmt = audio_cfg[key]
        if fmt is None:
            continue
        cg.add(
            setter(
                fmt[CONF_SAMPLE_RATE],
                PCM_FORMAT_IDS[fmt[CONF_PCM_FORMAT]],
                fmt[CONF_CHANNELS],
                fmt[CONF_FRAME_MS],
                AUDIO_CODEC_IDS[fmt[CONF_AUDIO_CODEC]],
            )
        )
    for direction, key, setter in (
        (CONF_TX, CONF_TX_FORMATS, var.add_supported_tx_audio_format),
        (CONF_RX, CONF_RX_FORMATS, var.add_supported_rx_audio_format),
    ):
        for fmt in audio_cfg[key] if audio_cfg[direction] is not None else ():
            cg.add(
                setter(
                    fmt[CONF_SAMPLE_RATE],
                    PCM_FORMAT_IDS[fmt[CONF_PCM_FORMAT]],
                    fmt[CONF_CHANNELS],
                    fmt[CONF_FRAME_MS],
                    AUDIO_CODEC_IDS[fmt[CONF_AUDIO_CODEC]],
                )
            )
    enabled_codecs = {
        fmt[CONF_AUDIO_CODEC]
        for key, extra in ((CONF_TX, CONF_TX_FORMATS), (CONF_RX, CONF_RX_FORMATS))
        if audio_cfg[key] is not None
        for fmt in (audio_cfg[key], *audio_cfg[extra])
    }
    if audio_cfg[CONF_TX] is not None:
        native = audio_cfg[CONF_TX]
        if any(fmt[CONF_SAMPLE_RATE] != native[CONF_SAMPLE_RATE] or fmt[CONF_PCM_FORMAT] != native[CONF_PCM_FORMAT]
               for fmt in audio_cfg[CONF_TX_FORMATS]):
            cg.add_define("USE_ESPHOME_VOIP_PCM_TX_CONVERSION")
    for codec in enabled_codecs:
        cg.add_define("USE_ESPHOME_VOIP_STACK_" + codec.upper())
    if AUDIO_CODEC_G722 in enabled_codecs:
        # ESPHome resolves engineering_sample from the board before codegen.
        # esp_audio_codec 2.6+ requires revision 3 or newer on P4.
        variant = esp32.get_esp32_variant()
        early_p4 = variant == esp32.VARIANT_ESP32P4 and CORE.config["esp32"]["engineering_sample"]
        version = "2.5.0" if early_p4 else "2.7.0"
        esp32.add_idf_component(name="espressif/esp_audio_codec", ref=version)
    cg.add_define("USE_ESPHOME_VOIP_SIP_TRANSPORT")
    cg.add_define("USE_ESPHOME_VOIP_DTMF")


def _add_transport_settings(var, config):
    # SIP signaling transport: UDP or TCP. Audio remains RTP/UDP.
    if config[CONF_TRANSPORT] == TRANSPORT_UDP:
        cg.add(var.set_protocol(TransportType.UDP))
    else:
        cg.add(var.set_protocol(TransportType.TCP))
    cg.add(var.set_udp_max_payload(config[CONF_UDP_MAX_PAYLOAD]))
    cg.add(var.set_sip_port(config[CONF_SIP_PORT]))
    cg.add(var.set_rtp_port(config[CONF_RTP_PORT]))


def _add_static_contacts(var, config):
    contacts = config.get(CONF_STATIC_CONTACTS, [])
    default_transport = config.get(CONF_TRANSPORT, TRANSPORT_UDP)
    for contact in contacts:
        if any(key in contact for key in ("contact_id", "kind", "account_id", "auto_blf")):
            cg.add_define("USE_ESPHOME_VOIP_CONTACT_METADATA")
            kind = contact.get("kind", "unknown")
            enum = voip_stack_ns.enum("ContactKind", is_class=True)
            values = {"esphome": "ESP", "sip_account": "SIP_ACCOUNT", "browser": "BROWSER", "contact": "CONTACT", "automation": "AUTOMATION", "group": "GROUP", "service": "SERVICE", "media_player": "MEDIA_PLAYER", "unknown": "UNKNOWN"}
            cg.add(var.add_contact(_static_contact_entry(contact, default_transport),
                contact.get("contact_id", ""), getattr(enum, values[kind]), contact.get("account_id", ""),
                contact.get("auto_blf", kind in ("esphome", "sip_account", "browser"))))
        else:
            cg.add(var.add_contact(_static_contact_entry(contact, default_transport)))


async def _add_device_and_audio_settings(var, config):
    # pre_setup has applied ESPHome's optional per-device MAC suffix to these names.
    from esphome.core import CORE
    cg.add(var.set_device_name((cg.App.get_friendly_name() if CORE.friendly_name else cg.App.get_name()).str()))
    cg.add(var.set_device_route_id(cg.App.get_name().str()))

    # Ringing timeout (auto-decline if not answered)
    if CONF_RINGING_TIMEOUT in config:
        cg.add(var.set_ringing_timeout(config[CONF_RINGING_TIMEOUT]))

    # Outgoing attempt, including remote ringing. The C++ setters preserve
    # explicit 0 and resolve the ringing fallback only when calling is omitted.
    if CONF_CALLING_TIMEOUT in config:
        cg.add(var.set_calling_timeout(config[CONF_CALLING_TIMEOUT]))

async def _build_voip_automations(var, config):
    # on_ringing automation
    if CONF_ON_RINGING in config:
        await automation.build_automation(
            var.get_ringing_trigger(), [(cg.std_string, "peer")], config[CONF_ON_RINGING]
        )

    # on_in_call automation
    if CONF_ON_IN_CALL in config:
        await automation.build_automation(
            var.get_in_call_trigger(), [(cg.std_string, "peer")], config[CONF_ON_IN_CALL]
        )

    # on_idle automation
    if CONF_ON_DTMF in config:
        cg.add_define("USE_ESPHOME_VOIP_DTMF_EVENTS")
        await automation.build_automation(var.get_dtmf_trigger(), [(cg.std_string, "digit")], config[CONF_ON_DTMF])
    if CONF_ON_IDLE in config:
        await automation.build_automation(
            var.get_idle_trigger(), [], config[CONF_ON_IDLE]
        )

    if CONF_ON_VIDEO_START in config:
        await automation.build_automation(
            var.get_video_start_trigger(), [], config[CONF_ON_VIDEO_START]
        )

    if CONF_ON_VIDEO_END in config:
        await automation.build_automation(
            var.get_video_end_trigger(), [], config[CONF_ON_VIDEO_END]
        )

    # FSM triggers.
    if CONF_ON_CALLING in config:
        await automation.build_automation(
            var.get_calling_trigger(), [(cg.std_string, "peer")], config[CONF_ON_CALLING]
        )

    if CONF_ON_CALL_PROGRESS in config:
        cg.add_define("USE_ESPHOME_VOIP_PROGRESS_EVENTS")
        await automation.build_automation(
            var.get_call_progress_trigger(), [(cg.int_, "code")], config[CONF_ON_CALL_PROGRESS]
        )
    if CONF_ON_DEST_RINGING in config:
        await automation.build_automation(
            var.get_dest_ringing_trigger(), [(cg.std_string, "peer")], config[CONF_ON_DEST_RINGING]
        )

    trigger_args = [
        (cg.std_string, "call_id"),
        (cg.std_string, "caller"),
        (cg.std_string, "callee"),
        (cg.std_string, "uri"),
    ]
    if CONF_ON_INCOMING_CALL in config:
        await automation.build_automation(
            var.get_incoming_call_trigger(), trigger_args, config[CONF_ON_INCOMING_CALL]
        )

    if CONF_ON_OUTGOING_CALL in config:
        await automation.build_automation(
            var.get_outgoing_call_trigger(), trigger_args, config[CONF_ON_OUTGOING_CALL]
        )

    if CONF_ON_BRIDGE_REQUEST in config:
        await automation.build_automation(
            var.get_bridge_request_trigger(), trigger_args, config[CONF_ON_BRIDGE_REQUEST]
        )

    if CONF_ON_HANGUP in config:
        await automation.build_automation(
            var.get_hangup_trigger(), [(cg.std_string, "peer"), (cg.std_string, "reason")], config[CONF_ON_HANGUP]
        )

    if CONF_ON_CALL_FAILED in config:
        await automation.build_automation(
            var.get_call_failed_trigger(), [(cg.std_string, "peer"), (cg.std_string, "reason")], config[CONF_ON_CALL_FAILED]
        )

    if CONF_ON_DESTINATION_CHANGED in config:
        await automation.build_automation(
            var.get_destination_changed_trigger(), [(cg.std_string, "destination")], config[CONF_ON_DESTINATION_CHANGED]
        )

    if CONF_ON_PEER_CHANGED in config:
        cg.add_define("USE_ESPHOME_VOIP_PEER_EVENTS")
        await automation.build_automation(
            var.get_peer_changed_trigger(), [(cg.std_string, "peer")], config[CONF_ON_PEER_CHANGED]
        )

    if CONF_ON_PHONEBOOK_UPDATE in config:
        await automation.build_automation(
            var.get_phonebook_update_trigger(), [(cg.std_string, "destination")], config[CONF_ON_PHONEBOOK_UPDATE]
        )


async def to_code(config):
    if CONF_TX_NOISE_SUPPRESSION in config:
        from esphome.components.esp_audio_stack.esp_sr import add_tx_nsnet

        add_tx_nsnet(config[CONF_TX_NOISE_SUPPRESSION])
    if CORE.target_framework == "esp-idf":
        # SIP/UDP SDP offers can exceed the link MTU before reaching our parser.
        esp32.add_idf_sdkconfig_option("CONFIG_LWIP_IP4_REASSEMBLY", True)
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    await _add_core_settings(var, config)
    _add_transport_settings(var, config)
    await _add_device_and_audio_settings(var, config)
    _add_static_contacts(var, config)
    await _build_voip_automations(var, config)
    await ha_integration.to_code(var, config)
    await registration.to_code(var, config)
    await blf.to_code(var, config)


# === Action registrations ===
# Simple action schema that just references the voip_stack component
PHONE_ACTION_SCHEMA = automation.maybe_simple_id(
    {
        cv.GenerateID(): cv.use_id(VoipStack),
    }
)


async def _new_parented_action(config, action_id, template_arg):
    var = cg.new_Pvariable(action_id, template_arg)
    parent = await cg.get_variable(config[CONF_ID])
    cg.add(var.set_parent(parent))
    return var


def _register_simple_action(name, action_class):
    """Register a parameter-less Parented<VoipStack> action.

    The codegen all the simple actions need is identical:
        var = new_Pvariable; parent = use_id(voip_stack); var.set_parent(parent)
    Bundle it in one helper so adding a new simple action is one line below
    instead of an eight-line decorator + coroutine block.
    """
    @automation.register_action(name, action_class, PHONE_ACTION_SCHEMA, synchronous=True)
    async def _to_code(config, action_id, template_arg, args):
        return await _new_parented_action(config, action_id, template_arg)
    return _to_code


_register_simple_action("voip_stack.next_contact", NextContactAction)
_register_simple_action("voip_stack.prev_contact", PrevContactAction)
_register_simple_action("voip_stack.start", StartAction)
_register_simple_action("voip_stack.stop", StopAction)
_register_simple_action("voip_stack.dump_diagnostics", DumpDiagnosticsAction)
_register_simple_action("voip_stack.answer_call", AnswerCallAction)


@automation.register_action(
    "voip_stack.set_contacts", StartAction,
    cv.invalid("voip_stack.set_contacts CSV batches are retired. Use static_contacts in YAML, "
               "voip_stack.add_contact for local runtime contacts, or ldap_directory for synchronized directories."),
    synchronous=True,
)
async def retired_set_contacts_action_to_code(config, action_id, template_arg, args):
    raise cv.Invalid("voip_stack.set_contacts is retired")


@automation.register_action(
    "voip_stack.decline_call",
    DeclineCallAction,
    automation.maybe_simple_id(
        {
            cv.GenerateID(): cv.use_id(VoipStack),
            cv.Optional(CONF_REASON): cv.templatable(cv.string),
        }
    ),
    synchronous=True,
)
async def decline_call_action_to_code(config, action_id, template_arg, args):
    var = await _new_parented_action(config, action_id, template_arg)
    if CONF_REASON in config:
        templ = await cg.templatable(config[CONF_REASON], args, cg.std_string)
        cg.add(var.set_reason(templ))
    return var


_register_simple_action("voip_stack.call_toggle", CallToggleAction)
_register_simple_action("voip_stack.publish_entity_states", PublishEntityStatesAction)


@automation.register_action(
    "voip_stack.send_dtmf", SendDtmfAction,
    cv.Schema({
        cv.GenerateID(): cv.use_id(VoipStack),
        cv.Required("digit"): cv.templatable(cv.one_of(*"0123456789*#ABCDabcd", lower=False)),
        cv.Optional("duration_ms", default=160): cv.templatable(cv.int_range(min=40, max=8000)),
    }), synchronous=True,
)
async def send_dtmf_action_to_code(config, action_id, template_arg, args):
    var = await _new_parented_action(config, action_id, template_arg)
    cg.add(var.set_digit(await cg.templatable(config["digit"], args, cg.std_string)))
    cg.add(var.set_duration_ms(await cg.templatable(config["duration_ms"], args, cg.uint16)))
    return var

# === Parameterized actions ===

CONF_VOLUME = "volume"
CONF_GAIN_DB = "gain_db"
CONF_ENABLED = "enabled"
CONF_TARGET = "target"


def _register_templated_action(name, action_class, key, validator, cpp_type, setter):
    @automation.register_action(
        name,
        action_class,
        cv.Schema(
            {
                cv.GenerateID(): cv.use_id(VoipStack),
                cv.Required(key): cv.templatable(validator),
            }
        ),
        synchronous=True,
    )
    async def _to_code(config, action_id, template_arg, args):
        var = await _new_parented_action(config, action_id, template_arg)
        templ = await cg.templatable(config[key], args, cpp_type)
        cg.add(setter(var, templ))
        return var
    return _to_code


_register_templated_action(
    "voip_stack.set_volume",
    SetVolumeAction,
    CONF_VOLUME,
    cv.float_range(min=0.0, max=1.0),
    float,
    lambda var, value: var.set_volume(value),
)
_register_templated_action(
    "voip_stack.set_mic_gain_db",
    SetMicGainDbAction,
    CONF_GAIN_DB,
    cv.float_range(min=-20.0, max=20.0),
    float,
    lambda var, value: var.set_gain_db(value),
)


@automation.register_action(
    "voip_stack.set_video_send",
    SetVideoSendAction,
    cv.Schema(
        {
            cv.GenerateID(): cv.use_id(VoipStack),
            cv.Required(CONF_ENABLED): cv.templatable(cv.boolean),
        }
    ),
    synchronous=True,
)
async def set_video_send_action_to_code(config, action_id, template_arg, args):
    voip_config = (CORE.config or {}).get("voip_stack")
    if not isinstance(voip_config, dict) or CONF_VIDEO not in voip_config:
        raise cv.Invalid(
            "voip_stack.set_video_send requires voip_stack.video."
        )
    var = await _new_parented_action(config, action_id, template_arg)
    templ = await cg.templatable(config[CONF_ENABLED], args, cg.bool_)
    cg.add(var.set_enabled(templ))
    return var
_register_templated_action(
    "voip_stack.set_contact",
    SetContactAction,
    CONF_CONTACT,
    cv.string,
    cg.std_string,
    lambda var, value: var.set_contact(value),
)
_register_templated_action(
    "voip_stack.call",
    CallAction,
    CONF_TARGET,
    cv.string,
    cg.std_string,
    lambda var, value: var.set_target(value),
)


@automation.register_action(
    "voip_stack.set_remote_endpoint",
    SetRemoteEndpointAction,
    cv.Schema(
        {
            cv.GenerateID(): cv.use_id(VoipStack),
            cv.Required(CONF_IP): cv.templatable(cv.string),
            cv.Optional(CONF_PORT, default=5060): cv.templatable(cv.port),
            cv.Optional(CONF_RTP_PORT_ACTION, default=0): cv.templatable(cv.int_range(min=0, max=65535)),
        }
    ),
    synchronous=True,
)
async def set_remote_endpoint_action_to_code(config, action_id, template_arg, args):
    var = await _new_parented_action(config, action_id, template_arg)
    templ_ip = await cg.templatable(config[CONF_IP], args, cg.std_string)
    cg.add(var.set_ip(templ_ip))
    templ_port = await cg.templatable(config[CONF_PORT], args, cg.uint16)
    cg.add(var.set_port(templ_port))
    templ_rtp_port = await cg.templatable(config[CONF_RTP_PORT_ACTION], args, cg.uint16)
    cg.add(var.set_rtp_port(templ_rtp_port))
    return var


CONF_CALLER = "caller"


ADD_CONTACT_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.use_id(VoipStack),
        cv.Optional(CONF_ENTRY): cv.templatable(cv.string),
        cv.Optional(CONF_NAME): cv.templatable(cv.string),
        cv.Optional(CONF_IP): cv.templatable(cv.string),
        cv.Optional(CONF_PORT, default=5060): cv.templatable(cv.port),
        cv.Optional(CONF_RTP_PORT_ACTION, default=40000): cv.templatable(cv.port),
        cv.Optional(CONF_TRANSPORT): cv.templatable(cv.one_of(TRANSPORT_UDP, TRANSPORT_TCP, lower=True)),
    }
)


def _validate_add_contact_action(config):
    if CONF_ENTRY in config:
        return config
    if CONF_NAME not in config:
        raise cv.Invalid("voip_stack.add_contact requires either entry or name")
    return config


async def _add_contact_action_to_code(config, action_id, template_arg, args):
    var = await _new_parented_action(config, action_id, template_arg)
    if CONF_ENTRY in config:
        templ = await cg.templatable(config[CONF_ENTRY], args, cg.std_string)
        cg.add(var.set_entry(templ))
        return var
    templ_name = await cg.templatable(config[CONF_NAME], args, cg.std_string)
    cg.add(var.set_name(templ_name))
    if CONF_IP in config:
        templ_ip = await cg.templatable(config[CONF_IP], args, cg.std_string)
        cg.add(var.set_ip(templ_ip))
    templ_port = await cg.templatable(config[CONF_PORT], args, cg.uint16)
    cg.add(var.set_port(templ_port))
    templ_rtp_port = await cg.templatable(config[CONF_RTP_PORT_ACTION], args, cg.uint16)
    cg.add(var.set_rtp_port(templ_rtp_port))
    if CONF_TRANSPORT in config:
        templ_transport = await cg.templatable(config[CONF_TRANSPORT], args, cg.std_string)
        cg.add(var.set_sip_transport(templ_transport))
    return var


automation.register_action(
    "voip_stack.add_contact",
    AddContactAction,
    cv.All(ADD_CONTACT_SCHEMA, _validate_add_contact_action),
    synchronous=True,
)(_add_contact_action_to_code)

_register_templated_action(
    "voip_stack.remove_contact",
    RemoveContactAction,
    CONF_ENTRY,
    cv.string,
    cg.std_string,
    lambda var, value: var.set_entry(value),
)
_register_templated_action(
    "voip_stack.set_ha_peer_name",
    SetHaPeerNameAction,
    CONF_NAME,
    cv.string,
    cg.std_string,
    lambda var, value: var.set_name(value),
)


_register_simple_action("voip_stack.flush_contacts", FlushContactsAction)

# === Condition registrations ===
# Simple condition schema that just references the voip_stack component
PHONE_CONDITION_SCHEMA = automation.maybe_simple_id(
    {
        cv.GenerateID(): cv.use_id(VoipStack),
    }
)


def _register_simple_condition(name, condition_class):
    """Register a parameter-less Parented<VoipStack> condition."""
    @automation.register_condition(name, condition_class, PHONE_CONDITION_SCHEMA)
    async def _to_code(config, condition_id, template_arg, args):
        var = cg.new_Pvariable(condition_id, template_arg)
        parent = await cg.get_variable(config[CONF_ID])
        cg.add(var.set_parent(parent))
        return var
    return _to_code


_register_simple_condition("voip_stack.is_active", VoipIsActiveCondition)
_register_simple_condition("voip_stack.is_idle", VoipIsIdleCondition)
_register_simple_condition("voip_stack.is_ringing", VoipIsRingingCondition)
_register_simple_condition("voip_stack.is_in_call", VoipIsInCallCondition)
_register_simple_condition("voip_stack.is_calling", VoipIsCallingCondition)
_register_simple_condition("voip_stack.is_remote_ringing", VoipIsRemoteRingingCondition)
_register_simple_condition("voip_stack.is_incoming", VoipIsIncomingCondition)


CONF_DESTINATION = "destination"

@automation.register_condition(
    "voip_stack.destination_is",
    VoipDestinationIsCondition,
    automation.maybe_simple_id(
        {
            cv.GenerateID(): cv.use_id(VoipStack),
            cv.Required(CONF_DESTINATION): cv.templatable(cv.string),
        }
    ),
)
async def voip_destination_is_to_code(config, condition_id, template_arg, args):
    var = cg.new_Pvariable(condition_id, template_arg)
    parent = await cg.get_variable(config[CONF_ID])
    cg.add(var.set_parent(parent))
    templ = await cg.templatable(config[CONF_DESTINATION], args, cg.std_string)
    cg.add(var.set_destination(templ))
    return var


_register_simple_condition("voip_stack.is_ha_destination", VoipIsHaDestinationCondition)
_register_simple_condition("voip_stack.can_send_dtmf", VoipCanSendDtmfCondition)


registration.register_automations(VoipStack)
registration.register_mwi_condition(VoipStack)

blf.register_automations(VoipStack)
