"""gameday: reads the planes near home, draws them on the panel and serves the
settings page. Grown from Apollo Automation's Pulse scoreboard firmware."""

import re
from pathlib import Path
from urllib.parse import urlsplit, urlunsplit

from esphome import automation
import esphome.codegen as cg
from esphome.components import http_request, runtime_image, time, web_server_base
from esphome.components.http_request.update import HttpRequestUpdate
from esphome.components.lvgl.defines import add_lv_use
from esphome.components.panel_layout import PanelLayout
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_TIME_ID, CONF_TRIGGER_ID, __version__ as ESPHOME_VERSION

DEPENDENCIES = ["network", "http_request", "lvgl", "time"]
AUTO_LOAD = ["json", "runtime_image", "web_server_base"]
CODEOWNERS = ["@ApolloAutomation"]

CONF_HTTP_REQUEST_ID = "http_request_id"
CONF_PANEL_LAYOUT_ID = "panel_layout_id"
CONF_ON_UPDATE = "on_update"
CONF_ON_ACTION = "on_action"
# "Follow beta" on the device page (release builds): points the update entity
# at the beta manifest instead of the release one.
CONF_BETA_CHANNEL = "beta_channel"
CONF_UPDATE_ID = "update_id"
CONF_STABLE = "stable"
CONF_BETA = "beta"
# The update feed's second host (update_mirror.h): a failed manifest read on
# `source` is tried again at the same path on `host`.
CONF_UPDATE_MIRROR = "update_mirror"
CONF_SOURCE = "source"
CONF_HOST = "host"

gameday_ns = cg.esphome_ns.namespace("gameday")
GamedayComponent = gameday_ns.class_("GamedayComponent", cg.Component)
UpdateFields = gameday_ns.struct("UpdateFields")
UpdateFieldsConstRef = UpdateFields.operator("const").operator("ref")
UpdateTrigger = gameday_ns.class_(
    "UpdateTrigger", automation.Trigger.template(UpdateFieldsConstRef)
)
ActionTrigger = gameday_ns.class_(
    "ActionTrigger", automation.Trigger.template(cg.std_string)
)

COMPONENT_DIR = Path(__file__).resolve().parent

_TZ_RE = re.compile(r'\{"([^"]+)",\s*"([^"]+)",\s*"([^"]+)"\}')


def timezone_options():
    text = (COMPONENT_DIR / "timezones.h").read_text(encoding="utf-8")
    text = "\n".join(ln for ln in text.splitlines() if not ln.lstrip().startswith("//"))
    opts = [name for name, _posix, _iana in _TZ_RE.findall(text)]
    if not opts:
        raise cv.Invalid("timezones.h has no entries")
    return opts


def _parsed_timezone_count():
    text = (COMPONENT_DIR / "timezones_parsed.h").read_text(encoding="utf-8")
    return len(re.findall(r"^\s*\{-?\d+, -?\d+, \{", text, re.M))


def _esphome_at_least(year, month):
    m = re.match(r"(\d+)\.(\d+)", ESPHOME_VERSION)
    return bool(m) and (int(m.group(1)), int(m.group(2))) >= (year, month)


def _mirror_matches(config):
    if (
        CONF_UPDATE_MIRROR in config
        and CONF_BETA_CHANNEL in config
        and config[CONF_BETA_CHANNEL][CONF_STABLE] != config[CONF_UPDATE_MIRROR][CONF_SOURCE]
    ):
        raise cv.Invalid("update_mirror source must be beta_channel's stable manifest")
    return config


def on_mirror(url, host):
    """`url`'s path (and query) on the mirror `host`."""
    src = urlsplit(url)
    dst = urlsplit(host)
    return urlunsplit((dst.scheme, dst.netloc, dst.path.rstrip("/") + src.path, src.query, ""))


