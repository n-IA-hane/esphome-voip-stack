"""Real ESPHome schema/codegen for standalone and shared-account LDAP."""

from pathlib import Path
import subprocess
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]


def configure(tmp_path, ldap, *, account=False, generate=False, api=False):
    text = (ROOT / "tests/minimal_no_text.yaml").read_text()
    text = text.replace("../esphome/components", str(ROOT / "esphome/components"))
    text = text.replace("components: [voip_stack]", "components: [voip_stack, ldap_directory, phone_client]")
    text = text.replace("voip_stack:\n", "voip_stack:\n  ha_integration: false\n" + ("  registration: {}\n" if account else ""))
    text += "\nldap_directory:\n  id: directory\n  voip_stack_id: phone\n" + ldap
    if api:
        text += "\napi:\n  custom_services: true\n"
    path = tmp_path / "device.yaml"
    path.write_text(text)
    command = [sys.executable, "-m", "esphome", "compile" if generate else "config", str(path)]
    if generate:
        command.append("--only-generate")
    return subprocess.run(command, capture_output=True, text=True, timeout=120)


EXTERNAL = """  host: directory.example.test
  username: uid=reader,dc=voip
  password: fixture-password
  base_dn: ou=phonebook,dc=voip
"""


@pytest.mark.parametrize("account", [False, True])
def test_ldap_codegen_real_external_and_shared_account_without_runtime(tmp_path, account):
    result = configure(tmp_path, "  account_id: ha\n  base_dn: ou=phonebook,dc=voip\n  api_actions: true\n" if account else EXTERNAL,
                       account=account, generate=True, api=account)
    assert result.returncode == 0, result.stdout[-2000:] + result.stderr[-5000:]
    generated = next(tmp_path.rglob("main.cpp")).read_text()
    defines = next(tmp_path.rglob("defines.h")).read_text()
    assert "ldap_directory::LdapDirectory" in generated
    assert "USE_ESPHOME_VOIP_DIRECTORY" in defines
    assert "USE_LDAP_DIRECTORY_QUICK_DIAL" not in defines
    assert ("USE_ESPHOME_VOIP_REGISTRATION" in defines) is account
    assert ("USE_LDAP_DIRECTORY_API" in defines) is account
    assert "runtime_controller" not in generated
    assert next(tmp_path.rglob("net_stream.cpp")).is_file()
    assert next(tmp_path.rglob("worker.cpp")).is_file()


@pytest.mark.parametrize("enabled", [None, False, True], ids=["default", "explicit-off", "on"])
def test_contact_photos_option_adds_define_only_when_enabled(tmp_path, enabled):
    option = "" if enabled is None else f"  contact_photos: {str(enabled).lower()}\n"
    result = configure(tmp_path, EXTERNAL + option, generate=True)
    assert result.returncode == 0, result.stdout[-2000:] + result.stderr[-5000:]
    defines = next(tmp_path.rglob("defines.h")).read_text()
    assert ("USE_ESPHOME_VOIP_CONTACT_PHOTO" in defines) is bool(enabled)
    assert "USE_ESPHOME_VOIP_CONTACT_METADATA" in defines
    assert "USE_VOIP_HA_AUTO_REGISTER" not in defines and "USE_LDAP_DIRECTORY_API" not in defines


@pytest.mark.parametrize("suffix,message", [
    ("  account_id: ha\n", "Choose account_id"),
    ("  max_entries: 65\n", "at most 64"),
    ("  filter: '(cn=broken\\xz)'\n", "two hexadecimal"),
    ("  filter: '(cn:dn:=Alice)'\n", "extensible-match"),
    ("  task_core: 2\n", "at most 1"),
    ("  api_actions: true\n", "custom_services"),
])
def test_ldap_editor_rejects_incompatible_or_unbounded_configuration(tmp_path, suffix, message):
    result = configure(tmp_path, EXTERNAL + suffix)
    assert result.returncode != 0
    assert message.lower() in (result.stdout + result.stderr).lower()


def test_shared_account_requires_the_actual_registration_owner(tmp_path):
    result = configure(tmp_path, "  account_id: ha\n")
    assert result.returncode != 0
    assert "LDAP account_id requires" in result.stdout + result.stderr


