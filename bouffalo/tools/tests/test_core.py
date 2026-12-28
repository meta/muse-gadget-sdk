"""Host checks for the actual command handlers and GPIO33 pairing worker."""
import base64
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_paths import BOUFFALO_SDK_ROOT as SDK, MUSE_SDK_ROOT, ROOT
CJSON = SDK / 'components/utils/cjson'
ESP32_MAIN = MUSE_SDK_ROOT / 'esp32/main'


class CoreTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not (CJSON / 'cJSON.c').is_file():
            raise RuntimeError('Set BL_SDK_BASE to a checkout with components/utils/cjson')
        cls.directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.directory.cleanup)
        cls.binaries = {}
        for name, source in [('commands', 'muse_commands.c'), ('pairing', 'muse_pairing_button.c'), ('control', 'muse_control.c'), ('transcript', 'pairing_transcript.c'), ('json', 'muse_json.c'), ('json_print', 'muse_json.c')]:
            binary = Path(cls.directory.name) / name
            source_dir = ESP32_MAIN if name == 'transcript' else ROOT / 'port'
            command = [os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                       '-I' + str(ROOT / 'tools/tests/core_fakes'), '-I' + str(ROOT / 'port'),
                       '-I' + str(source_dir), '-I' + str(CJSON), str(ROOT / 'tools/tests' / ('core_' + name + '_harness.c')),
                       str(source_dir / source), str(CJSON / 'cJSON.c'), '-lm', '-o', str(binary)]
            if name == 'json_print':
                command.insert(1, '-Wl,--wrap=realloc')
            subprocess.run(command, check=True, capture_output=True, text=True)
            cls.binaries[name] = binary

        binary = Path(cls.directory.name) / 'commands_bl616cl'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-DBL616CL', '-I'+str(ROOT/'tools/tests/core_fakes'),
                        '-I'+str(ROOT/'port'), '-I'+str(CJSON),
                        str(ROOT/'tools/tests/core_commands_harness.c'),
                        str(ROOT/'port/muse_commands.c'), str(CJSON/'cJSON.c'),
                        '-lm', '-o', str(binary)], check=True, capture_output=True, text=True)
        cls.binaries['commands_bl616cl'] = binary

        binary = Path(cls.directory.name) / 'pairing_unconfigured'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-DBL616CL', '-DMUSE_TEST_NO_BUTTON',
                        '-I'+str(ROOT/'tools/tests/core_fakes'), '-I'+str(ROOT/'port'),
                        '-I'+str(CJSON), str(ROOT/'tools/tests/core_pairing_harness.c'),
                        str(ROOT/'port/muse_pairing_button.c'), str(CJSON/'cJSON.c'),
                        '-lm', '-o', str(binary)], check=True, capture_output=True, text=True)
        cls.binaries['pairing_unconfigured'] = binary

        binary = Path(cls.directory.name) / 'cloud'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-Wno-unused-function', '-ffunction-sections', '-fdata-sections',
                        '-I'+str(ROOT/'tools/tests/core_fakes'), '-I'+str(ROOT/'port'),
                        '-I'+str(MUSE_SDK_ROOT/'esp32/components/muse'),
                        '-I'+str(CJSON), str(ROOT/'tools/tests/core_cloud_harness.c'),
                        '-Wl,--gc-sections', '-o', str(binary)], check=True)
        cls.binaries['cloud'] = binary

        for name, flags in [('cloud_auth', []), ('cloud_report', ['-DMUSE_SDK_TOKEN="synthetic-token"'])]:
            binary = Path(cls.directory.name) / name
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-Wno-unused-function', '-ffunction-sections', '-fdata-sections', *flags,
                            '-I'+str(ROOT/'tools/tests/core_fakes'), '-I'+str(ROOT/'port'),
                            '-I'+str(MUSE_SDK_ROOT/'esp32/components/muse'),
                            '-I'+str(CJSON), str(ROOT/'tools/tests/core_cloud_auth_harness.c'),
                            str(ROOT/'port/muse_json.c'), str(CJSON/'cJSON.c'), '-lm',
                            '-Wl,--gc-sections', '-o', str(binary)], check=True)
            cls.binaries[name] = binary

    def test_token_report_waits_for_registration_before_storage(self):
        subprocess.run([self.binaries['cloud_report'], 'trial_report'], check=True, capture_output=True)

    def test_provisioning_defers_writes_and_checks_hosts_and_vm_preference(self):
        for case in ('invalid_api', 'invalid_noise', 'trial_refresh_failed', 'trial_refresh_ok',
                     'preferred', 'missing_preferred'):
            with self.subTest(case=case):
                subprocess.run([self.binaries['cloud_auth'], case], check=True, capture_output=True)

    def test_expired_access_refreshes_and_retries_with_new_token(self):
        for case in ('expired_401', 'expired_403'):
            with self.subTest(case=case):
                subprocess.run([self.binaries['cloud_auth'], case], check=True, capture_output=True)

    def test_failed_refresh_preserves_credentials_and_does_not_start_noise(self):
        for case in ('refresh_denied', 'refresh_missing_field', 'refresh_trailing_garbage',
                     'fetch_transport_failure', 'refresh_transport_failure',
                     'retry_still_unauthorized', 'trial_refresh_denied'):
            with self.subTest(case=case):
                subprocess.run([self.binaries['cloud_auth'], case], check=True, capture_output=True)

    def test_storage_failure_and_revocation_block_refreshed_connection(self):
        for case in ('storage_failure', 'revoke_during_refresh', 'revoked_before_connect', 'refresh_revoked'):
            with self.subTest(case=case):
                subprocess.run([self.binaries['cloud_auth'], case], check=True, capture_output=True)

    def test_revocation_cannot_resurrect_credentials(self):
        subprocess.run([self.binaries['cloud']], check=True, capture_output=True)

    def test_bounded_json_print_without_heap_local_realloc(self):
        subprocess.run([self.binaries['json_print']], check=True, capture_output=True)

    def test_json_requires_complete_document(self):
        subprocess.run([self.binaries['json']], check=True)
        for text in ('{}junk', '{}{}', '{"action":"wifi_scan"}false',
                     '{"a":', '{"a":"unterminated}', '{]', '', '   '):
            with self.subTest(text=text):
                self.assertNotEqual(subprocess.run([self.binaries['json'], text]).returncode, 0)
        for text in ('{}', ' \r\n {"action":"wifi_scan"} \t\n',
                     '{"text":"braces } [ and escaped quote \\""}', '[1,true,null]'):
            with self.subTest(text=text):
                self.assertEqual(subprocess.run([self.binaries['json'], text]).returncode, 0)

    def test_json_depth_boundary(self):
        for depth, valid in ((31, True), (32, True), (33, False), (100, False)):
            text = '[' * depth + '0' + ']' * depth
            self.assertEqual(subprocess.run([self.binaries['json'], text]).returncode == 0, valid)

    def invoke(self, message):
        return json.loads(subprocess.check_output([self.binaries['commands'], json.dumps(message)], text=True))

    def test_only_real_core_capability_is_advertised(self):
        schema = json.loads(subprocess.check_output([self.binaries['commands']], text=True))
        self.assertEqual(set(schema), {'device.health', 'device.guide'})
        for name in schema:
            self.assertEqual(schema[name]['required'], {})
            self.assertEqual(schema[name]['optional'], {})

    def test_health_reports_snapshot_without_media_status(self):
        guide = self.invoke({'command': 'device.guide', 'params': {}})
        self.assertTrue(guide['ok'])
        self.assertEqual(guide['payload']['format'], 'markdown')
        self.assertLessEqual(len(guide['payload']['guide'].encode()), 2048)
        self.assertNotIn('Home Link', guide['payload']['guide'])
        denied = self.invoke({'command': 'device.guide', 'params': {'extra': 1}})
        self.assertEqual(denied['error']['code'], 'invalid_params')
        for message in ({'command':'device.health'}, {'command':'device.health', 'params':{}}):
            result = self.invoke(message)
            self.assertTrue(result['ok'])
            self.assertEqual(result['payload'], {'chip':'BL618DG', 'uptime_ms':123456789,
                                               'free_heap':7654321, 'wifi':True})

    def test_bl616cl_reports_its_own_identity_and_only_core_capabilities(self):
        binary = self.binaries['commands_bl616cl']
        schema = json.loads(subprocess.check_output([binary], text=True))
        self.assertEqual(set(schema), {'device.health', 'device.guide'})
        self.assertIn('BL616CL', schema['device.health']['description'])
        result = json.loads(subprocess.check_output(
            [binary, json.dumps({'command':'device.health', 'params':{}})], text=True))
        self.assertTrue(result['ok'])
        self.assertEqual(result['payload'], {'chip':'BL616CL', 'uptime_ms':123456789,
                                           'free_heap':7654321, 'wifi':True})

    def test_unconfigured_pairing_button_does_not_bypass_confirmation(self):
        subprocess.run([self.binaries['pairing_unconfigured'], 'unconfigured'],
                       check=True, capture_output=True)

    def test_unsupported_media_and_ota_commands_return_error(self):
        for name in ('display.show_text', 'audio.record', 'voice.start', 'device.ota', 'unknown'):
            result = self.invoke({'command':name})
            self.assertFalse(result['ok'])
            self.assertEqual(result['error']['code'], 'unsupported_command')

    def test_malformed_command_and_params_return_errors(self):
        for command in (None, 2, {}, '', []):
            self.assertEqual(self.invoke({'command':command})['error']['code'], 'invalid_command')
        for params in (None, [], 'text', 1, {'unexpected':True}):
            self.assertEqual(self.invoke({'command':'device.health', 'params':params})['error']['code'], 'invalid_params')

    def classify(self, message):
        return int(subprocess.check_output([self.binaries['control'], json.dumps(message)], text=True))

    def test_official_registration_ack_rules(self):
        for extra in ({}, {'result':{}}, {'method':None}, {'ok':True}, {'error':None},
                      {'error':False}, {'error':''}, {'error':0}, {'error':{}}, {'error':[]}):
            self.assertEqual(self.classify({'id':'register-test', **extra}), 1)
        for extra in ({'ok':False}, {'error':'denied'}, {'error':{'code':403}}, {'error':True}):
            self.assertEqual(self.classify({'id':'register-test', **extra}), 2)
        for message in ({'id':'other'}, {'id':'register-test','method':'link.invoke'}, None, []):
            self.assertEqual(self.classify(message), 0)

    def test_heartbeat_requires_official_registered_response(self):
        valid = {'id':'register-test','type':'res','result':{'status':'registered'}}
        def eligible(value):
            return int(subprocess.check_output([self.binaries['control'], '--heartbeat', json.dumps(value)], text=True))
        self.assertEqual(eligible(valid), 1)
        for update in ({'id':'other'}, {'type':'req'}, {'result':{}},
                       {'result':{'status':'pending'}}, {'error':None}, {'error':False},
                       {'error':'denied'}, {'ok':False}, {'method':'link.invoke'}):
            self.assertEqual(eligible({**valid, **update}), 0)
        for value in (None, [], {}, {'id':'register-test'}):
            self.assertEqual(eligible(value), 0)

    def test_heartbeat_session_deadline_matches_official_interval(self):
        def due(registered, sent, now, last):
            return int(subprocess.check_output([self.binaries['control'], '--due',
                str(int(registered)), str(int(sent)), str(now), str(last)], text=True))
        start = 123456789
        self.assertEqual(due(False, False, start, 0), 0)
        self.assertEqual(due(True, False, start, 0), 1)
        self.assertEqual(due(True, True, start, start), 0)
        self.assertEqual(due(True, True, start+86399999999, start), 0)
        self.assertEqual(due(True, True, start+86400000000, start), 1)
        self.assertEqual(due(False, True, start+86400000000, start), 0)
        # A reconnected transport has unsent state even before 24 hours.
        self.assertEqual(due(True, False, start+1000, start), 1)

    def test_both_official_revocation_events(self):
        for event in ('link.unpaired', 'node.unpaired'):
            self.assertEqual(self.classify({'event':event}), 3)
        for event in ('unpaired', None, 1, 'link.connected'):
            self.assertEqual(self.classify({'event':event}), 0)

    def test_official_v5_transcript_vectors(self):
        vectors = json.loads((ROOT/'tools/tests/vectors/link_pairing_v5.json').read_text())['vectors']
        for vector in vectors:
            with self.subTest(vector=vector['name']):
                transcript = subprocess.check_output([self.binaries['transcript'], json.dumps(vector)])
                self.assertEqual(transcript.decode(), vector['transcript'])
                digest = base64.urlsafe_b64encode(hashlib.sha256(transcript).digest()).decode().rstrip('=')
                self.assertEqual(digest, vector['transcript_hash'])
        for update in ({'pairing_policy':'unknown'}, {'pairing_auth_epoch':1}, {'device_id':None}):
            invalid = dict(vectors[0], **update)
            self.assertEqual(subprocess.check_output([self.binaries['transcript'], json.dumps(invalid)]), b'')

    def test_physical_pairing_without_display(self):
        for scenario in ('normal', 'held', 'bounce', 'expired', 'superseded'):
            with self.subTest(scenario=scenario):
                subprocess.run([self.binaries['pairing'], scenario], check=True, capture_output=True, text=True)


if __name__ == '__main__':
    unittest.main()
