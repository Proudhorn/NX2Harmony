#!/usr/bin/env python3
"""Wire DevEco Studio API 26 .sign/sign-config.json5 into build-profile.json5 so hvigor CLI signs the HAP."""
import json
import re
from pathlib import Path

d3 = Path(__file__).resolve().parents[2]
sc_path = d3 / '.sign' / 'sign-config.json5'
bp_path = d3 / 'build-profile.json5'

def load_json5(p: Path):
    txt = p.read_text(encoding='utf-8')
    txt = re.sub(r'//.*', '', txt)
    txt = re.sub(r',\s*([}\]])', r'\1', txt)
    return json.loads(txt)

sc = load_json5(sc_path)
bp = load_json5(bp_path)

configs = sc.get('signingConfigs') or (sc.get('app') or {}).get('signingConfigs')
if not configs and 'name' in sc and 'material' in sc:
    configs = [sc]
assert configs, f'Unexpected sign-config.json5 keys: {list(sc.keys())}'
bp['app']['signingConfigs'] = configs
sign_name = configs[0]['name']
for prod in bp['app']['products']:
    if prod['name'] == 'default':
        prod['signingConfig'] = sign_name

bp_path.write_text(json.dumps(bp, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
print(f'Wired signingConfig="{sign_name}" ({len(configs)} config) into build-profile.json5')
