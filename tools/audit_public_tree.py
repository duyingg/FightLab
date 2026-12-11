"""Check tracked files (or a fresh export) without printing secret values."""
from pathlib import Path
import re,subprocess,sys
ROOT=Path(__file__).resolve().parents[1]
blocked_dirs={'trainer','learning','models','weights','data','workspace','__pycache__'}
blocked_ext={'.bin','.pt','.pth','.ptc','.onnx','.safetensors','.ckpt','.dll','.exe','.lib','.pdb','.obj','.zip','.7z','.rep','.traj','.rnn','.parquet','.arrow','.db','.sqlite'}
patterns=[re.compile(r'gh[pousr]_[A-Za-z0-9]{30,}'),re.compile(r'github_pat_[A-Za-z0-9_]{40,}'),re.compile(r'-----BEGIN (?:RSA |EC |OPENSSH )?PRIVATE KEY-----')]
if (ROOT/'.git').exists():
    result=subprocess.run(['git','ls-files','-z'],cwd=ROOT,capture_output=True,check=True)
    files=[ROOT/x.decode('utf8') for x in result.stdout.split(b'\0') if x]
else:
    files=[p for p in ROOT.rglob('*') if p.is_file() and '.git' not in p.parts and 'build' not in p.parts]
errors=[]
for p in files:
    rel=p.relative_to(ROOT)
    if set(rel.parts)&blocked_dirs or p.suffix.lower() in blocked_ext or p.name.startswith('.env'):
        errors.append(str(rel)+': excluded path');continue
    b=p.read_bytes()
    if b'\0' in b:errors.append(str(rel)+': binary content');continue
    try:s=b.decode('utf8')
    except UnicodeDecodeError:errors.append(str(rel)+': non-UTF8 content');continue
    if any(rx.search(s) for rx in patterns):errors.append(str(rel)+': credential pattern')
    if p.suffix in {'.cpp','.hpp','.h'} and re.search(r'#\s*include\s*["<][^">]*(?:trainer/|learning[.]cpp|learning[.]hpp|corpus[.]hpp|league[.]hpp)',s):
        errors.append(str(rel)+': private implementation dependency')
if errors:
    print('\n'.join(errors));sys.exit(1)
print(f'PASS: {len(files)} public files; no excluded paths, model/binary artifacts or credential patterns found.')
