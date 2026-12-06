"""Extract the small mecab-ko-dic lexicon used for prediction backoff.

The output is derived data, not the raw CSV dictionary. The source archive is
Apache-2.0; keep the NOTICE in src/ko_spacing/NOTICE and data/NOTICE with
redistributed models.
"""

import argparse
import hashlib
import json
from pathlib import Path
import re
import tarfile
import urllib.request

URL = 'https://bitbucket.org/eunjeon/mecab-ko-dic/downloads/mecab-ko-dic-2.1.1-20180720.tar.gz'
SHA256 = 'fd62d3d6d8fa85145528065fabad4d7cb20f6b2201e71be4081a4e9701a5b330'
HANGUL = re.compile(r'[가-힣]+$')


def rows(archive):
    with tarfile.open(archive, 'r:gz') as tar:
        for member in tar.getmembers():
            if not member.name.endswith('.csv'):
                continue
            for line in tar.extractfile(member).read().decode('utf-8').splitlines():
                fields = line.split(',')
                if len(fields) >= 5 and HANGUL.fullmatch(fields[0]):
                    yield fields


def extract(archive):
    stems = {}
    endings = set()
    particles = set()
    for fields in rows(archive):
        surface = fields[0]
        pos = fields[4].split('+')[0]
        if pos in {'VV', 'VA', 'VX'} and len(surface) <= 4:
            stems[surface] = pos
        elif pos in {'NNG', 'NNP'} and 1 <= len(surface) <= 4:
            stems.setdefault(surface, pos)
        elif pos.startswith('E') and len(surface) <= 4:
            endings.add(surface)
        elif pos.startswith('J') and len(surface) <= 4:
            particles.add(surface)
    return {
        'source': URL,
        'sha256': SHA256,
        'license': 'Apache-2.0',
        'stems': dict(sorted(stems.items())),
        'endings': sorted(endings),
        'particles': sorted(particles),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--archive', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    archive = args.archive
    if archive is None:
        cache = Path.home() / '.cache' / 'mozc-ko-mecab'
        cache.mkdir(parents=True, exist_ok=True)
        archive = cache / 'mecab-ko-dic-2.1.1-20180720.tar.gz'
        if not archive.exists():
            request = urllib.request.Request(URL, headers={'User-Agent': 'mozc-ko-predict-builder'})
            archive.write_bytes(urllib.request.urlopen(request, timeout=180).read())
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    if digest != SHA256:
        raise ValueError(f'mecab-ko-dic checksum mismatch: {digest}')
    data = extract(archive)
    args.output.write_text(json.dumps(data, ensure_ascii=False, indent=2, sort_keys=True) + '\n',
                           encoding='utf-8', newline='\n')
    print(f"stems={len(data['stems'])} endings={len(data['endings'])} particles={len(data['particles'])}")


if __name__ == '__main__':
    main()
