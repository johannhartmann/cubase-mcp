# SPDX-License-Identifier: Apache-2.0
"""Aufruf mit Python 3. Optionaler Pfad zum Skill-Ordner als erstes Argument."""
import sys, re, runpy, unittest
from pathlib import Path
root=Path(sys.argv.pop(1)).expanduser() if len(sys.argv)>1 else Path(__file__).resolve().parents[1]/'.agents/skills'
script=root/'cubase-production-critic/scripts/score.py'
score=runpy.run_path(str(script))
evaluate=score['evaluate']
def sample(kind='gesang',v=3):
    return {'profil':kind,'audio':True,'werte':{k:dict(wert=v,stelle='T21',grenze='Test',test='Reduktion',gegenprobe='bestätigt') for k in score['PROFILES'][kind]}}
class Checks(unittest.TestCase):
    def test_links_and_invocations(self):
        for k in ['creative-director','anti-triviality','production-critic','reference-intelligence','melodic-intelligence']:
            p=root/('cubase-'+k)
            s=(p/'SKILL.md').read_text(encoding="utf-8")
            self.assertIn('name: '+p.name, s.split('---')[1].splitlines())
            ui=(p/'agents/openai.yaml').read_text(encoding="utf-8")
            self.assertIn('$'+p.name, next(x for x in ui.splitlines() if 'default_prompt:' in x))
            self.assertNotIn('allow_implicit_invocation: false',ui)
            self.assertIn('Omnivocal',s)
            self.assertNotIn('Studio 2',s)
            links=re.findall(r'\]\(([^)]+)\)',s)
            self.assertIn((root/'cubase-creative-director/references/vergleich.md').resolve(),[(p/t).resolve() for t in links])
            for t in links:self.assertTrue((p/t).is_file())
    def test_full(self):
        for profile in ('gesang','instrumental'):
            for v in range(5):self.assertEqual(evaluate(sample(profile,v))['gesamt'],v*25)
    def test_weight(self):
        d=sample(v=0);d['werte']['Melodie']['wert']=4
        self.assertEqual(evaluate(d)['gesamt'],15)
    def test_missing_vocals(self):
        d=sample(); del d['werte']['Performance']
        self.assertIsNone(evaluate(d)['gesamt'])
        self.assertEqual(evaluate(d)['abdeckung_prozent'],92)
    def test_no_audio(self):
        d=sample(); d['audio']=False
        self.assertEqual(evaluate(d)['belegt'],0)
        self.assertIsNone(evaluate(d)['gesamt'])
    def test_controls(self):
        d=sample();d['kontrolle']='ungueltig'
        self.assertIsNone(evaluate(d)['gesamt'])
    def test_demo(self):
        self.assertIsNone(evaluate(sample('demo'))['gesamt'])
    def test_mix(self):
        self.assertIsNone(evaluate(sample('mix'))['gesamt'])
    def test_missing_evidence(self):
        for key in ('stelle','grenze','test','gegenprobe'):
            d=sample(v=4); del d['werte']['Hook'][key]
            with self.assertRaises(ValueError):evaluate(d)
    def test_wrong_profile(self):
        d=sample();d['profil']='mix'
        with self.assertRaises(ValueError):evaluate(d)
    def test_bad_values(self):
        for v in (-1,5,True,2.5):
            with self.assertRaises(ValueError):evaluate(sample(v=v))
    def test_matrix_example(self):
        import json
        t=(script.parents[1]/'references/matrix.md').read_text(encoding="utf-8")
        d=json.loads(t.split('```json')[1].split('```')[0])
        self.assertEqual(evaluate(d)['belegt'],1)
        self.assertIsNone(evaluate(d)['gesamt'])
if __name__=='__main__':unittest.main(verbosity=2)
