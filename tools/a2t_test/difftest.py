#!/usr/bin/env python3
"""Differential test for src/shim/arm2thumb.c.

For every distinct ARM instruction word in a list (address, word) the
original is executed for one step in ARM state on Unicorn, the Thumb-2
translation is executed from the same random machine state, and the
resulting registers, flags, NEON state, PC/T-bit and memory writes are
compared.

  cc -shared -O1 -o liba2t.dylib ../../src/shim/arm2thumb.c
  python difftest.py <libapp.so> <insns.bin> [--limit N] [--seed S] [--only hexword]

insns.bin: little-endian (u32 vaddr, u32 word) pairs.
"""
import ctypes, struct, sys, random, os, collections, argparse
from unicorn import *
from unicorn.arm_const import *
from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB

ap = argparse.ArgumentParser()
ap.add_argument('so'); ap.add_argument('insns')
ap.add_argument('--limit', type=int, default=0)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--only', default='')
ap.add_argument('--reps', type=int, default=1)
ap.add_argument('--shard', default='', help='i/n: every n-th distinct word starting at i')
ap.add_argument('--lib', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), 'liba2t.dylib'))
ap.add_argument('-v', action='store_true')
args = ap.parse_args()

lib = ctypes.CDLL(args.lib)
lib.a2t_translate_insn.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32,
                                   ctypes.c_char_p, ctypes.POINTER(ctypes.c_int)]
BASE = 0x10000000
SNIP = 0x70000000
STACK = 0x60000000

def load_segments(path):
    d = open(path, 'rb').read()
    phoff, = struct.unpack_from('<I', d, 0x1c)
    phentsize, phnum = struct.unpack_from('<HH', d, 0x2a)
    segs = []
    for i in range(phnum):
        t, off, va, pa, fsz, msz, fl, al = struct.unpack_from('<8I', d, phoff + i * phentsize)
        if t == 1: segs.append((va, d[off:off + fsz], msz))
    return segs

uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
mapped = set()
def map_page(p):
    if p in mapped: return
    uc.mem_map(p, 0x1000)
    r = random.Random(p)
    uc.mem_write(p, bytes(r.getrandbits(8) for _ in range(0x1000)))
    mapped.add(p)

segs = load_segments(args.so)
hi = max(va + msz for va, _, msz in segs)
size = (hi + 0xFFF) & ~0xFFF
uc.mem_map(BASE, size)
for p in range(BASE, BASE + size, 0x1000): mapped.add(p)
for va, data, msz in segs: uc.mem_write(BASE + va, data)
uc.mem_map(SNIP, 0x1000); mapped.add(SNIP)
for p in range(STACK, STACK + 0x10000, 0x1000): map_page(p)

# enable VFP/NEON
uc.reg_write(UC_ARM_REG_C1_C0_2, uc.reg_read(UC_ARM_REG_C1_C0_2) | (0xF << 20))
uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)

writes = {}      # addr -> original byte
late = {}        # writes after the snippet was left (undone, not compared)
pending = {}
def snapshot_writes():
    # values are not committed yet for the write in progress, so only record addresses here
    return dict(writes)
def hook_unmapped(u, access, addr, sz, val, ud):
    try:
        for p in range(addr & ~0xFFF, ((addr + sz - 1) & ~0xFFF) + 0x1000, 0x1000):
            if p >= 0x100000000: return False
            map_page(p)
        return True
    except UcError:
        return False
def hook_write(u, access, addr, sz, val, ud):
    for i in range(sz):
        a = (addr + i) & 0xFFFFFFFF
        if a not in writes:
            try:
                map_page(a & ~0xFFF)
                writes[a] = bytes(u.mem_read(a, 1))
            except UcError: pass
snip_lo = snip_hi = 0
captured = None
def hook_code(u, addr, sz, ud):
    global captured
    if captured is None and not (snip_lo <= addr < snip_hi):
        # leaving the snippet: capture the state before anything else runs
        st = get_state(); st['pc'] = addr
        captured = (st, snapshot_writes())
        u.emu_stop()
uc.hook_add(UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED | UC_HOOK_MEM_FETCH_UNMAPPED, hook_unmapped)
uc.hook_add(UC_HOOK_MEM_WRITE, hook_write)
hcode = None

GP = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5,
      UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11,
      UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR]
DREG = [UC_ARM_REG_D0 + i for i in range(32)]

def set_state(st):
    uc.reg_write(UC_ARM_REG_CPSR, st['cpsr'])
    for r, v in zip(GP, st['gp']): uc.reg_write(r, v)
    for r, v in zip(DREG, st['d']): uc.reg_write(r, v)
    uc.reg_write(UC_ARM_REG_FPSCR, st['fpscr'])
    uc.reg_write(UC_ARM_REG_CPSR, st['cpsr'])

def get_state():
    cpsr = uc.reg_read(UC_ARM_REG_CPSR)
    return {'gp': [uc.reg_read(r) for r in GP], 'd': [uc.reg_read(r) for r in DREG],
            'fpscr': uc.reg_read(UC_ARM_REG_FPSCR), 'cpsr': cpsr & 0xF80F0020,
            'pc': uc.reg_read(UC_ARM_REG_PC)}

def collect_and_undo():
    final = {}
    for a, old in writes.items():
        final[a] = bytes(uc.mem_read(a, 1))
        uc.mem_write(a, old)
    writes.clear()
    return final

