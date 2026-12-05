"""Build the compact mecab-ko-dic subset used by spacing features."""

import argparse
import hashlib
import re
from pathlib import Path
import struct
import tarfile
import urllib.request

URL = 'https://bitbucket.org/eunjeon/mecab-ko-dic/downloads/mecab-ko-dic-2.1.1-20180720.tar.gz'
SHA256 = 'fd62d3d6d8fa85145528065fabad4d7cb20f6b2201e71be4081a4e9701a5b330'
MAGIC = b'KSD1'
MAX_SYLLABLES = 8
COST_LIMIT = 2000
HANGUL = re.compile(r'[가-힣]+')

NOUN = 1
STEM = 2
PARTICLE = 4
ENDING = 8
DEPENDENT = 16
COUNTER = 32
AFFIX = 64


def fnv1a(text):
  value = 0xcbf29ce484222325
  for byte in text.encode('utf-8'):
    value = ((value ^ byte) * 0x100000001b3) & 0xffffffffffffffff
  return value


def mask_for(pos):
  if pos.startswith('J'):
    return PARTICLE
  if pos.startswith('E') or pos in {'VCP', 'VCN'}:
    return ENDING
  if pos in {'VV', 'VA'}:
    return STEM
  if pos == 'NNB':
    return DEPENDENT
  if pos == 'NNBC':
    return COUNTER
  if pos.startswith('X'):
    return AFFIX
  if pos in {'NNG', 'NNP', 'XR'}:
    return NOUN
  return 0


def selected(pos, cost):
  main = pos.split('+')[0]
  if main in {'NNG', 'NNP', 'VV', 'VA'}:
    return cost < COST_LIMIT
  return mask_for(main) != 0


def build(archive_path):
  entries = {}
  with tarfile.open(archive_path, 'r:gz') as archive:
    for member in archive.getmembers():
      if not member.name.endswith('.csv'):
        continue
      text = archive.extractfile(member).read().decode('utf-8')
      for line in text.splitlines():
        fields = line.split(',')
        if len(fields) < 5 or not HANGUL.fullmatch(fields[0]):
          continue
        surface = fields[0]
        if len(surface) > MAX_SYLLABLES:
          continue
        try:
          cost = int(fields[3])
        except ValueError:
          continue
        if not selected(fields[4], cost):
          continue
        mask = mask_for(fields[4].split('+')[0])
        if mask == 0:
          continue
        key = fnv1a(surface)
        old = entries.get(key)
        if old is None or len(surface) > old[1]:
          entries[key] = [mask, len(surface)]
        else:
          old[0] |= mask
  payload = bytearray(MAGIC + struct.pack('<I', len(entries)))
  for key, (mask, length) in sorted(entries.items()):
    payload += struct.pack('<QBB', key, mask, length)
  return bytes(payload)


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('--archive', type=Path)
  parser.add_argument('--output', type=Path, required=True)
  args = parser.parse_args()
  archive = args.archive
  if archive is None:
    archive = args.output.with_suffix('.tar.gz')
    if not archive.exists():
      request = urllib.request.Request(URL, headers={'User-Agent': 'mozc-ko-dictionary-builder'})
      archive.write_bytes(urllib.request.urlopen(request, timeout=120).read())
  data = archive.read_bytes()
  digest = hashlib.sha256(data).hexdigest()
  if digest != SHA256:
    raise ValueError(f'mecab-ko-dic checksum mismatch: {digest}')
  payload = build(archive)
  args.output.write_bytes(payload)
  print(f'{len(payload)} bytes, entries={struct.unpack("<I", payload[4:8])[0]}, sha256={hashlib.sha256(payload).hexdigest()}')


if __name__ == '__main__':
  main()
