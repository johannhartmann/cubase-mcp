"""Nur Rechenhilfe. Aufruf: python3 score.py < belege.json
Beispiel: {"profil":"demo","audio":true,"werte":{"Hook":{"wert":2,"stelle":"T. 21","grenze":"nur Klavier","test":"zweiter Refrain"}}}
Optional kontrolle="ungueltig" sperrt jeden Wert. Für 4 ist "gegenprobe" als dokumentiertes Ergebnis nötig.
"""
import json
import re
import sys
from pathlib import Path

MATRIX = (Path(__file__).resolve().parents[1] / 'references' / 'matrix.md').read_text(encoding="utf-8")
WEIGHTS = {k:int(v) for k,v in re.findall(r'^\| (.+?) \| (\d+) \|', MATRIX, re.M)}
PROFILES = {'gesang':tuple(WEIGHTS), 'instrumental':tuple(WEIGHTS),
            'demo':('Melodie','Hook','Groove','Harmonik'),
            'mix':('Mix','Klanggestaltung','Details')}

def evaluate(data):
    if len(WEIGHTS)!=11 or sum(WEIGHTS.values())!=100:
        raise ValueError('Matrix prüfen')
    if not isinstance(data,dict) or data.get('profil') not in PROFILES:
        raise ValueError('Profil gesang, instrumental, demo oder mix wählen')
    profile=data['profil']
    keys=PROFILES[profile]
    values=data.get('werte',{})
    if not isinstance(values,dict) or set(values)-set(keys):
        raise ValueError('Unpassende Dimension')
    if data.get('kontrolle','offen') not in ('offen','gueltig','ungueltig'):
        raise ValueError('Kontrollstatus prüfen')
    if data.get('audio') is not True or data.get('kontrolle')=='ungueltig':
        return dict(status='kein Hörurteil',gesamt=None,offen=list(keys),belegt=0)
    total=0
    for name,row in values.items():
        if not isinstance(row,dict) or type(row.get('wert')) is not int or row['wert'] not in range(5):
            raise ValueError('Wertebereich 0 bis 4')
        required=['stelle','grenze','test']
        if row['wert']==4:
            required.append('gegenprobe')
        if any(not isinstance(row.get(k),str) or not row[k].strip() for k in required):
            raise ValueError('Hörbeleg unvollständig für '+name)
        total+=WEIGHTS[name]*row['wert']
    missing=[k for k in keys if k not in values]
    result=dict(offen=missing,belegt=len(values),gesamt=None)
    if profile in ('gesang','instrumental'):
        result['abdeckung_prozent']=sum(WEIGHTS[k] for k in values)
        if not missing:
            result['gesamt']=total/4
    return result

if __name__=='__main__':
    try:
        print(json.dumps(evaluate(json.load(sys.stdin)),ensure_ascii=False))
    except ValueError as exc:
        sys.exit(str(exc))
