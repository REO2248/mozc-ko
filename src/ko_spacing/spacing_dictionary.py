"""Compact hashed dictionary lookup shared by spacing training and evaluation."""

import bisect
import struct

MAGIC = b'KSD1'
MAX_SYLLABLES = 8
NOUN = 1
STEM = 2
PARTICLE = 4
ENDING = 8
DEPENDENT = 16
COUNTER = 32
AFFIX = 64
FUNCTION = PARTICLE | ENDING
ENTRY_SIZE = 10


def fnv1a(text):
  value = 0xcbf29ce484222325
  for byte in text.encode('utf-8'):
    value = ((value ^ byte) * 0x100000001b3) & 0xffffffffffffffff
  return value


class Dictionary:
  def __init__(self, data):
    if len(data) < 8 or data[:4] != MAGIC:
      raise ValueError('Invalid spacing dictionary')
    count = struct.unpack('<I', data[4:8])[0]
    if len(data) != 8 + count * ENTRY_SIZE:
      raise ValueError('Invalid spacing dictionary length')
    self.entries = [struct.unpack_from('<QBB', data, 8 + i * ENTRY_SIZE)
                    for i in range(count)]
    self.keys = [entry[0] for entry in self.entries]

  def find(self, text):
    key = fnv1a(text)
    index = bisect.bisect_left(self.keys, key)
    if index < len(self.keys) and self.keys[index] == key:
      _, mask, length = self.entries[index]
      return mask, length
    return 0, 0

  def ending_at(self, text, offset):
    for length in range(min(MAX_SYLLABLES, offset), 0, -1):
      mask, found = self.find(text[offset - length:offset])
      if found == length:
        return mask, length
    return 0, 0

  def starting_at(self, text, offset):
    for length in range(min(MAX_SYLLABLES, len(text) - offset), 0, -1):
      mask, found = self.find(text[offset:offset + length])
      if found == length:
        return mask, length
    return 0, 0
