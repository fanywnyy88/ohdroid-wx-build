#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Install the pinned, MIT-licensed xterm.js browser packages into a HAP stage."""

import argparse
import base64
import hashlib
from pathlib import Path
import tarfile
import urllib.request


# Both packages were published from xtermjs/xterm.js commit
# 9ba6c00a195c95fcf8292a2b9084d91450e5daae (5.5.0).
PACKAGES = (
    ('xterm', '5.5.0', 'hqJHYaQb5OptNunnyAnkHyM8aCjZ1MEIDTQu1iIbbTD/xops91NB5yq1ZK/dC2JDbVWtF23zUtl9JE2NqwT87A==',
     {'lib/xterm.js': 'xterm.js', 'css/xterm.css': 'xterm.css', 'LICENSE': 'xterm.LICENSE.txt'}),
    ('addon-fit', '0.10.0', 'UFYkDm4HUahf2lnEyHvio51TNGiLK66mqP2JoATy7hRZeXaGMRDr00JiSF7m63vR5WKATF605yEggJKsw0JpMQ==',
     {'lib/addon-fit.js': 'addon-fit.js', 'LICENSE': 'addon-fit.LICENSE.txt'}),
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cache', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    args.cache.mkdir(parents=True, exist_ok=True)
    args.output.mkdir(parents=True, exist_ok=True)
    for name, version, integrity, contents in PACKAGES:
        archive = args.cache / f'{name}-{version}.tgz'
        expected = base64.b64decode(integrity)
        if archive.is_file():
            data = archive.read_bytes()
        else:
            url = f'https://registry.npmjs.org/@xterm/{name}/-/{archive.name}'
            with urllib.request.urlopen(url, timeout=30) as package:
                data = package.read(4 * 1024 * 1024)
        if hashlib.sha512(data).digest() != expected:
            parser.exit(1, f'Invalid package integrity: {archive}\n')
        if not archive.exists():
            archive.write_bytes(data)
        with tarfile.open(archive, 'r:gz') as package:
            for original, target in contents.items():
                member = package.getmember(f'package/{original}')
                if not member.isfile():
                    parser.exit(1, f'Invalid package member: {member.name}\n')
                with package.extractfile(member) as asset:
                    (args.output / target).write_bytes(asset.read())


if __name__ == '__main__':
    main()
