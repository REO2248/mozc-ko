"""Download and normalize redistributable external Korean spacing corpora."""

import argparse
import bz2
import hashlib
from html import unescape
from html.parser import HTMLParser
from pathlib import Path
import re
import unicodedata
import urllib.request

SOURCES = {
    'tatoeba': {
        'url': 'https://downloads.tatoeba.org/exports/per_language/kor/kor_sentences.tsv.bz2',
        'sha256': 'e327fe5dcf0745b403af2696a6616709e94632f5ae2e515aff4481c448eb45cd',
        'license': 'CC BY 2.0 FR',
    },
    'constitution': {
        'url': 'https://www.ccourt.go.kr/site/kor/ex/bbs/View.do?bcIdx=985340&cbIdx=1147',
        'sha256': '1e1d19c6ee1ddf32b13df5f640e896d31ac1b02d9eee9d3c20c8a52425fd1eaa',
        'license': 'Korean Copyright Act article 7 (no copyright in statutes)',
    },
    'policy': {
        'url': 'https://www.korea.kr/news/policyNewsView.do?newsId=148959377',
        'sha256': '62915a2996bf501ce618bf8b2c354b1a7a6cb6544bd881b5da3befbf55725273',
        'license': '공공누리 제1유형 / Korean Copyright Act article 24-2',
    },
}


class TextParser(HTMLParser):
  def __init__(self):
    super().__init__()
    self.parts = []
    self.skip = 0

  def handle_starttag(self, tag, attrs):
    if tag in ('script', 'style', 'noscript'):
      self.skip += 1
    if tag in ('p', 'div', 'br', 'li', 'tr', 'h1', 'h2', 'h3', 'h4'):
      self.parts.append('\n')

  def handle_endtag(self, tag):
    if tag in ('script', 'style', 'noscript') and self.skip:
      self.skip -= 1
    if tag in ('p', 'div', 'li', 'tr', 'h1', 'h2', 'h3', 'h4'):
      self.parts.append('\n')

  def handle_data(self, data):
    if not self.skip:
      self.parts.append(data)


def html_text(data):
  parser = TextParser()
  parser.feed(data.decode('utf-8', errors='ignore'))
  return unescape(''.join(parser.parts))


def clean_lines(text, minimum=8, maximum=180):
  result = []
  seen = set()
  for line in text.splitlines():
    line = unicodedata.normalize('NFC', re.sub(r'\s+', ' ', line)).strip()
    for sentence in re.split(r'(?<=[.!?])\s+', line):
      hangul = sum('\uac00' <= char <= '\ud7a3' for char in sentence)
      if (minimum <= len(sentence) <= maximum and hangul >= 5 and
          re.search(r'[가-힣]', sentence) and sentence not in seen):
        seen.add(sentence)
        result.append(sentence)
  return result


def extract_tatoeba(data):
  rows = bz2.decompress(data).decode('utf-8').splitlines()
  return clean_lines('\n'.join(row.split('\t', 2)[2] for row in rows
                               if len(row.split('\t', 2)) == 3))


def extract_constitution(data):
  text = html_text(data)
  start = text.find('유구한 역사')
  end = text.find('헌법재판소는')
  if start < 0:
    raise ValueError('constitution content marker not found')
  return clean_lines(text[start:end if end > start else len(text)], minimum=10)


def extract_policy(data):
  text = html_text(data)
  start = text.find('디자인 자료를')
  end = text.find('정책기자단')
  if start < 0:
    raise ValueError('policy content marker not found')
  return clean_lines(text[start:end if end > start else len(text)], minimum=10)


EXTRACTORS = {
    'tatoeba': extract_tatoeba,
    'constitution': extract_constitution,
    'policy': extract_policy,
}


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('--output', type=Path, required=True)
  parser.add_argument('--cache', type=Path, default=Path('external-cache'))
  args = parser.parse_args()
  args.cache.mkdir(parents=True, exist_ok=True)
  args.output.mkdir(parents=True, exist_ok=True)
  manifest = []
  for name, source in SOURCES.items():
    suffix = '.bz2' if name == 'tatoeba' else '.html'
    cached = args.cache / (name + suffix)
    if not cached.exists():
      request = urllib.request.Request(source['url'], headers={'User-Agent': 'mozc-ko-corpus-builder'})
      cached.write_bytes(urllib.request.urlopen(request, timeout=60).read())
    data = cached.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if digest != source['sha256']:
      raise ValueError(f'{name} checksum mismatch: {digest}')
    lines = EXTRACTORS[name](data)
    (args.output / f'{name}.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')
    manifest.append(f'{name}\t{len(lines)}\t{source["license"]}\t{source["url"]}\t{digest}')
  (args.output / 'MANIFEST.tsv').write_text('\n'.join(manifest) + '\n', encoding='utf-8')
  print('\n'.join(manifest))


if __name__ == '__main__':
  main()
