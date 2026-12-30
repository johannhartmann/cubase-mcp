# SPDX-License-Identifier: Apache-2.0
import contextlib
import io
import json
from pathlib import Path
import sys
import re
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
from audit_steinberg_sdk import audit
from interface_registry import index, inventory, load, outputs, ROOT


class RegistryTest(unittest.TestCase):
    def test_inventory(self):
        rows = load()
        merged = inventory(rows)
        evidence = json.loads((ROOT / 'interfaces/evidence/observations.json').read_text(encoding='utf-8'))
        observed = {r['uid']: r for r in merged if 'observed_interface' in r or 'host_class' in r}
        self.assertCountEqual([entry['uid'] for entry in evidence], observed.keys())
        for entry in evidence:
            for field, value in entry.items():
                self.assertEqual(value, observed[entry['uid']][field])
        part = observed['6B73C0E8553144F3A9BB4038949E9F95']
        self.assertEqual(part['host_class'], 'Steinberg::MAudioPartEvent')
        self.assertIn('IAudioPart', part['host_interfaces'])
        self.assertEqual(observed['1FCF7D41443C4127820B0B389B712F39']['host_class'], '?')
        for path, data in outputs(rows).items():
            self.assertEqual((ROOT / path).read_text(encoding="utf-8"), data, path)

    def test_no_private_id_copies(self):
        for path in (ROOT / 'source').iterdir():
            if path.name in ('interface_ids.h', 'projectplugin_ids.inc') or path.suffix not in ('.h', '.cpp'):
                continue
            # The plug-in's own factory class IDs belong to the plug-in.
            text = re.sub(r'DEF_CLASS2\s*\(\s*INLINE_UID\s*\(', '', path.read_text(encoding="utf-8"))
            self.assertNotRegex(text, r'\b(?:DECLARE_CLASS_IID|INLINE_UID)\s*\(', path.name)

    def test_slot_mismatch(self):
        rows = load()
        info = next(r for r in rows if r['name'] == 'IProjectInformation')
        info['methods']['activeProject'][0] = 42
        with self.assertRaisesRegex(ValueError, 'ABI slot mismatch'):
            index(rows)

    def test_tool_coverage(self):
        names = re.findall(r'^\| \[\x60(\w+)\x60\]', (ROOT / 'docs/tools.md').read_text(encoding="utf-8"), re.M)
        review = (ROOT / 'docs/sdk-integration.md').read_text(encoding="utf-8").split('## Public alternatives by tool')[1]
        grouped = [name for line in review.splitlines() if line.startswith('| ') and not line.startswith('| Tools ')
                   for name in line.split('|')[1].split()]
        self.assertTrue(names)
        self.assertCountEqual(names, grouped)

    def test_audit(self):
        with tempfile.TemporaryDirectory() as folder:
            sdk = Path(folder)
            (sdk / 'pluginterfaces').mkdir()
            header = sdk / 'pluginterfaces/test.h'
            uid = '00000001000000020000000300000004'
            header.write_text('/* DECLARE_CLASS_IID (IFake, 0x1, 0x2, 0x3, 0x4) */\n'
                              'DECLARE_CLASS_IID (IPublic,\n 0x1, 0x2, 0x3, 0x4)\n// IPrivate\n')
            public = dict(name='IPublic', provenance='SDK_PUBLIC', uid=uid)
            with contextlib.redirect_stdout(io.StringIO()) as log:
                self.assertFalse(audit(sdk, [public]))
                self.assertTrue(audit(sdk, [dict(public, name='IFake')]))
                self.assertTrue(audit(sdk, [dict(public, uid='0' * 32)]))
                audit(sdk, [dict(public, name='IPrivate', provenance='RE_STATIC'),
                            dict(public, uid='0' * 32, provenance='RE_STATIC')])
            for message in ('REVIEW public UID', 'REVIEW new reference', 'WARNING same name'):
                self.assertIn(message, log.getvalue())


if __name__ == '__main__':
    unittest.main()
