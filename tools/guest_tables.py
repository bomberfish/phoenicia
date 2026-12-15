#!/usr/bin/env python3
"""
guest_tables.py -- read the wire tables out of a Discord libapp.so
(armeabi-v7a) and compare them with the host's.

Everything the host and the guest say to each other is numbered:

  * modules, methods ("Module.method"), events ("@event") and the field
    keys of call arguments and event bodies share one id space.  libapp.so
    holds it as a table of {name pointer, name length, id} records sorted
    by name.  Ids are append-only: a new build adds names, and so far no
    name has changed its id.
  * render props (the keys of view props in applyOps) are a second,
    positional table of {name pointer, name length}: the index is the key.

The host's numbers are fixed in its source (bridge.h, the K_* and PROP_*
defines, inline method numbers).  src/host/guest_ids_ref.inc holds the
names behind them, and src/host/guest_prop_names.inc plus guest_schema.h
the prop table; guest_check.c compares the loaded guest with both at every
launch.  This script does the same on the Mac, before a build is tried:

  guest_tables.py check <libapp.so>    compare with the host's tables
  guest_tables.py ref <libapp.so>      print guest_ids_ref.inc for it
"""
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
HOST = os.path.join(HERE, '..', 'src', 'host')
NAME = re.compile(rb'[A-Za-z0-9_$.:@-]+\Z')


class Elf:
    def __init__(self, path):
        self.d = open(path, 'rb').read()
        if self.d[:4] != b'\x7fELF' or self.d[4] != 1:
            sys.exit('%s: not a 32-bit ELF' % path)
        phoff, = struct.unpack_from('<I', self.d, 28)
        phnum, = struct.unpack_from('<H', self.d, 44)
        self.segs = []
        for i in range(phnum):
            t, off, va, _, fs, _, _, _ = struct.unpack_from('<8I', self.d, phoff + 32 * i)
            if t == 1:
                self.segs.append((off, va, fs))

    def va(self, off):
        for o, v, n in self.segs:
            if o <= off < o + n:
                return v + off - o
        return None

    def off(self, va):
        for o, v, n in self.segs:
            if v <= va < v + n:
                return o + va - v
        return None

    def name(self, ptr, ln):
        o = self.off(ptr)
        if o is None or not 0 < ln <= 96:
            return None
        s = self.d[o:o + ln]
        return s.decode() if NAME.match(s) else None

    def words(self):
        n = len(self.d) // 4
        return struct.unpack_from('<%dI' % n, self.d, 0)


def id_table(elf, w):
    """{name: id} from the record table, found by its Access / Access.signIn
    records ({ptr, 6, 1} then {ptr, 13, 64})."""
    for i in range(len(w) - 6):
        if w[i + 1] == 6 and w[i + 2] == 1 and w[i + 4] == 13 and w[i + 5] == 64 and \
           elf.name(w[i], 6) == 'Access' and elf.name(w[i + 3], 13) == 'Access.signIn':
            break
    else:
        sys.exit('no id table (Access / Access.signIn records) in this libapp.so')

    def rec(j):
        if j < 0 or j + 2 >= len(w) or w[j + 2] > 0xFFFF:
            return None
        n = elf.name(w[j], w[j + 1])
        return (n, w[j + 2]) if n else None
    while rec(i - 3):
        i -= 3
    out = []
    while rec(i):
        out.append(rec(i))
        i += 3
    return out


def prop_table(elf, w):
    """Prop names in key order, found by its first two entries."""
    for i in range(len(w) - 4):
        if w[i + 1] == 8 and w[i + 3] == 20 and elf.name(w[i], 8) == 'absolute' and \
           elf.name(w[i + 2], 20) == 'accessibilityActions':
            break
    else:
        sys.exit('no prop table (absolute, accessibilityActions) in this libapp.so')
    out = []
    while i + 1 < len(w):
        n = elf.name(w[i], w[i + 1])
        if not n:
            break
        out.append(n)
        i += 2
    return out


def host_ids():
    path = os.path.join(HOST, 'guest_ids_ref.inc')
    return {m.group(1): int(m.group(2))
            for m in re.finditer(r'\{ *"([^"]+)", *(\d+) *\}', open(path).read())}


def host_props():
    inc = open(os.path.join(HOST, 'guest_prop_names.inc')).read()
    sch = open(os.path.join(HOST, 'guest_schema.h')).read()
    body = sch.split('g_guest_prop_names[] = {')[1].split('};')[0]
    body = body.replace('#include "guest_prop_names.inc"', inc)
    body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
    return re.findall(r'"((?:[^"\\]|\\.)*)"', body)


def check(path):
    elf = Elf(path)
    w = elf.words()
    ids = dict(id_table(elf, w))
    props = prop_table(elf, w)
    ref = host_ids()
    hp = host_props()
    moved = sorted((n, ref[n], ids[n]) for n in ids if n in ref and ids[n] != ref[n])
    gone = sorted(n for n in ref if n not in ids)
    new = sorted(n for n in ids if n not in ref)
    renamed = [(i, hp[i], props[i]) for i in range(min(len(hp), len(props))) if hp[i] != props[i]]
    print('ids: %d names here, %d in the host\'s reference' % (len(ids), len(ref)))
    print('  renumbered (breaks the host): %d' % len(moved))
    for n, h, g in moved:
        print('    %-48s host %5d  here %5d' % (n, h, g))
    print('  in the host\'s reference, not here: %d' % len(gone))
    for n in gone:
        print('    %5d %s' % (ref[n], n))
    print('  here, not in the host\'s reference: %d' % len(new))
    for n in new:
        print('    %5d %s' % (ids[n], n))
    print('props: %d keys here, %d in the host' % (len(props), len(hp)))
    print('  renamed (breaks the host): %d' % len(renamed))
    for i, h, g in renamed:
        print('    %4d host %-28s here %s' % (i, h, g))
    if len(props) < len(hp):
        print('  the host knows %d keys this build lacks' % (len(hp) - len(props)))
    return 1 if moved or renamed else 0


def ref(path):
    elf = Elf(path)
    recs = sorted(id_table(elf, elf.words()), key=lambda r: r[0].encode())
    print('/* Generated by tools/guest_tables.py ref from a libapp.so: %d names. */' % len(recs))
    for n, i in recs:
        print('{ "%s", %d },' % (n, i))


if __name__ == '__main__':
    if len(sys.argv) != 3 or sys.argv[1] not in ('check', 'ref'):
        sys.exit(__doc__)
    sys.exit(check(sys.argv[2]) if sys.argv[1] == 'check' else ref(sys.argv[2]))