CONFIG_SCHEMA = cv.All(cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(GamedayComponent),
        cv.GenerateID(CONF_HTTP_REQUEST_ID): cv.use_id(
            http_request.HttpRequestComponent
        ),
        cv.GenerateID(CONF_TIME_ID): cv.use_id(time.RealTimeClock),
        cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(
            web_server_base.WebServerBase
        ),
        cv.Optional(CONF_PANEL_LAYOUT_ID): cv.use_id(PanelLayout),
        cv.Optional(CONF_BETA_CHANNEL): cv.Schema(
            {
                cv.Required(CONF_UPDATE_ID): cv.use_id(HttpRequestUpdate),
                cv.Required(CONF_STABLE): cv.url,
                cv.Required(CONF_BETA): cv.url,
            }
        ),
        cv.Optional(CONF_UPDATE_MIRROR): cv.Schema(
            {
                cv.Required(CONF_UPDATE_ID): cv.use_id(HttpRequestUpdate),
                cv.Required(CONF_SOURCE): cv.url,
                cv.Required(CONF_HOST): cv.url,
            }
        ),
        cv.Optional(CONF_ON_UPDATE): automation.validate_automation(
            {cv.GenerateID(CONF_TRIGGER_ID): cv.declare_id(UpdateTrigger)}
        ),
        cv.Optional(CONF_ON_ACTION): automation.validate_automation(
            {cv.GenerateID(CONF_TRIGGER_ID): cv.declare_id(ActionTrigger)}
        ),
    }
).extend(cv.COMPONENT_SCHEMA), _mirror_matches)


def _final_validate(config):
    # The C++ makes its own canvases (board_view.cpp, boot_card.cpp), so no
    # canvas widget in the YAML turns LVGL's on.
    add_lv_use("canvas", "image", "label")
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    if _parsed_timezone_count() != len(timezone_options()):
        raise cv.Invalid(
            "timezones_parsed.h is out of date; run scripts/build_timezones.py"
        )
    if _esphome_at_least(2026, 9):
        # 2026.9 removed RealTimeClock::set_timezone and the on-device POSIX
        # parser; the clock takes a pre-parsed struct instead.
        cg.add_define("GAMEDAY_TZ_PARSED")
    if CONF_BETA_CHANNEL in config:
        conf = config[CONF_BETA_CHANNEL]
        cg.add_define("GAMEDAY_BETA_CHANNEL")
        cg.add(
            var.set_beta_channel(
                await cg.get_variable(conf[CONF_UPDATE_ID]),
                conf[CONF_STABLE],
                conf[CONF_BETA],
            )
        )
    if CONF_UPDATE_MIRROR in config:
        conf = config[CONF_UPDATE_MIRROR]
        cg.add_define("GAMEDAY_UPDATE_MIRROR")
        beta = config.get(CONF_BETA_CHANNEL, {}).get(CONF_BETA)
        cg.add(
            var.set_update_mirror(
                await cg.get_variable(conf[CONF_UPDATE_ID]),
                conf[CONF_SOURCE],
                on_mirror(conf[CONF_SOURCE], conf[CONF_HOST]),
                on_mirror(beta, conf[CONF_HOST]) if beta else cg.nullptr,
            )
        )
    runtime_image.enable_format("PNG")  # brings in pngle, which logo_cache.cpp drives
    cg.add(var.set_http(await cg.get_variable(config[CONF_HTTP_REQUEST_ID])))
    cg.add(var.set_time(await cg.get_variable(config[CONF_TIME_ID])))
    cg.add(
        var.set_web_server_base(
            await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
        )
    )
    if CONF_PANEL_LAYOUT_ID in config:
        cg.add(
            var.set_panel_layout(await cg.get_variable(config[CONF_PANEL_LAYOUT_ID]))
        )
    for conf in config.get(CONF_ON_UPDATE, []):
        trigger = cg.new_Pvariable(conf[CONF_TRIGGER_ID], var)
        await automation.build_automation(
            trigger, [(UpdateFieldsConstRef, "x")], conf
        )
    for conf in config.get(CONF_ON_ACTION, []):
        trigger = cg.new_Pvariable(conf[CONF_TRIGGER_ID], var)
        await automation.build_automation(trigger, [(cg.std_string, "x")], conf)
