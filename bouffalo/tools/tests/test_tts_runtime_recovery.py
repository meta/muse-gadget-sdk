"""An interrupted outage test must restore both service and speaker volume."""
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import validate_tts_runtime as runtime


class RuntimeRecoveryTests(unittest.TestCase):
    def test_service_is_restarted_even_when_stop_command_fails(self):
        board = Mock()
        board.result.side_effect = lambda command, kind: {
            'payload': {'tts': {'busy': False}} if kind == 'VOICE' else {'volume': 70}}
        board.status.return_value = {'wifi': 1, 'cloud': 1}
        board.say.return_value = {'ok': True}
        actions = []
        def service(command, **kwargs):
            action = command[2]
            actions.append(action)
            return SimpleNamespace(returncode=1 if action == 'stop' else 0)
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'result.json'
            argv = ['test', '--cycles', '1', '--service-config', 'unused.json', '--output', str(output)]
            with patch.object(sys, 'argv', argv), patch.object(runtime, 'Board', return_value=board), \
                    patch.object(runtime.subprocess, 'run', side_effect=service):
                with self.assertRaisesRegex(RuntimeError, 'service stop failed'):
                    runtime.main()
            self.assertEqual(actions, ['check', 'stop', 'start'])
            self.assertEqual(board.volume.call_args_list[-1].args, (70,))
            result = json.loads(output.read_text())
            self.assertEqual(result['result'], 'FAIL')
            self.assertEqual(result['volume_restored'], 70)
