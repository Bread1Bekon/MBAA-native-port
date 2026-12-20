#!/usr/bin/env python3
"""Code discovery for MBAA.exe: recursive-descent disassembly driven by the relocation table.

Produces build/analysis.pkl with:
  insns:     {addr: (size, bytes)}            every reachable instruction
  funcs:     {entry: sorted [block starts]}   functions (call targets, address-taken code, promoted shared blocks)
  labels:    set of jump targets
  jtables:   {table_addr: [targets]}          dword jump tables living in .text
  real_funcs: set of entries that are direct call targets or address-taken (vs promoted shared blocks)
"""
import sys, struct, pickle, collections
import capstone
from capstone import x86_const as X

EXE = sys.argv[1] if len(sys.argv) > 1 else 'game/MBAA.exe'
OUT = sys.argv[2] if len(sys.argv) > 2 else 'build/analysis.pkl'

data = open(EXE, 'rb').read()
pe = struct.unpack_from('<I', data, 0x3c)[0]
nsec = struct.unpack_from('<H', data, pe + 6)[0]
optsz = struct.unpack_from('<H', data, pe + 0x14)[0]
opt = pe + 0x18
ENTRY = struct.unpack_from('<I', data, opt + 0x10)[0]
BASE = struct.unpack_from('<I', data, opt + 0x1c)[0]
IMGSZ = struct.unpack_from('<I', data, opt + 0x38)[0]
image = bytearray(IMGSZ)
secs = []
for i in range(nsec):
    s = opt + optsz + 40 * i
    name = data[s:s + 8].rstrip(b'\0').decode()
    vsz, va, rsz, raw = struct.unpack_from('<IIII', data, s + 8)
    image[va:va + min(rsz, vsz)] = data[raw:raw + min(rsz, vsz)]
    secs.append((name, BASE + va, vsz))
TEXT0, TEXTSZ = [(a, s) for n, a, s in secs if n == '.text'][0]
TEXT1 = TEXT0 + TEXTSZ
def in_text(a): return TEXT0 <= a < TEXT1
def u32(a): return struct.unpack_from('<I', image, a - BASE)[0]