def rand_state(rng, w):
    gp = []
    for i in range(13):
        k = rng.random()
        if k < 0.15: gp.append(rng.choice([0, 1, 2, 4, 31, 32, 33, 0xFF, 0x80000000, 0xFFFFFFFF, 0x7FFFFFFF]))
        elif k < 0.5: gp.append((0x40000000 + rng.getrandbits(20)) & ~3)   # plausible pointer
        else: gp.append(rng.getrandbits(32))
    gp.append(STACK + 0x8000)                       # sp
    gp.append(rng.getrandbits(32))                  # lr
    return {'gp': gp, 'd': [rng.getrandbits(64) for _ in range(32)],
            'fpscr': 0, 'cpsr': 0x10 | (rng.getrandbits(4) << 28) | (rng.getrandbits(4) << 16)}

def run_orig(addr, st):
    set_state(st)
    try:
        uc.emu_start(addr, 0xFFFFFFF0, count=1)
    except UcError as e:
        collect_and_undo()
        return None, str(e)
    s = get_state()
    return (s, collect_and_undo()), None

def run_snip(code, st):
    uc.mem_write(SNIP, code)
    uc.ctl_remove_cache(SNIP, SNIP + 0x1000)
    lo, hi = SNIP, SNIP + len(code)
    set_state(st)
    pc = SNIP | 1
    for step in range(64):
        try:
            uc.emu_start(pc, 0xFFFFFFF0, count=1)
        except UcError as e:
            collect_and_undo()
            return None, str(e)
        npc = uc.reg_read(UC_ARM_REG_PC)
        thumb = (uc.reg_read(UC_ARM_REG_CPSR) >> 5) & 1
        if not (lo <= npc < hi) or not thumb:
            s = get_state()
            return (s, collect_and_undo()), None
        pc = npc | 1
    collect_and_undo()
    return None, 'snippet did not leave'

mdA = Cs(CS_ARCH_ARM, CS_MODE_ARM); mdT = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
def dis(md, code, addr):
    return '; '.join('%s %s' % (i.mnemonic, i.op_str) for i in md.disasm(code, addr))

def compare(o, t, st):
    (so, mo), (ts, mt) = o, t
    diffs = []
    for i in range(15):
        if so['gp'][i] != ts['gp'][i]: diffs.append('r%d %08x != %08x' % (i, so['gp'][i], ts['gp'][i]))
    if so['pc'] != ts['pc']: diffs.append('pc %08x != %08x' % (so['pc'], ts['pc']))
    if so['cpsr'] != ts['cpsr']: diffs.append('cpsr %08x != %08x' % (so['cpsr'], ts['cpsr']))
    if so['fpscr'] != ts['fpscr']: diffs.append('fpscr %08x != %08x' % (so['fpscr'], ts['fpscr']))
    for i in range(32):
        if so['d'][i] != ts['d'][i]: diffs.append('d%d' % i)
    sp_lo = min(st['gp'][13], so['gp'][13])
    for a in set(mo) | set(mt):
        if mo.get(a) != mt.get(a):
            if a not in mo and sp_lo - 140 <= a < sp_lo: continue      # translator scratch below sp
            diffs.append('mem[%08x] %s != %s' % (a, mo.get(a), mt.get(a)))
            if len(diffs) > 8: break
    return diffs

d = open(args.insns, 'rb').read()
seen = {}
for i in range(0, len(d), 8):
    va, w = struct.unpack_from('<II', d, i)
    if w not in seen: seen[w] = va
items = sorted(seen.items(), key=lambda kv: kv[1])
if args.only:
    ow = int(args.only, 16); items = [(w, va) for w, va in items if w == ow]
if args.shard:
    si, sn = map(int, args.shard.split('/')); items = items[si::sn]
if args.limit: 
    random.Random(args.seed).shuffle(items); items = items[:args.limit]
print('distinct words:', len(items))

rng = random.Random(args.seed)
out = ctypes.create_string_buffer(256)
fl = ctypes.c_int(0)
stats = collections.Counter(); fails = collections.defaultdict(list); unsup = collections.defaultdict(list)
for w, va in items:
    addr = BASE + va
    n = lib.a2t_translate_insn(addr, w, SNIP, out, ctypes.byref(fl))
    code = out.raw[:n]
    mn = dis(mdA, struct.pack('<I', w), addr)
    key = mn.split(' ')[0] if mn else '<undecoded>'
    if fl.value & 2:
        stats['unsupported'] += 1; unsup[key].append((va, w, mn)); continue
    ok = True
    for rep in range(args.reps):
        st = rand_state(rng, w)
        o, err = run_orig(addr, st)
        if o is None:
            stats['orig_fault'] += 1; break
        t, err = run_snip(code, st)
        if t is None:
            stats['FAIL'] += 1; ok = False
            fails[key].append((va, w, mn, dis(mdT, code, SNIP), ['snippet fault: ' + err])); break
        df = compare(o, t, st)
        if df:
            stats['FAIL'] += 1; ok = False
            fails[key].append((va, w, mn, dis(mdT, code, SNIP), df)); break
    else:
        stats['ok'] += 1
    if args.v: print('%08x %08x %-40s %s' % (va, w, mn, dis(mdT, code, SNIP)))

print(dict(stats))
print('--- unsupported by mnemonic ---')
for k, v in sorted(unsup.items(), key=lambda kv: -len(kv[1])):
    print('%5d %-12s %s' % (len(v), k, ' | '.join('%x:%08x %s' % e for e in v[:3])))
print('--- failures by mnemonic ---')
for k, v in sorted(fails.items(), key=lambda kv: -len(kv[1])):
    print('%5d %s' % (len(v), k))
    for va, w, mn, tm, df in v[:3]:
        print('      %x:%08x %s\n        => %s\n        %s' % (va, w, mn, tm, '; '.join(df[:5])))
