"""Groups belong to HA accounts; firmware retains ordinary SIP and native controls."""

import pytest

from test_sip_registration_config import run_config


GROUPS = ("ring_groups", "queues", "conference_groups", "conference_ring")


@pytest.mark.parametrize("field", GROUPS)
def test_root_membership_declarations_are_rejected_with_ha_owner(field, tmp_path):
    value = 'false' if field == 'conference_ring' else 'Existing group'
    result = run_config(tmp_path, f'  {field}: {value}\n', generate=False)
    assert result.returncode != 0, 'Firmware must not declare account memberships'
    assert 'Home Assistant' in result.stdout + result.stderr


@pytest.mark.parametrize("field", GROUPS)
def test_native_ha_membership_entities_are_retired(field, tmp_path):
    result = run_config(tmp_path, f'  ha_integration:\n    {field}: {{}}\n',
                        extra='\napi:\n  custom_services: true\n', generate=False)
    assert result.returncode != 0, 'Firmware must not expose another group owner'
    assert 'Home Assistant' in result.stdout + result.stderr


@pytest.mark.parametrize("field", GROUPS[:3])
def test_legacy_text_platform_cannot_reintroduce_memberships(field, tmp_path):
    result = run_config(tmp_path, '', extra=f'''
text:
  - platform: voip_stack
    type: {field}
    name: Legacy group
''', generate=False)
    assert result.returncode != 0, 'A text entity must not recreate firmware membership storage'


def test_legacy_conference_switch_is_retired(tmp_path):
    result = run_config(tmp_path, '', extra='''
switch:
  - platform: voip_stack
    conference_ring:
      name: Legacy conference ring
''', generate=False)
    assert result.returncode != 0, 'Conference ringing belongs to the HA account'


def test_native_ha_keeps_call_identity_and_actions_without_group_entities(tmp_path):
    result = run_config(tmp_path, '', extra='\napi:\n  custom_services: true\n')
    assert result.returncode == 0, result.stdout + result.stderr
    main = next(tmp_path.rglob('main.cpp')).read_text()
    defines = next(tmp_path.rglob('defines.h')).read_text()
    assert 'VoipHAIntegration' in main and '->set_extension(' in main
    assert '->set_state_sensor(' in main and '->set_contacts_sensor(' in main
    for retired in ('VoipStackGroupsText', 'VoipStackConferenceRingSwitch',
                    '->set_ring_groups(', '->set_conference_groups(', '->set_queues('):
        assert retired not in main
    assert 'USE_ESPHOME_VOIP_STACK_QUEUES' not in defines