@pytest.mark.parametrize(("enabled", "browse"), [(False, False), (True, False), (True, True)])
def test_managed_directory_uses_real_managed_registration_and_optional_tls(tmp_path, enabled, browse):
    from test_sip_registration_config import ACCOUNT
    text = (ROOT / "tests/minimal_no_text.yaml").read_text()
    text = text.replace("../esphome/components", str(ROOT / "esphome/components"))
    text = text.replace("components: [voip_stack]", "components: [voip_stack, ldap_directory, phone_client]")
    text = text.replace("voip_stack:\n", "voip_stack:\n  ha_integration:\n    auto_register: " + str(enabled).lower() + "\n" + ACCOUNT)
    text += """
api:
  custom_services: true
ldap_directory:
  id: directory
  voip_stack_id: phone
  managed_by_ha: true
  tls_support: true
"""
    if browse:
        text += "  browse: auto\n  on_browse_change:\n    - lambda: return;\n"
    path = tmp_path / "managed.yaml"
    path.write_text(text)
    result = subprocess.run([sys.executable, "-m", "esphome", "compile", str(path), "--only-generate"],
                            capture_output=True, text=True, timeout=120)
    if not enabled:
        assert result.returncode != 0
        assert "managed_by_ha requires" in result.stdout + result.stderr
        return
    assert result.returncode == 0, result.stdout + result.stderr
    main = next(tmp_path.rglob("main.cpp")).read_text()
    defines = next(tmp_path.rglob("defines.h")).read_text()
    for flag in ["USE_VOIP_HA_AUTO_REGISTER", "USE_ESPHOME_VOIP_REGISTRATION", "USE_ESPHOME_VOIP_DIRECTORY",
                 "USE_ESPHOME_VOIP_CONTACT_METADATA", "USE_LDAP_DIRECTORY_API", "USE_PHONE_CLIENT_TLS",
                 "USE_LDAP_DIRECTORY_QUICK_DIAL"]:
        assert flag in defines
    assert ("USE_LDAP_DIRECTORY_BROWSE" in defines) is browse
    assert ("get_browse_change_trigger" in main) is browse
    assert ('set_browse_enabled(true)' in main) is browse
    assert 'configure_registration(false, "ha")' in main
    assert 'set_managed_by_ha(true)' in main and 'set_account_id("ha")' in main
    assert 'set_registration_accounts(phone_registration_accounts, 1)' in main
    assert '.id = "office"' in main


@pytest.mark.parametrize("host_setting", ["", "  custom_services: true\n", "  custom_services: false\n"])
def test_managed_phone_can_request_native_actions_on_an_existing_api(tmp_path, host_setting):
    """The host owns the API and its actions, including an explicit opt-out."""
    text = (ROOT / "tests/minimal_no_text.yaml").read_text()
    text = text.replace("../esphome/components", str(ROOT / "esphome/components"))
    text = text.replace("components: [voip_stack]", "components: [voip_stack, ldap_directory, phone_client]")
    text = text.replace("voip_stack:\n", """voip_stack:
  ha_integration:
    auto_register: true
    compile_custom_services: true
""")
    text += f"""
api:
{host_setting}  actions:
    - action: screen_refresh
      then:
        - logger.log: refresh
ldap_directory:
  id: directory
  voip_stack_id: phone
  managed_by_ha: true
"""
    path = tmp_path / "host.yaml"
    path.write_text(text)
    result = subprocess.run([sys.executable, "-m", "esphome", "compile", str(path), "--only-generate"],
                            capture_output=True, text=True, timeout=120)
    if "false" in host_setting:
        assert result.returncode != 0
        assert "explicitly disabled" in result.stdout + result.stderr
        return
    assert result.returncode == 0, result.stdout + result.stderr
    main = next(tmp_path.rglob("main.cpp")).read_text()
    assert "screen_refresh" in main and "VoipHAIntegration" in main and "set_managed_by_ha(true)" in main
    defines = next(tmp_path.rglob("defines.h")).read_text()
    for flag in ("USE_API_CUSTOM_SERVICES", "USE_API_USER_DEFINED_ACTIONS", "USE_VOIP_HA_AUTO_REGISTER",
                 "USE_LDAP_DIRECTORY_API"):
        assert defines.count(f"#define {flag}\n") == 1


def test_display_browse_default_keeps_an_external_directory_on_local_contacts(tmp_path):
    result = configure(tmp_path, EXTERNAL + """  browse: auto
  on_browse_change:
    - lambda: id(directory).refresh();
""", generate=True)
    assert result.returncode == 0, result.stderr[-1500:]
    assert "USE_LDAP_DIRECTORY_BROWSE" not in next(tmp_path.rglob("defines.h")).read_text()
    assert "get_browse_change_trigger" not in next(tmp_path.rglob("main.cpp")).read_text()
    explicit = configure(tmp_path, EXTERNAL + "  browse: true\n")
    assert explicit.returncode and "browse requires managed_by_ha" in explicit.stdout + explicit.stderr
