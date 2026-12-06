#!/usr/bin/env python3
"""Exercise the real executable's early exits, including Qt's process cleanup."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


EXECUTABLE = str(Path(sys.argv.pop(1)).resolve())


class CliStartupTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='impulse-cli-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.environment = os.environ.copy()
        for variable, directory in (
            ('HOME', 'home'),
            ('XDG_CONFIG_HOME', 'config'),
            ('XDG_CACHE_HOME', 'cache'),
            ('XDG_DATA_HOME', 'data'),
            ('XDG_RUNTIME_DIR', 'runtime'),
            ('QIMGV_CONF_DIR', 'conf'),
            ('QIMGV_CACHE_DIR', 'app-cache'),
            ('USERPROFILE', 'home'),
            ('APPDATA', 'roaming'),
            ('LOCALAPPDATA', 'local'),
        ):
            path = self.root / directory
            path.mkdir(mode=0o700, exist_ok=True)
            self.environment[variable] = str(path)
        for variable in ('QIMGV_DEBUG', 'QIMGV_STALL_MS', 'QT_MESSAGE_PATTERN'):
            self.environment.pop(variable, None)
        self.environment.update(QT_QPA_PLATFORM='offscreen', QT_FATAL_WARNINGS='1',
                                QT_FORCE_STDERR_LOGGING='1', QT_LOGGING_RULES='')

    def run_cli(self, *arguments, exit_code=0):
        result = subprocess.run([EXECUTABLE, *arguments], env=self.environment,
                                stdin=subprocess.DEVNULL, capture_output=True, timeout=10)
        self.assertEqual(result.returncode, exit_code,
                         (arguments, result.stdout, result.stderr))
        self.assertNotIn(b'QThreadStorage', result.stderr)
        # Information queries must not initialize settings, logs or cache migration.
        for directory in ('conf', 'app-cache', 'config', 'cache', 'data', 'roaming', 'local'):
            self.assertEqual(list((self.root / directory).iterdir()), [], directory)
        if exit_code == 0:
            self.assertEqual(result.stderr, b'')
        else:
            self.assertEqual(result.stdout, b'')
        return result

    def test_version_alias_and_precedence(self):
        version = self.run_cli('--version').stdout
        self.assertRegex(version, rb'^impulse [0-9]+\.[0-9]+\.[0-9]+\r?\n$')
        for arguments in (('-v',), ('--version', '--help'), ('--version', '--build-options')):
            with self.subTest(arguments=arguments):
                self.assertEqual(self.run_cli(*arguments).stdout, version)

    def test_help_variants_and_precedence(self):
        help_text = self.run_cli('--help').stdout
        self.assertIn(b'--build-options', help_text)
        self.assertIn(b'File or directory path.', help_text)
        self.assertEqual(self.run_cli('--help', '--help-all').stdout, help_text)
        self.assertEqual(self.run_cli('--build-options', '--help').stdout, help_text)
        all_help = self.run_cli('--help-all').stdout
        self.assertIn(b'--build-options', all_help)
        self.assertIn(b'-platform', all_help)
        self.assertGreater(len(all_help), len(help_text))

    def test_build_options_exits_without_initializing_application_services(self):
        result = self.run_cli('--build-options')
        self.assertRegex(result.stdout, rb'^Enabled build options:\r?\n(?:    (?:USE_[A-Z0-9_]+|--)\r?\n)+$')

    def test_invalid_option_precedes_version(self):
        result = self.run_cli('--version', '--build-options', '--definitely-invalid-impulse-option', exit_code=1)
        self.assertIn(b'definitely-invalid-impulse-option', result.stderr)


if __name__ == '__main__':
    unittest.main()
