# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from license_inventory import validate_dependency_inventory


class LicenseInventoryTests(unittest.TestCase):
    def setUp(self):
        self.locked = [{'name': 'stb', 'tag': 'pinned-commit', 'license': 'MIT OR Unlicense'}]
        self.licensed = [{'name': 'stb', 'version': 'pinned-commit', 'license': 'MIT OR Unlicense'}]

    def test_current_inventory(self):
        validate_dependency_inventory(self.locked, self.licensed)

    def test_renderer_migration_reports_both_sides(self):
        with self.assertRaises(ValueError) as error:
            validate_dependency_inventory(self.locked, [{'name': 'imgui'}])
        self.assertIn('Missing license entries: stb', str(error.exception))
        self.assertIn('Stale license entries: imgui', str(error.exception))
        self.assertIn('LICENSES/manifest.json', str(error.exception))

    def test_duplicate_lock_rejected(self):
        with self.assertRaisesRegex(ValueError, 'Duplicate dependency in dependencies.lock.json: stb'):
            validate_dependency_inventory(self.locked * 2, self.licensed)

    def test_duplicate_license_rejected(self):
        with self.assertRaisesRegex(ValueError, 'Duplicate dependency in LICENSES/manifest.json: stb'):
            validate_dependency_inventory(self.locked, self.licensed * 2)

    def test_version_mismatch(self):
        self.licensed[0]['version'] = 'old-commit'
        with self.assertRaisesRegex(ValueError, 'stb: version mismatch'):
            validate_dependency_inventory(self.locked, self.licensed)

    def test_license_mismatch(self):
        self.licensed[0]['license'] = 'MIT'
        with self.assertRaisesRegex(ValueError, 'stb: license mismatch'):
            validate_dependency_inventory(self.locked, self.licensed)


if __name__ == '__main__':
    unittest.main()