# relocations
relocs = set()
rva, rsz = struct.unpack_from('<II', data, opt + 0x60 + 8 * 5)
p = rva
while p < rva + rsz:
    page, blk = struct.unpack_from('<II', image, p)
    if blk == 0: break
    for j in range((blk - 8) // 2):
        e = struct.unpack_from('<H', image, p + 8 + 2 * j)[0]
        if e >> 12 == 3: relocs.add(BASE + page + (e & 0xfff))
    p += blk
text_relocs = sorted(r for r in relocs if in_text(r))

# Pre-mark jump tables: runs of >=2 consecutive relocated dwords in .text that all point into .text.
is_data = bytearray(TEXTSZ)          # 1 = known data byte inside .text
table_at = {}                        # start -> [targets]
trs = set(r for r in text_relocs if in_text(u32(r)))
for r in sorted(trs):
    if (r - 4) in trs: continue
    run = []
    q = r
    while q in trs: run.append(u32(q)); q += 4
    if len(run) >= 2:
        table_at[r] = run
        for k in range(r, q): is_data[k - TEXT0] = 1

md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.detail = True

insns = {}                 # addr -> (size, mnemonic)
covered = bytearray(TEXTSZ)  # 1 = start of insn, 2 = interior
call_targets = set(); code_ptrs = set(); labels = set()
jtables = {}               # table addr -> targets (tables actually referenced by an instruction)
jt_user = {}               # insn addr -> table addr (indirect jmp through table)
bytetabs = set()
problems = collections.Counter()
succs = {}                 # addr -> list of intra-procedural successor addrs (jumps/fallthrough)
term = {}                  # addr -> kind: 'ret','jmp','ijmp','call','icall', None

# seeds
work = [BASE + ENTRY]
code_ptrs.add(BASE + ENTRY)
for r in relocs:
    if not in_text(r):
        v = u32(r)
        if in_text(v) and not is_data[v - TEXT0]:
            code_ptrs.add(v); work.append(v)

def mark_table(t):
    """t is a dword table address in .text: register its targets as labels."""
    if t in jtables: return jtables[t]
    # find the pre-marked run containing t
    tg = []
    q = t
    if t not in trs:
        # hand-written asm (CRT memcpy/memmove) indexes tables from 1 or with negative indices:
        # take the pointer run just after the base and the one ending just before it
        b = t - 4
        while b in trs and in_text(u32(b)):
            tg.append(u32(b)); b -= 4
        for _ in range(4):
            if q in trs: break
            q += 4
    while q in trs and in_text(u32(q)):
        tg.append(u32(q)); q += 4
        if q in table_at: break   # an adjacent table starting exactly here belongs to another switch
    jtables[t] = tg
    for x in tg:
        labels.add(x); work.append(x)
    return tg

def decode_from(a):
    while True:
        if not in_text(a): problems['run_out_of_text'] += 1; return
        o = a - TEXT0
        if covered[o] == 1: return
        if covered[o] == 2: problems['overlap'] += 1; ovl.append(a); return
        if is_data[o]: problems['decode_into_table'] += 1; ovl.append(a); return
        code = bytes(image[a - BASE:a - BASE + 16])
        try:
            ins = next(md.disasm(code, a, 1))
        except StopIteration:
            problems['undecodable'] += 1; ovl.append(a); return
        n = ins.size
        if any(covered[o + k] for k in range(1, n)): problems['overlap_fwd'] += 1; ovl.append(a); return
        covered[o] = 1
        for k in range(1, n): covered[o + k] = 2
        insns[a] = (n, ins.mnemonic)
        # relocated fields inside the instruction
        enc = ins.encoding if hasattr(ins, 'encoding') else None
        disp_off, imm_off = ins.disp_offset, ins.imm_offset
        for k in range(1, n - 3):
            L = a + k
            if L in relocs:
                v = u32(L)
                if not in_text(v): continue
                if k == imm_off and not (disp_off and k == disp_off):
                    if is_data[v - TEXT0]: bytetabs.add(v)   # address of a table taken as immediate
                    else: code_ptrs.add(v); work.append(v)
                else:
                    # memory operand displacement pointing into .text: table data
                    if ins.id == X.X86_INS_JMP or v in table_at or (v in trs):
                        mark_table(v)
                        if ins.id == X.X86_INS_JMP: jt_user[a] = v
                    else:
                        bytetabs.add(v)
        g = ins.groups
        iid = ins.id
        nxt = a + n
        if iid == X.X86_INS_RET or iid == X.X86_INS_RETF or iid == X.X86_INS_IRETD:
            term[a] = 'ret'; succs[a] = []; return
        if iid == X.X86_INS_INT3 or iid == X.X86_INS_HLT or iid == X.X86_INS_UD2:
            term[a] = 'trap'; succs[a] = []; return
        if iid == X.X86_INS_JMP or iid == X.X86_INS_LJMP:
            op = ins.operands[0]
            if op.type == X.X86_OP_IMM:
                t = op.imm & 0xffffffff
                term[a] = 'jmp'; succs[a] = [t]; labels.add(t); work.append(t)
            else:
                term[a] = 'ijmp'; succs[a] = list(jtables.get(jt_user.get(a, -1), []))
            return
        if X.X86_GRP_JUMP in g or iid in (X.X86_INS_LOOP, X.X86_INS_LOOPE, X.X86_INS_LOOPNE, X.X86_INS_JECXZ, X.X86_INS_JCXZ):
            t = ins.operands[0].imm & 0xffffffff
            labels.add(t); work.append(t)
            succs[a] = [nxt, t]; term[a] = 'jcc'
            a = nxt; continue
        if iid == X.X86_INS_CALL:
            op = ins.operands[0]
            if op.type == X.X86_OP_IMM:
                t = op.imm & 0xffffffff
                if in_text(t): call_targets.add(t); work.append(t)
                else: problems['call_outside_text'] += 1
                term[a] = 'call'
            else:
                term[a] = 'icall'
        a = nxt

BAD_IDS = {X.X86_INS_IN, X.X86_INS_OUT, X.X86_INS_HLT, X.X86_INS_LCALL, X.X86_INS_LJMP, X.X86_INS_INT, X.X86_INS_IRETD,
           X.X86_INS_ARPL, X.X86_INS_BOUND, X.X86_INS_LES, X.X86_INS_LDS, X.X86_INS_AAA, X.X86_INS_AAS, X.X86_INS_DAA,
           X.X86_INS_DAS, X.X86_INS_SALC, X.X86_INS_INSB, X.X86_INS_INSD, X.X86_INS_OUTSB, X.X86_INS_OUTSD, X.X86_INS_INTO,
           X.X86_INS_RETF, X.X86_INS_CLI, X.X86_INS_STI, X.X86_INS_AAM, X.X86_INS_AAD}
def plausible_code(a):
    """Tentatively decode the straight-line run at a; reject data that merely sits in .text."""
    for _ in range(48):
        if not in_text(a) or is_data[a - TEXT0]: return False
        if covered[a - TEXT0] == 1: return True
        if covered[a - TEXT0] == 2: return False
        code = bytes(image[a - BASE:a - BASE + 16])
        if code[:2] == b'\0\0': return False
        try: ins = next(md.disasm(code, a, 1))
        except StopIteration: return False
        if ins.id in BAD_IDS: return False
        if ins.id in (X.X86_INS_RET, X.X86_INS_JMP, X.X86_INS_INT3): return True
        a += ins.size
    return True

ovl = []; rejected = []
validated = set()
while work:
    a = work.pop()
    if not in_text(a): continue
    if a in code_ptrs and a not in call_targets and a not in labels and a not in validated:
        if not plausible_code(a):
            rejected.append(a); code_ptrs.discard(a); continue
        validated.add(a)
    decode_from(a)
# a rejected address may later turn out to be a genuine call/jump target; those were decoded via their own seeds
print('rejected data-in-text seeds:', len(rejected), [hex(x) for x in sorted(rejected)[:12]])

# ---- partition into functions ------------------------------------------------------------------
entries = set(t for t in (call_targets | code_ptrs) if t in insns)
real_funcs = set(entries)
def fallthrough(a):
    n, _ = insns[a]
    k = term.get(a)
    if k in ('ret', 'trap', 'jmp', 'ijmp'): return None
    return a + n
changed = True; rounds = 0
while changed:
    changed = False; rounds += 1
    owner = {}
    for e in sorted(entries):
        stack = [e]
        while stack:
            b = stack.pop()
            if b not in insns: continue
            if b in owner:
                if owner[b] != e and b not in entries: entries.add(b); changed = True
                continue
            if b != e and b in entries: continue     # jump into another function = tail call
            a = b
            while True:
                if a in owner or a not in insns: break
                if a != e and a in entries: break     # fallthrough into another function entry
                owner[a] = e
                k = term.get(a)
                if k in ('jmp', 'jcc', 'ijmp'):
                    for t in succs[a]:
                        if k != 'jcc' or t != a + insns[a][0]: stack.append(t)
                f = fallthrough(a)
                if f is None: break
                a = f
            if a in owner and owner[a] != e and a not in entries and a in insns:
                entries.add(a); changed = True
    if rounds > 50: break
funcs = collections.defaultdict(list)
for a, e in owner.items(): funcs[e].append(a)
for e in funcs: funcs[e].sort()
orphans = [a for a in insns if a not in owner]

hist = collections.Counter(m for _, m in insns.values())
print(f'text {TEXT0:#x}-{TEXT1:#x}  relocs {len(relocs)} ({len(text_relocs)} in .text)')
print(f'instructions {len(insns)}  bytes covered {sum(1 for c in covered if c)}/{TEXTSZ} (+{sum(is_data)} table bytes)')
print(f'call targets {len(call_targets)}  code ptrs {len(code_ptrs)}  functions {len(funcs)} (real {len(real_funcs)}, promoted {len(funcs) - len(real_funcs & set(funcs))})  rounds {rounds}')
print(f'jump tables {len(jtables)} (premarked {len(table_at)})  byte tables {len(bytetabs)}  ijmp total {sum(1 for k in term.values() if k == "ijmp")} with table {len(jt_user)}  icall {sum(1 for k in term.values() if k == "icall")}')
print('problems', dict(problems), ' orphans', len(orphans))
print('problem addrs', [hex(x) for x in ovl[:40]])
print('mnemonics (%d distinct):' % len(hist))
print(' '.join(f'{m}:{c}' for m, c in hist.most_common()))
pickle.dump(dict(insns={a: n for a, (n, _) in insns.items()}, funcs=dict(funcs), labels=labels, jtables=jtables, jt_user=jt_user,
                 real_funcs=real_funcs & set(funcs), bytetabs=bytetabs, term=term, succs=succs, base=BASE, text=(TEXT0, TEXT1),
                 relocs=relocs, entry=BASE + ENTRY, imgsz=IMGSZ, image=bytes(image), call_targets=call_targets), open(OUT, 'wb'))
