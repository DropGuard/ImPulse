#!/usr/bin/env python3
"""Exercise real benchmark reports without timing thresholds or large fixtures."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))
from benchmark import distribution, summarize, validate_sample

BINARY = str(Path(sys.argv.pop(1)).resolve())


class BenchmarkReportTests(unittest.TestCase):
    def test_navigation_and_failed_instruments_cannot_be_successes(self):
        with tempfile.TemporaryDirectory(prefix='impulse-benchmark-') as temporary:
            root = Path(temporary)
            fixture = root / 'images'
            environment = dict(os.environ, QT_QPA_PLATFORM='offscreen')

            def run(*options):
                return subprocess.run([BINARY, '--fixture', str(fixture), *options],
                                      env=environment, capture_output=True, timeout=30)

            prepared = run('--scenario', 'prepare', '--files', '4', '--width', '160', '--height', '100')
            self.assertEqual(prepared.returncode, 0, prepared.stderr)
            legacy_fixture = root / 'legacy'
            legacy = subprocess.run([BINARY, '--scenario', 'prepare', '--fixture', str(legacy_fixture),
                                     '--files', '4', '--width', '160', '--height', '100', '--png-quality', '90'],
                                    env=environment, capture_output=True, timeout=30)
            self.assertEqual(legacy.returncode, 0, legacy.stderr)
            self.assertLess((fixture / 'img000003.png').stat().st_size,
                            (legacy_fixture / 'img000003.png').stat().st_size)
            report = root / 'flight.json'
            result = run('--scenario', 'flight', '--flips', '3', '--interval', '1', '--output', str(report))
            self.assertEqual(result.returncode, 0, result.stderr)
            sample = json.loads(report.read_text(encoding='utf-8'))
            validate_sample(sample, 'flight', 4, 3)
            self.assertEqual([row['file'] for row in sample['navigation']],
                             ['img000001.jpg', 'img000002.jpg', 'img000003.png'])
            self.assertIsNotNone(sample['navigation'][-1]['delivery_ms'])
            for flip in sample['navigation']:
                self.assertGreaterEqual(flip['command_duration_ms'], 0)
                if flip['delivery_ms'] is None:
                    self.assertIsNone(flip['view_duration_ms'])
                else:
                    self.assertGreaterEqual(flip['view_duration_ms'], 0)
                    self.assertLessEqual(flip['view_duration_ms'], flip['delivery_ms'])
            with self.assertRaises(ValueError):
                validate_sample(sample, 'listing', 4, 3)
            sample['navigation'][-1]['delivery_ms'] = None
            with self.assertRaises(ValueError):
                validate_sample(sample, 'flight', 4, 3)
            failed = root / 'failed.json'
            result = run('--scenario', 'flight', '--flips', '4', '--output', str(failed))
            self.assertEqual(result.returncode, 2, result.stderr)
            self.assertIn(b"more files than flips", result.stderr)
            self.assertFalse(failed.exists())

    def test_missing_frames_are_counted_instead_of_becoming_fast_samples(self):
        samples = [{'scenario': 'flight', 'navigation': [{'file': 'a.png', 'delivery_ms': None},
                                                       {'file': 'b.jpg', 'delivery_ms': 8}],
                    'peak_process_rss_mib': None},
                   {'scenario': 'flight', 'navigation': [{'file': 'a.png', 'delivery_ms': 2},
                                                       {'file': 'b.jpg', 'delivery_ms': 10}],
                    'peak_process_rss_mib': 40}]
        result = summarize(samples)['flight']
        self.assertEqual(result['commands'], 4)
        self.assertEqual(result['superseded_without_delivery'], 1)
        self.assertEqual(result['delivery_ms']['samples'], 3)
        self.assertEqual(result['delivery_ms']['median'], 8)
        self.assertEqual(result['last_command_to_delivery_ms']['median'], 9)
        self.assertEqual(result['by_extension']['.png']['commands'], 2)
        self.assertEqual(result['by_extension']['.png']['superseded_without_delivery'], 1)
        self.assertEqual(result['by_extension']['.png']['delivery_ms']['median'], 2)
        self.assertEqual(result['by_extension']['.jpg']['delivery_ms']['samples'], 2)
        self.assertEqual(distribution(range(1, 21))['p95'], 19)


if __name__ == '__main__':
    unittest.main()
