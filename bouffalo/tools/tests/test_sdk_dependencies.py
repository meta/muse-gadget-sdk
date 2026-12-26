"""Validate commit-only dependency checks against real temporary Git repositories."""
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

SPEC = importlib.util.spec_from_file_location(
    'dependencies', Path(__file__).resolve().parents[1] / 'check_core_dependencies.py')
checker = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checker)


class DependencyTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.git('init', '-q')
        self.git('config', 'user.name', 'Dependency Test')
        self.git('config', 'user.email', 'test@example.invalid')
        self.source = self.root / 'source.c'
        self.source.write_text('int value;\n')
        self.git('add', 'source.c')
        self.git('commit', '-qm', 'Initial source')
        self.baseline = {'format_version': 3, 'revision': self.git('rev-parse', 'HEAD')}

    def git(self, *args):
        return subprocess.check_output(['git', '-C', str(self.root), *args], text=True).strip()

    def test_clean_commit_and_tracked_edits(self):
        self.assertEqual(checker.inspect_dependencies(self.root, self.baseline), [])
        self.source.write_text('int changed;\n')
        self.assertEqual(checker.inspect_dependencies(self.root, self.baseline),
                         ['Unstaged SDK edits present'])
        self.git('add', 'source.c')
        self.assertEqual(checker.inspect_dependencies(self.root, self.baseline),
                         ['Staged SDK edits present'])

    def test_different_commit(self):
        self.git('commit', '--allow-empty', '-qm', 'Another revision')
        self.assertIn('SDK revision differs from the pinned commit',
                      checker.inspect_dependencies(self.root, self.baseline))

    def test_subdirectory_cannot_fall_back_to_parent_repository(self):
        child = self.root / 'component'
        child.mkdir()
        self.assertIn('Expected the SDK repository root',
                      checker.inspect_dependencies(child, self.baseline))

    def test_legacy_and_patch_baselines_are_rejected(self):
        for override in ({'format_version': 2}, {'required_patches': []}, {'revision': 'HEAD'}):
            with self.subTest(override=override):
                self.assertTrue(checker.inspect_dependencies(self.root, self.baseline | override))


if __name__ == '__main__':
    unittest.main()
