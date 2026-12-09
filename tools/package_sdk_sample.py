#!/usr/bin/env python3
"""Package a built Windows SDK sample, runtime DLLs and its LAN bridge."""
import argparse
import hashlib
import json
import shutil
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary-dir', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True,
                        help='New output directory; existing directories are rejected')
    args = parser.parse_args()
    source = args.binary_dir.resolve()
    output = args.out.resolve()
    files = [source / 'sdk-sample.exe', source / 'msquic.dll',
             source / 'certs/server-ecc.pem', source / 'certs/ecc-key.pem']
    files += [p for p in source.glob('*.dll') if p not in files]
    for path in files:
        if not path.is_file():
            parser.error(f'Missing runtime file: {path}; build the sample first')
    bridge = Path(__file__).resolve().with_name('sdk_sample_bridge.py')
    if not bridge.is_file():
        parser.error(f'Missing bridge: {bridge}')
    if output.exists():
        parser.error(f'Output already exists: {output}; use a new directory')
    output.mkdir(parents=True)
    for path in files:
        dest = output / path.relative_to(source)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, dest)
    shutil.copy2(bridge, output / bridge.name)
    manifest = {
        'record': 'nimrtc-sdk-sample-bundle/1',
        'platform': 'windows-x86_64',
        'prerequisites': ['Python 3.10+', 'Microsoft Visual C++ x64 Redistributable'],
        'certificate_scope': 'Test DTLS identity only; do not use in production',
        'files': {str(p.relative_to(output)).replace('\\', '/'):
                  hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in sorted(output.rglob('*')) if p.is_file()},
    }
    (output / 'bundle.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    archive = shutil.make_archive(str(output), 'zip', root_dir=output)
    print(archive)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
