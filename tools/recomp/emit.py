#!/usr/bin/env python3
"""Static x86 -> C translator. Reads build/analysis.pkl (from analyze.py) and writes gen/*.c.

Model: every guest function becomes `void f_<addr>(CPU *restrict c)`. All registers/flags live in the
CPU struct; guest memory is a flat block at c->base. The guest stack is kept faithful (return addresses
are pushed), and host control flow mirrors guest call/ret. Flags are only computed where a backward
liveness analysis says they are consumed.
"""
import sys, os, pickle, collections
import capstone
from capstone import x86_const as X

A = pickle.load(open(sys.argv[1] if len(sys.argv) > 1 else 'build/analysis.pkl', 'rb'))
OUTDIR = sys.argv[2] if len(sys.argv) > 2 else 'gen'
NCHUNK = 48
BASE, image = A['base'], A['image']
insn_len, funcs, jtables, jt_user = A['insns'], A['funcs'], A['jtables'], A['jt_user']
call_targets, term_kind = A['call_targets'], A['term']
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); md.detail = True

CF, PF, AF, ZF, SF, OF = 1, 2, 4, 8, 16, 32
ALL = 63
COND = {
    'o': (OF, 'c->of'), 'no': (OF, '!c->of'), 'b': (CF, 'c->cf'), 'ae': (CF, '!c->cf'),
    'e': (ZF, 'c->zf'), 'ne': (ZF, '!c->zf'), 'be': (CF | ZF, '(c->cf|c->zf)'), 'a': (CF | ZF, '!(c->cf|c->zf)'),
    's': (SF, 'c->sf'), 'ns': (SF, '!c->sf'), 'p': (PF, 'c->pf'), 'np': (PF, '!c->pf'),
    'l': (SF | OF, '(c->sf!=c->of)'), 'ge': (SF | OF, '(c->sf==c->of)'),
    'le': (ZF | SF | OF, '(c->zf|(c->sf!=c->of))'), 'g': (ZF | SF | OF, '!(c->zf|(c->sf!=c->of))'),
}
REGC = {}
for n in ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi', 'ax', 'cx', 'dx', 'bx', 'sp', 'bp', 'si', 'di',
          'al', 'cl', 'dl', 'bl', 'ah', 'ch', 'dh', 'bh']:
    REGC[n] = n.upper()
MASK = {1: 0xff, 2: 0xffff, 4: 0xffffffff}
unimpl = collections.Counter()

class Unsupported(Exception): pass

class Op:
    def __init__(s, ins, op, idx):
        s.t, s.size, s.idx = op.type, op.size, idx
        s.xmm = None
        if s.t == X.X86_OP_REG:
            s.name = ins.reg_name(op.reg)
            if s.name.startswith('xmm'): s.xmm = int(s.name[3:])
            elif s.name.startswith('st'): pass      # x87 stack register: handled from the modrm byte
            elif s.name not in REGC: raise Unsupported('reg ' + s.name)
        elif s.t == X.X86_OP_IMM:
            s.imm = op.imm
        elif s.t == X.X86_OP_MEM:
            m = op.mem; parts = []
            if ins.addr_size != 4: raise Unsupported('addr16')
            if m.base: parts.append(REGC[ins.reg_name(m.base)])
            if m.index: parts.append(REGC[ins.reg_name(m.index)] + (f'*{m.scale}' if m.scale != 1 else ''))
            if m.disp or not parts: parts.append(f'{m.disp & 0xffffffff:#x}u')
            if m.segment == X.X86_REG_FS: parts.append('c->fs_base')
            elif m.segment not in (0, X.X86_REG_DS, X.X86_REG_SS, X.X86_REG_ES, X.X86_REG_CS): raise Unsupported('segment')
            s.ea = ' + '.join(parts); s.tmp = f'ea{idx}'
    @property
    def ismem(s): return s.t == X.X86_OP_MEM
    @property
    def isimm(s): return s.t == X.X86_OP_IMM
    def pre(s): return f'u32 {s.tmp} = {s.ea}; ' if s.ismem else ''
    def ld(s, size=None):
        size = size or s.size
        if s.t == X.X86_OP_REG: return REGC[s.name]
        if s.isimm: return f'{s.imm & MASK[size]:#x}u'
        return f'M{size * 8}({s.tmp})'
    def st(s, v, size=None):
        size = size or s.size
        if s.t == X.X86_OP_REG: return f'{REGC[s.name]} = {v}; '
        return f'M{size * 8}({s.tmp}) = {v}; '
    # SSE views
    def xfull(s): return f'X({s.xmm})' if s.xmm is not None else f'MX({s.tmp})'
    def xs(s, fld):
        if s.xmm is not None: return f'X({s.xmm}).{fld}[0]'
        return {'f': 'MF32', 'pd': 'MF64', 'd': 'M32', 'q': 'M64', 'sd': '(i32)M32'}[fld] + f'({s.tmp})'

def szp(need, r, bits):
    o = ''
    if need & ZF: o += f'c->zf = {r} == 0; '
    if need & SF: o += f'c->sf = ({r} >> {bits - 1}) & 1; '
    if need & PF: o += f'c->pf = PAR({r}); '
    return o

# ---- flag behaviour per instruction: (use, kill, cap) -------------------------------------------------
def cc_of(mn, prefix):
    return COND.get(mn[len(prefix):])
FLAG_TAB = {}
for m in ('add', 'sub', 'cmp', 'and', 'or', 'xor', 'test', 'neg', 'xadd', 'comiss', 'ucomiss', 'comisd', 'ucomisd', 'popfd'):
    FLAG_TAB[m] = (0, ALL, ALL)
FLAG_TAB['lock xadd'] = (0, ALL, ALL)
for m in ('adc', 'sbb'): FLAG_TAB[m] = (CF, ALL, ALL)
for m in ('inc', 'dec'): FLAG_TAB[m] = (0, ALL & ~CF, ALL & ~CF)
for m in ('mul', 'imul'): FLAG_TAB[m] = (0, ALL, CF | OF)
for m in ('div', 'idiv', 'call'): FLAG_TAB[m] = (0, ALL, 0)
for m in ('bsf', 'bsr'): FLAG_TAB[m] = (0, ALL, ZF)
FLAG_TAB['bt'] = (0, CF, CF)
FLAG_TAB['lahf'] = (SF | ZF | AF | PF | CF, 0, 0)
FLAG_TAB['sahf'] = (0, SF | ZF | AF | PF | CF, SF | ZF | AF | PF | CF)
FLAG_TAB['pushfd'] = (ALL, 0, 0)
for m in ('rcl', 'rcr'): FLAG_TAB[m] = (CF | OF, 0, 0)
for m in ('shld', 'shrd'): FLAG_TAB[m] = (ALL, 0, 0)
for m in ('cmpsb', 'cmpsw', 'scasb', 'scasw', 'scasd'): FLAG_TAB[m] = (0, ALL, 0)
for m in ('stc', 'clc'): FLAG_TAB[m] = (0, CF, CF)
FLAG_TAB['cmc'] = (CF, 0, CF)

def flag_info(ins):
    mn = ins.mnemonic
    if mn in FLAG_TAB: return FLAG_TAB[mn]
    if mn.startswith('rep'):
        base = mn.split()[-1]
        if base[:4] in ('cmps', 'scas'): return (ALL, 0, 0)
        return (0, 0, 0)
    if mn == 'cmpsd' and ins.operands and ins.operands[0].type == X.X86_OP_MEM: return (0, ALL, 0)
    if mn in ('shl', 'sal', 'shr', 'sar', 'rol', 'ror'):
        fl = (CF | OF) if mn in ('rol', 'ror') else ALL
        ops = ins.operands
        if len(ops) == 2 and ops[1].type == X.X86_OP_IMM:
            return (0, fl, fl) if (ops[1].imm & 31) else (0, 0, 0)
        if len(ops) == 1: return (0, fl, fl)       # shift by 1
        return (fl, 0, fl)
    if mn[0] == 'j' and mn != 'jmp':
        cc = cc_of(mn, 'j')
        if cc: return (cc[0], 0, 0)
    if mn.startswith('set'):
        cc = cc_of(mn, 'set')
        if cc: return (cc[0], 0, 0)
    if mn.startswith('cmov'):
        cc = cc_of(mn, 'cmov')
        if cc: return (cc[0], 0, 0)
    return (0, 0, 0)

# ---- element-wise SSE templates: mnemonic -> (field, count, expr) ---------------------------------------
PACKED = {
    'paddb': ('b', 16, 'd.b[i] + s.b[i]'), 'paddw': ('w', 8, 'd.w[i] + s.w[i]'), 'paddd': ('d', 4, 'd.d[i] + s.d[i]'),
    'paddq': ('q', 2, 'd.q[i] + s.q[i]'), 'psubd': ('d', 4, 'd.d[i] - s.d[i]'), 'psubq': ('q', 2, 'd.q[i] - s.q[i]'),
    'psubb': ('b', 16, 'd.b[i] - s.b[i]'), 'psubw': ('w', 8, 'd.w[i] - s.w[i]'),
    'pcmpeqb': ('b', 16, 'd.b[i] == s.b[i] ? 0xff : 0'), 'pcmpeqw': ('w', 8, 'd.w[i] == s.w[i] ? 0xffff : 0'),
    'pcmpeqd': ('d', 4, 'd.d[i] == s.d[i] ? 0xffffffffu : 0'), 'pcmpgtd': ('d', 4, 'd.sd[i] > s.sd[i] ? 0xffffffffu : 0'),
    'pmaxsw': ('sw', 8, 'd.sw[i] > s.sw[i] ? d.sw[i] : s.sw[i]'),
    'pand': ('q', 2, 'd.q[i] & s.q[i]'), 'andpd': ('q', 2, 'd.q[i] & s.q[i]'), 'andps': ('q', 2, 'd.q[i] & s.q[i]'),
    'pandn': ('q', 2, '~d.q[i] & s.q[i]'), 'andnpd': ('q', 2, '~d.q[i] & s.q[i]'), 'andnps': ('q', 2, '~d.q[i] & s.q[i]'),
    'por': ('q', 2, 'd.q[i] | s.q[i]'), 'orpd': ('q', 2, 'd.q[i] | s.q[i]'), 'orps': ('q', 2, 'd.q[i] | s.q[i]'),
    'pxor': ('q', 2, 'd.q[i] ^ s.q[i]'), 'xorpd': ('q', 2, 'd.q[i] ^ s.q[i]'), 'xorps': ('q', 2, 'd.q[i] ^ s.q[i]'),
    'addpd': ('pd', 2, 'd.pd[i] + s.pd[i]'), 'subpd': ('pd', 2, 'd.pd[i] - s.pd[i]'), 'mulpd': ('pd', 2, 'd.pd[i] * s.pd[i]'),
    'divpd': ('pd', 2, 'd.pd[i] / s.pd[i]'),
    'addps': ('f', 4, 'd.f[i] + s.f[i]'), 'subps': ('f', 4, 'd.f[i] - s.f[i]'), 'mulps': ('f', 4, 'd.f[i] * s.f[i]'),
    'divps': ('f', 4, 'd.f[i] / s.f[i]'),
    'cvtdq2ps': ('f', 4, '(float)s.sd[i]'),
}
SCALAR = {   # mnemonic -> (field, C operator)
    'addss': ('f', '+'), 'subss': ('f', '-'), 'mulss': ('f', '*'), 'divss': ('f', '/'),
    'addsd': ('pd', '+'), 'subsd': ('pd', '-'), 'mulsd': ('pd', '*'), 'divsd': ('pd', '/'),
}
CMPPRED = {'eq': 'a == b', 'lt': 'a < b', 'le': 'a <= b', 'unord': '(a != a || b != b)', 'neq': '!(a == b)',
           'nlt': '!(a < b)', 'nle': '!(a <= b)', 'ord': '!(a != a || b != b)'}

class FuncEmitter:
    def __init__(s, entry):
        s.entry = entry
        s.addrs = funcs[entry]
        s.owned = set(s.addrs)
        s.ins = {}
        for a in s.addrs:
            n = insn_len[a]
            s.ins[a] = next(md.disasm(bytes(image[a - BASE:a - BASE + n]), a, 1))
        s.targets = set()

    # -- control-flow helpers
    def succs(s, a):
        """(list of in-function successors, flags live when leaving the function from here)"""
        ins = s.ins[a]; k = term_kind.get(a); n = ins.size; out = []; ext = 0
        def add(t):
            nonlocal ext
            if t in s.owned: out.append(t)
            elif t not in call_targets: ext = ALL       # shared/address-taken block: flags may be consumed
        if k in ('ret', 'trap'): return [], 0
        if k == 'jmp': add(ins.operands[0].imm & 0xffffffff); return out, ext
        if k == 'ijmp':
            for t in jtables.get(jt_user.get(a, -1), []): add(t)
            return out, ext
        if k == 'jcc': add(ins.operands[0].imm & 0xffffffff)
        add(a + n)
        return out, ext

    def liveness(s):
        info = {a: flag_info(s.ins[a]) for a in s.addrs}
        sx = {a: s.succs(a) for a in s.addrs}
        live_in = {a: 0 for a in s.addrs}; live_out = {a: 0 for a in s.addrs}
        changed = True
        while changed:
            changed = False
            for a in reversed(s.addrs):
                su, ext = sx[a]; lo = ext
                for t in su: lo |= live_in[t]
                use, kill, _ = info[a]
                li = (lo & ~kill) | use
                if lo != live_out[a] or li != live_in[a]:
                    live_out[a], live_in[a] = lo, li; changed = True
        s.need = {a: info[a][2] & live_out[a] for a in s.addrs}
        for a in s.addrs:
            for t in sx[a][0]:
                if t != a + s.ins[a].size or term_kind.get(a) in ('jmp', 'ijmp'): s.targets.add(t)

    def goto(s, t):
        if t in s.owned: return f'goto L_{t:x};'
        if t in funcs: return f'{{ f_{t:x}(c); return; }}'
        return f'cpu_trap(c, {t:#x}u, "jump to unknown code");'

    # -- emission
    def emit(s):
        s.liveness()
        out = [f'void f_{s.entry:x}(CPU *restrict c) {{', '    u8 *const mem = c->base; (void)mem;', f'    TR({s.entry:#x}u);']
        if s.addrs[0] != s.entry: out.append(f'    goto L_{s.entry:x};'); s.targets.add(s.entry)
        for a in s.addrs:
            ins = s.ins[a]
            if a in s.targets: out.append(f'L_{a:x}:;')
            try:
                body = s.one(ins, s.need[a])
            except Unsupported as e:
                unimpl[f'{ins.mnemonic} [{e}]'] += 1
                body = f'cpu_trap(c, {a:#x}u, "unimplemented: {ins.mnemonic} {ins.op_str}");'
            out.append(f'    {{ {body} }} // {a:x} {ins.mnemonic} {ins.op_str}')
            k = term_kind.get(a)
            if k not in ('ret', 'trap', 'jmp', 'ijmp') and (a + ins.size) not in s.owned:
                out.append('    ' + s.goto(a + ins.size))
        out.append('}\n')
        return '\n'.join(out)

    def one(s, ins, need):
        mn = ins.mnemonic; a = ins.address
        o = [Op(ins, op, i) for i, op in enumerate(ins.operands)]
        pre = ''.join(x.pre() for x in o)
        rep = 0
        if mn.startswith('rep'):
            rep = 2 if mn.startswith('repne') else 1
            mn = mn.split()[-1]
        if mn.startswith('lock '): mn = mn[5:]
        if mn in ('nop', 'wait', 'pause'): return ''
        if 0xd8 <= ins.opcode[0] <= 0xdf and (mn[0] == 'f'): return pre + s.x87(ins, o)

        # ---- control flow
        if mn == 'call':
            ret = a + ins.size
            if o[0].isimm:
                t = o[0].imm & 0xffffffff
                if t == ret: return f'ESP -= 4; M32(ESP) = {ret:#x}u;'
                if t not in funcs: return f'cpu_trap(c, {a:#x}u, "call to unknown code");'
                return f'ESP -= 4; M32(ESP) = {ret:#x}u; f_{t:x}(c);'
            return pre + f'u32 t = {o[0].ld()}; ESP -= 4; M32(ESP) = {ret:#x}u; call_indirect(c, t);'
        if mn == 'ret':
            n = (o[0].imm & 0xffff) if o else 0
            return f'ESP += {4 + n}; return;'
        if mn == 'jmp':
            if o[0].isimm: return s.goto(o[0].imm & 0xffffffff)
            body = pre + f'u32 t = {o[0].ld()}; '
            tab = jt_user.get(a)
            if tab is not None:
                cases = ''.join(f'case {t:#x}u: {s.goto(t)} ' for t in sorted(set(jtables[tab])))
                return body + f'switch (t) {{ {cases}default: cpu_trap(c, {a:#x}u, "bad jump table target"); }}'
            return body + 'call_indirect(c, t); return;'       # indirect tail call (import thunks, vtable thunks)
        if mn[0] == 'j':
            cc = cc_of(mn, 'j')
            if cc: return f'if ({cc[1]}) {s.goto(o[0].imm & 0xffffffff)}'
            raise Unsupported('jump')
        if mn in ('int3', 'ud2', 'hlt', 'int'): return f'cpu_trap(c, {a:#x}u, "{mn} {ins.op_str}");'

        # ---- data movement
        if mn == 'mov':
            return pre + o[0].st(o[1].ld(o[0].size))
        if mn in ('movzx', 'movsx'):
            d, r = o; v = r.ld()
            if mn == 'movsx': v = f'(i{d.size * 8})(i{r.size * 8}){v}'
            return pre + d.st(f'(u{d.size * 8}){v}')
        if mn == 'lea': return o[0].st(f'(u{o[0].size * 8})({o[1].ea})')
        if mn == 'push':
            if o[0].size == 2 and not o[0].isimm: raise Unsupported('push16')
            return pre + f'u32 v = {o[0].ld(4)}; ESP -= 4; M32(ESP) = v;'
        if mn == 'pop':
            if o[0].size != 4: raise Unsupported('pop16')
            if o[0].ismem: return f'u32 v = M32(ESP); ESP += 4; u32 ea0 = {o[0].ea}; M32(ea0) = v;'
            return f'u32 v = M32(ESP); ESP += 4; {o[0].st("v")}'
        if mn == 'leave': return 'ESP = EBP; EBP = M32(ESP); ESP += 4;'
        if mn == 'xchg':
            d, r = o; T = f'u{d.size * 8}'
            if d.ismem or r.ismem:
                m, g = (d, r) if d.ismem else (r, d)
                return pre + f'{g.st(f"__atomic_exchange_n(({T} *)(mem + {m.tmp}), {g.ld()}, __ATOMIC_SEQ_CST)")}'
            return f'{T} t = {d.ld()}; {d.st(r.ld())}{r.st("t")}'
        if mn == 'xadd':
            d, r = o; bits = d.size * 8; T = f'u{bits}'
            if d.ismem: body = pre + f'{T} b = {r.ld()}, a = __atomic_fetch_add(({T} *)(mem + {d.tmp}), b, __ATOMIC_SEQ_CST), r = a + b; {r.st("a")}'
            else: body = f'{T} a = {d.ld()}, b = {r.ld()}, r = a + b; {r.st("a")}{d.st("r")}'
            return body + s.addflags(need, bits)
        if mn in ('cdq',): return 'EDX = (u32)((i32)EAX >> 31);'
        if mn == 'cwde': return 'EAX = (u32)(i32)(i16)AX;'
        if mn == 'cbw': return 'AX = (u16)(i16)(i8)AL;'
        if mn == 'cwd': return 'DX = (u16)((i16)AX >> 15);'
        if mn.startswith('set'):
            cc = cc_of(mn, 'set')
            if cc: return pre + o[0].st(f'({cc[1]}) ? 1 : 0')
        if mn.startswith('cmov'):
            cc = cc_of(mn, 'cmov')
            if cc: return pre + f'if ({cc[1]}) {o[0].st(o[1].ld())}'

        # ---- arithmetic / logic
        if mn in ('add', 'adc', 'sub', 'sbb', 'cmp', 'and', 'or', 'xor', 'test'):
            d, r = o; bits = d.size * 8; T = f'u{bits}'
            body = pre + f'{T} a = {d.ld()}, b = ({T}){r.ld(d.size)}, r; '
            if mn == 'add': body += 'r = a + b; ' + s.addflags(need, bits)
            elif mn == 'adc':
                body += 'u8 ci = c->cf; r = a + b + ci; ' + s.addflags(need & ~CF, bits)
                if need & CF: body += f'c->cf = (u8)((((u64)a + b + ci) >> {bits}) & 1); '
            elif mn in ('sub', 'cmp'): body += 'r = a - b; ' + s.subflags(need, bits)
            elif mn == 'sbb':
                body += 'u8 ci = c->cf; r = a - b - ci; ' + s.subflags(need & ~CF, bits)
                if need & CF: body += 'c->cf = (u64)a < (u64)b + ci; '
            else:
                body += {'and': 'r = a & b; ', 'test': 'r = a & b; ', 'or': 'r = a | b; ', 'xor': 'r = a ^ b; '}[mn]
                if need & CF: body += 'c->cf = 0; '
                if need & OF: body += 'c->of = 0; '
                if need & AF: body += 'c->af = 0; '
                body += szp(need, 'r', bits)
            if mn not in ('cmp', 'test'): body += d.st('r')
            return body
        if mn in ('inc', 'dec'):
            d = o[0]; bits = d.size * 8; T = f'u{bits}'; msb = 1 << (bits - 1)
            body = pre + f'{T} a = {d.ld()}, r = a {"+" if mn == "inc" else "-"} 1; '
            if need & OF: body += f'c->of = {"r" if mn == "inc" else "a"} == {msb:#x}u; '
            if need & AF: body += 'c->af = ((a ^ r) >> 4) & 1; '
            return body + szp(need, 'r', bits) + d.st('r')
        if mn == 'neg':
            d = o[0]; bits = d.size * 8; T = f'u{bits}'
            body = pre + f'{T} a = {d.ld()}, r = ({T})(0 - a); '
            if need & CF: body += 'c->cf = a != 0; '
            if need & OF: body += f'c->of = a == {1 << (bits - 1):#x}u; '
            if need & AF: body += 'c->af = ((a ^ r) >> 4) & 1; '
            return body + szp(need, 'r', bits) + d.st('r')
        if mn == 'not': return pre + o[0].st(f'(u{o[0].size * 8})~{o[0].ld()}')
        if mn == 'mul':
            r = o[0]
            if r.size == 4: return pre + f'u64 t = (u64)EAX * {r.ld()}; EAX = (u32)t; EDX = (u32)(t >> 32); c->cf = c->of = EDX != 0;'
            if r.size == 2: return pre + f'u32 t = (u32)AX * {r.ld()}; AX = (u16)t; DX = (u16)(t >> 16); c->cf = c->of = DX != 0;'
            return pre + f'u16 t = (u16)AL * {r.ld()}; AX = t; c->cf = c->of = AH != 0;'
        if mn == 'imul':
            if len(o) == 1:
                r = o[0]
                if r.size == 4: return pre + f'i64 t = (i64)(i32)EAX * (i32){r.ld()}; EAX = (u32)t; EDX = (u32)((u64)t >> 32); c->cf = c->of = t != (i32)t;'
                if r.size == 2: return pre + f'i32 t = (i32)(i16)AX * (i16){r.ld()}; AX = (u16)t; DX = (u16)((u32)t >> 16); c->cf = c->of = t != (i16)t;'
                return pre + f'i16 t = (i16)((i8)AL * (i8){r.ld()}); AX = (u16)t; c->cf = c->of = t != (i8)t;'
            d = o[0]; x, y = (o[0], o[1]) if len(o) == 2 else (o[1], o[2])
            bits = d.size * 8
            if bits == 32:
                body = pre + f'i64 t = (i64)(i32){x.ld()} * (i32){y.ld(4)}; '
                if need & (CF | OF): body += 'c->cf = c->of = t != (i32)t; '
                return body + d.st('(u32)t')
            body = pre + f'i32 t = (i32)(i16){x.ld()} * (i16){y.ld(2)}; '
            if need & (CF | OF): body += 'c->cf = c->of = t != (i16)t; '
            return body + d.st('(u16)t')
        if mn in ('div', 'idiv'):
            r = o[0]; bits = r.size * 8
            return pre + f'op_{mn}{bits}(c, {r.ld()}, {a:#x}u);'
        if mn in ('shl', 'sal', 'shr', 'sar', 'rol', 'ror'):
            return pre + s.shift(mn, o, need)
        if mn in ('rcl', 'rcr'):
            d = o[0]; cnt = o[1].ld() if len(o) > 1 else '1'
            return pre + d.st(f'(u{d.size * 8})op_{mn}(c, {d.ld()}, {cnt}, {d.size * 8})')
        if mn in ('shld', 'shrd'):
            d, r, cnt = o
            if d.size != 4: raise Unsupported('shld16')
            return pre + d.st(f'op_{mn}32(c, {d.ld()}, {r.ld()}, {cnt.ld()})')
        if mn == 'bt':
            d, r = o; bits = d.size * 8
            if d.ismem and not r.isimm:
                return pre + f'i32 bi = (i32){r.ld()}; c->cf = (M8({d.tmp} + (u32)(bi >> 3)) >> (bi & 7)) & 1;'
            return pre + f'c->cf = ({d.ld()} >> ({r.ld()} & {bits - 1})) & 1;'
        if mn in ('bsf', 'bsr'):
            d, r = o
            if d.size != 4: raise Unsupported('bsf16')
            fn = '(u32)__builtin_ctz(v)' if mn == 'bsf' else '31u - (u32)__builtin_clz(v)'
            return pre + f'u32 v = {r.ld()}; c->zf = v == 0; if (v) {d.st(fn)}'

        # ---- flags / misc
        if mn == 'lahf': return 'AH = (u8)(c->cf | 2 | (c->pf << 2) | (c->af << 4) | (c->zf << 6) | (c->sf << 7));'
        if mn == 'sahf': return 'u8 f = AH; c->cf = f & 1; c->pf = (f >> 2) & 1; c->af = (f >> 4) & 1; c->zf = (f >> 6) & 1; c->sf = (f >> 7) & 1;'
        if mn == 'pushfd': return 'u32 v = op_get_eflags(c); ESP -= 4; M32(ESP) = v;'
        if mn == 'popfd': return 'u32 v = M32(ESP); ESP += 4; op_set_eflags(c, v);'
        if mn == 'cld': return 'c->df = 0;'
        if mn == 'std': return 'c->df = 1;'
        if mn == 'stc': return 'c->cf = 1;'
        if mn == 'clc': return 'c->cf = 0;'
        if mn == 'cmc': return 'c->cf ^= 1;'
        if mn == 'cpuid': return 'cpu_cpuid(c);'
        if mn == 'stmxcsr': return pre + f'M32({o[0].tmp}) = c->mxcsr;'
        if mn == 'ldmxcsr': return pre + f'c->mxcsr = M32({o[0].tmp});'

        # ---- string ops
        if mn in ('movsb', 'movsw', 'stosb', 'stosw', 'stosd', 'lodsb', 'lodsw', 'lodsd', 'scasb', 'scasw', 'scasd', 'cmpsb', 'cmpsw') \
           or (mn in ('movsd', 'cmpsd') and o and o[0].ismem and (len(o) < 2 or o[1].ismem)):
            sz = {'b': 1, 'w': 2, 'd': 4}[mn[-1]]; kind = mn[:4]; acc = {1: 'AL', 2: 'AX', 4: 'EAX'}[sz]
            step = f'(c->df ? -{sz} : {sz})'
            if kind == 'movs':
                if rep: return f'op_rep_movs(c, {sz});'
                return f'M{sz * 8}(EDI) = M{sz * 8}(ESI); ESI += {step}; EDI += {step};'
            if kind == 'stos':
                if rep: return f'op_rep_stos(c, {sz});'
                return f'M{sz * 8}(EDI) = {acc}; EDI += {step};'
            if kind == 'lods':
                if rep: raise Unsupported('rep lods')
                return f'{acc} = M{sz * 8}(ESI); ESI += {step};'
            if kind == 'scas': return f'op_scas(c, {sz}, {rep});'
            if kind == 'cmps': return f'op_cmps(c, {sz}, {rep});'
        if rep: raise Unsupported('rep prefix')
        if mn == 'xlatb': return 'AL = M8(EBX + AL);'

        return pre + s.sse(ins, mn, o, need)

    def addflags(s, need, bits):
        b = ''
        if need & CF: b += 'c->cf = r < a; '
        if need & OF: b += f'c->of = (((a ^ r) & (b ^ r)) >> {bits - 1}) & 1; '
        if need & AF: b += 'c->af = ((a ^ b ^ r) >> 4) & 1; '
        return b + szp(need, 'r', bits)
    def subflags(s, need, bits):
        b = ''
        if need & CF: b += 'c->cf = a < b; '
        if need & OF: b += f'c->of = (((a ^ b) & (a ^ r)) >> {bits - 1}) & 1; '
        if need & AF: b += 'c->af = ((a ^ b ^ r) >> 4) & 1; '
        return b + szp(need, 'r', bits)

    def shift(s, mn, o, need):
        d = o[0]; bits = d.size * 8; T = f'u{bits}'; msb = bits - 1
        if len(o) == 1: cnt, const = '1', 1
        elif o[1].isimm: const = o[1].imm & 31; cnt = str(const)
        else: const = None; cnt = f'({o[1].ld()} & 31)'
        if const == 0: return ''
        body = f'{T} a = {d.ld()}, r; u32 n = {cnt}; '
        fl = ''
        if mn in ('shl', 'sal'):
            body += f'u64 t = (u64)a << n; r = ({T})t; '
            if need & CF: fl += f'c->cf = (t >> {bits}) & 1; '
            if need & OF: fl += f'c->of = ((r >> {msb}) ^ (t >> {bits})) & 1; '
        elif mn == 'shr':
            body += f'r = n < {bits} ? ({T})(a >> n) : 0; '
            if need & CF: fl += f'c->cf = n <= {bits} ? (a >> (n - 1)) & 1 : 0; '
            if need & OF: fl += f'c->of = (a >> {msb}) & 1; '
        elif mn == 'sar':
            body += f'r = ({T})((i{bits})a >> (n < {bits} ? n : {msb})); '
            if need & CF: fl += f'c->cf = ((i{bits})a >> (n <= {bits} ? n - 1 : {msb})) & 1; '
            if need & OF: fl += 'c->of = 0; '
        else:
            body += f'n %= {bits}; '
            if mn == 'rol':
                body += f'r = n ? ({T})((a << n) | (a >> ({bits} - n))) : a; '
                if need & CF: fl += 'c->cf = r & 1; '
                if need & OF: fl += f'c->of = ((r >> {msb}) ^ r) & 1; '
            else:
                body += f'r = n ? ({T})((a >> n) | (a << ({bits} - n))) : a; '
                if need & CF: fl += f'c->cf = (r >> {msb}) & 1; '
                if need & OF: fl += f'c->of = ((r >> {msb}) ^ (r >> {msb - 1})) & 1; '
            body += d.st('r')
            if const is None and fl: return body + f'if ({cnt}) {{ {fl}}}'
            return body + fl
        if need & AF: fl += 'c->af = 0; '
        fl += szp(need, 'r', bits)
        if const is None: return body + f'if (n) {{ {d.st("r")}{fl}}}'
        return body + d.st('r') + fl

    # ---- x87 (decoded from opcode/modrm; capstone only supplies the memory operand) -----------------------
    def x87(s, ins, o):
        op = ins.opcode[0]; modrm = ins.modrm; mod = modrm >> 6; reg = (modrm >> 3) & 7; i = modrm & 7
        a = ins.address
        ARI = {0: 'ST(0) = fpr(c, ST(0) + v);', 1: 'ST(0) = fpr(c, ST(0) * v);', 2: 'fcompare(c, ST(0), v);',
               3: 'fcompare(c, ST(0), v); fpop(c);', 4: 'ST(0) = fpr(c, ST(0) - v);', 5: 'ST(0) = fpr(c, v - ST(0));',
               6: 'ST(0) = fpr(c, ST(0) / v);', 7: 'ST(0) = fpr(c, v / ST(0));'}
        if mod != 3:
            e = o[0].tmp
            if op == 0xd8: return f'double v = MF32({e}); ' + ARI[reg]
            if op == 0xdc: return f'double v = MF64({e}); ' + ARI[reg]
            if op == 0xda: return f'double v = (double)(i32)M32({e}); ' + ARI[reg]
            if op == 0xde: return f'double v = (double)(i16)M16({e}); ' + ARI[reg]
            if op == 0xd9:
                if reg == 0: return f'fpush(c, (double)MF32({e}));'
                if reg == 2: return f'MF32({e}) = (float)ST(0);'
                if reg == 3: return f'MF32({e}) = (float)ST(0); fpop(c);'
                if reg == 5: return f'c->fcw = M16({e});'
                if reg == 7: return f'M16({e}) = c->fcw;'
            if op == 0xdb:
                if reg == 0: return f'fpush(c, (double)(i32)M32({e}));'
                if reg == 1: return f'M32({e}) = op_cvtt32(ST(0)); fpop(c);'
                if reg == 2: return f'M32({e}) = fto_i32(c, ST(0));'
                if reg == 3: return f'M32({e}) = fto_i32(c, ST(0)); fpop(c);'
                if reg == 5: return f'fpush(c, f80_load(mem + {e}));'
                if reg == 7: return f'f80_store(mem + {e}, ST(0)); fpop(c);'
            if op == 0xdd:
                if reg == 0: return f'fpush(c, MF64({e}));'
                if reg == 2: return f'MF64({e}) = ST(0);'
                if reg == 3: return f'MF64({e}) = ST(0); fpop(c);'
                if reg == 7: return f'M16({e}) = fget_sw(c);'
            if op == 0xdf:
                if reg == 0: return f'fpush(c, (double)(i16)M16({e}));'
                if reg == 2: return f'M16({e}) = fto_i16(c, ST(0));'
                if reg == 3: return f'M16({e}) = fto_i16(c, ST(0)); fpop(c);'
                if reg == 5: return f'fpush(c, (double)(i64)M64({e}));'
                if reg == 7: return f'M64({e}) = fto_i64(c, ST(0)); fpop(c);'
            raise Unsupported(f'x87 {op:x}/{reg}')
        if op == 0xd8: return f'double v = ST({i}); ' + ARI[reg]
        if op in (0xdc, 0xde):
            pop = ' fpop(c);' if op == 0xde else ''
            if op == 0xde and modrm == 0xd9: return 'fcompare(c, ST(0), ST(1)); fpop(c); fpop(c);'
            e = {0: f'ST({i}) + ST(0)', 1: f'ST({i}) * ST(0)', 4: f'ST(0) - ST({i})', 5: f'ST({i}) - ST(0)',
                 6: f'ST(0) / ST({i})', 7: f'ST({i}) / ST(0)'}.get(reg)
            if e: return f'ST({i}) = fpr(c, {e});' + pop
        if op == 0xd9:
            if reg == 0: return f'double v = ST({i}); fpush(c, v);'
            if reg == 1: return f'double v = ST(0); ST(0) = ST({i}); ST({i}) = v;'
            simple = {0xd0: '', 0xe0: 'ST(0) = -ST(0);', 0xe1: 'ST(0) = fabs(ST(0));', 0xe4: 'fcompare(c, ST(0), 0.0);',
                      0xe5: 'fxam(c);', 0xe8: 'fpush(c, 1.0);', 0xe9: 'fpush(c, 3.3219280948873623);',
                      0xea: 'fpush(c, 1.4426950408889634);', 0xeb: 'fpush(c, 3.141592653589793);',
                      0xec: 'fpush(c, 0.30102999566398120);', 0xed: 'fpush(c, 0.6931471805599453);', 0xee: 'fpush(c, 0.0);',
                      0xf0: 'ST(0) = fpr(c, expm1(ST(0) * 0.6931471805599453));',
                      0xf1: 'double x = fpop(c); ST(0) = fpr(c, ST(0) * log2(x));',
                      0xf2: 'ST(0) = fpr(c, tan(ST(0))); fpush(c, 1.0); c->fsw &= ~0x400;',
                      0xf3: 'double x = fpop(c); ST(0) = fpr(c, atan2(ST(0), x));',
                      0xf5: 'ST(0) = remainder(ST(0), ST(1)); c->fsw &= ~0x400;',
                      0xf8: 'ST(0) = fmod(ST(0), ST(1)); c->fsw &= ~0x400;',
                      0xfa: 'ST(0) = fpr(c, sqrt(ST(0)));',
                      0xfb: 'double x = ST(0); ST(0) = fpr(c, sin(x)); fpush(c, fpr(c, cos(x))); c->fsw &= ~0x400;',
                      0xfc: 'ST(0) = fround(c, ST(0));', 0xfd: 'ST(0) = fpr(c, scalbn(ST(0), (int)trunc(ST(1))));',
                      0xfe: 'ST(0) = fpr(c, sin(ST(0))); c->fsw &= ~0x400;', 0xff: 'ST(0) = fpr(c, cos(ST(0))); c->fsw &= ~0x400;'}
            if modrm in simple: return simple[modrm]
        if op == 0xda and modrm == 0xe9: return 'fcompare(c, ST(0), ST(1)); fpop(c); fpop(c);'
        if op == 0xdb:
            if modrm == 0xe2: return 'c->fsw &= 0x7f00;'
            if modrm == 0xe3: return 'c->fcw = 0x37f; c->fsw = 0; c->ftop = 0;'
        if op == 0xdd:
            if reg == 0: return ''
            if reg == 2: return f'ST({i}) = ST(0);'
            if reg == 3: return f'ST({i}) = ST(0); fpop(c);'
            if reg == 4: return f'fcompare(c, ST(0), ST({i}));'
            if reg == 5: return f'fcompare(c, ST(0), ST({i})); fpop(c);'
        if op == 0xdf and modrm == 0xe0: return 'AX = fget_sw(c);'
        raise Unsupported(f'x87 {op:x} {modrm:x}')

    # ---- SSE/SSE2 --------------------------------------------------------------------------------------------
    def sse(s, ins, mn, o, need):
        if mn in ('movaps', 'movups', 'movapd', 'movupd', 'movdqa', 'movdqu'):
            d, r = o
            if d.xmm is not None: return f'X({d.xmm}) = {r.xfull()};'
            return f'MX({d.tmp}) = X({r.xmm});'
        if mn in ('movss', 'movsd'):
            d, r = o; f = 'd' if mn == 'movss' else 'q'
            if d.xmm is not None and r.xmm is not None: return f'X({d.xmm}).{f}[0] = X({r.xmm}).{f}[0];'
            if d.xmm is not None: return f'xmm_t t = {{.q = {{0, 0}}}}; t.{f}[0] = {r.xs(f)}; X({d.xmm}) = t;'
            return f'M{32 if f == "d" else 64}({d.tmp}) = X({r.xmm}).{f}[0];'
        if mn == 'movd':
            d, r = o
            if d.xmm is not None: return f'xmm_t t = {{.q = {{0, 0}}}}; t.d[0] = {r.ld()}; X({d.xmm}) = t;'
            return d.st(f'X({r.xmm}).d[0]')
        if mn == 'movq':
            d, r = o
            if d.xmm is not None: return f'xmm_t t = {{.q = {{0, 0}}}}; t.q[0] = {r.xs("q")}; X({d.xmm}) = t;'
            return f'M64({d.tmp}) = X({r.xmm}).q[0];'
        if mn in ('movlpd', 'movlps'):
            d, r = o
            if d.xmm is not None: return f'X({d.xmm}).q[0] = M64({r.tmp});'
            return f'M64({d.tmp}) = X({r.xmm}).q[0];'
        if mn in ('movhpd', 'movhps'):
            d, r = o
            if d.xmm is not None: return f'X({d.xmm}).q[1] = M64({r.tmp});'
            return f'M64({d.tmp}) = X({r.xmm}).q[1];'
        if mn == 'movlhps': return f'X({o[0].xmm}).q[1] = X({o[1].xmm}).q[0];'
        if mn == 'movhlps': return f'X({o[0].xmm}).q[0] = X({o[1].xmm}).q[1];'
        if mn in SCALAR:
            f, opr = SCALAR[mn]; d, r = o
            return f'X({d.xmm}).{f}[0] = X({d.xmm}).{f}[0] {opr} {r.xs(f)};'
        if mn == 'sqrtsd': return f'X({o[0].xmm}).pd[0] = sqrt({o[1].xs("pd")});'
        if mn == 'sqrtss': return f'X({o[0].xmm}).f[0] = sqrtf({o[1].xs("f")});'
        if mn in ('comiss', 'ucomiss'): return f'COMI(X({o[0].xmm}).f[0], {o[1].xs("f")});'
        if mn in ('comisd', 'ucomisd'): return f'COMI(X({o[0].xmm}).pd[0], {o[1].xs("pd")});'
        if mn == 'cvttss2si': return o[0].st(f'op_cvtt32({o[1].xs("f")})')
        if mn == 'cvttsd2si': return o[0].st(f'op_cvtt32({o[1].xs("pd")})')
        if mn == 'cvtsd2si': return o[0].st(f'op_cvt32({o[1].xs("pd")})')
        if mn == 'cvtss2si': return o[0].st(f'op_cvt32({o[1].xs("f")})')
        if mn == 'cvtsi2sd': return f'X({o[0].xmm}).pd[0] = (double)(i32){o[1].ld()};'
        if mn == 'cvtsi2ss': return f'X({o[0].xmm}).f[0] = (float)(i32){o[1].ld()};'
        if mn == 'cvtss2sd': return f'X({o[0].xmm}).pd[0] = (double){o[1].xs("f")};'
        if mn == 'cvtsd2ss': return f'X({o[0].xmm}).f[0] = (float){o[1].xs("pd")};'
        if mn == 'cvtdq2pd':
            r = o[1]; src = f'X({r.xmm})' if r.xmm is not None else f'MX({r.tmp})'
            return f'i32 a = {src}.sd[0], b = {src}.sd[1]; X({o[0].xmm}).pd[0] = (double)a; X({o[0].xmm}).pd[1] = (double)b;'
        if mn == 'cvtps2pd':
            r = o[1]; src = f'X({r.xmm})' if r.xmm is not None else f'MX({r.tmp})'
            return f'float a = {src}.f[0], b = {src}.f[1]; X({o[0].xmm}).pd[0] = (double)a; X({o[0].xmm}).pd[1] = (double)b;'
        if mn == 'cvtpd2ps':
            return f'xmm_t s = {o[1].xfull()}, d = {{.q = {{0, 0}}}}; d.f[0] = (float)s.pd[0]; d.f[1] = (float)s.pd[1]; X({o[0].xmm}) = d;'
        if mn in PACKED:
            f, n, e = PACKED[mn]
            return f'xmm_t d = X({o[0].xmm}), s = {o[1].xfull()}; for (int i = 0; i < {n}; i++) d.{f}[i] = {e}; X({o[0].xmm}) = d;'
        if mn in ('pslld', 'psrld', 'psllq', 'psrlq', 'psllw', 'psrlw'):
            f, n, w = {'d': ('d', 4, 32), 'q': ('q', 2, 64), 'w': ('w', 8, 16)}[mn[-1]]
            cnt = f'{o[1].imm & 0xff}u' if o[1].isimm else f'{o[1].xfull()}.q[0]'
            sh = '<<' if mn[2] == 'l' else '>>'
            return f'u64 n = {cnt}; xmm_t d = X({o[0].xmm}); for (int i = 0; i < {n}; i++) d.{f}[i] = n < {w} ? d.{f}[i] {sh} n : 0; X({o[0].xmm}) = d;'
        if mn in ('psrldq', 'pslldq'):
            n = min(o[1].imm & 0xff, 16)
            if mn == 'psrldq': return f'xmm_t d = X({o[0].xmm}), r = {{.q = {{0, 0}}}}; memcpy(r.b, d.b + {n}, {16 - n}); X({o[0].xmm}) = r;'
            return f'xmm_t d = X({o[0].xmm}), r = {{.q = {{0, 0}}}}; memcpy(r.b + {n}, d.b, {16 - n}); X({o[0].xmm}) = r;'
        if mn == 'pshufd':
            k = o[2].imm
            return f'xmm_t s = {o[1].xfull()}, d; ' + ''.join(f'd.d[{j}] = s.d[{(k >> (2 * j)) & 3}]; ' for j in range(4)) + f'X({o[0].xmm}) = d;'
        if mn == 'pshuflw':
            k = o[2].imm
            return f'xmm_t s = {o[1].xfull()}, d = s; ' + ''.join(f'd.w[{j}] = s.w[{(k >> (2 * j)) & 3}]; ' for j in range(4)) + f'X({o[0].xmm}) = d;'
        if mn == 'shufps':
            k = o[2].imm
            return (f'xmm_t d = X({o[0].xmm}), s = {o[1].xfull()}, r; r.d[0] = d.d[{k & 3}]; r.d[1] = d.d[{(k >> 2) & 3}]; '
                    f'r.d[2] = s.d[{(k >> 4) & 3}]; r.d[3] = s.d[{(k >> 6) & 3}]; X({o[0].xmm}) = r;')
        if mn == 'shufpd':
            k = o[2].imm
            return f'xmm_t d = X({o[0].xmm}), s = {o[1].xfull()}, r; r.q[0] = d.q[{k & 1}]; r.q[1] = s.q[{(k >> 1) & 1}]; X({o[0].xmm}) = r;'
        if mn in ('unpcklpd', 'punpcklqdq'): return f'u64 v = {o[1].xfull()}.q[0]; X({o[0].xmm}).q[1] = v;'
        if mn in ('unpckhpd', 'punpckhqdq'): return f'xmm_t d = X({o[0].xmm}), s = {o[1].xfull()}; d.q[0] = d.q[1]; d.q[1] = s.q[1]; X({o[0].xmm}) = d;'
        if mn in ('unpcklps', 'punpckldq'):
            return f'xmm_t d = X({o[0].xmm}), s = {o[1].xfull()}, r; r.d[0] = d.d[0]; r.d[1] = s.d[0]; r.d[2] = d.d[1]; r.d[3] = s.d[1]; X({o[0].xmm}) = r;'
        if mn == 'punpcklbw':
            return f'xmm_t d = X({o[0].xmm}), s = {o[1].xfull()}, r; for (int i = 0; i < 8; i++) {{ r.b[2 * i] = d.b[i]; r.b[2 * i + 1] = s.b[i]; }} X({o[0].xmm}) = r;'
        if mn == 'punpcklwd':
            return f'xmm_t d = X({o[0].xmm}), s = {o[1].xfull()}, r; for (int i = 0; i < 4; i++) {{ r.w[2 * i] = d.w[i]; r.w[2 * i + 1] = s.w[i]; }} X({o[0].xmm}) = r;'
        if mn == 'pmovmskb': return f'u32 m = 0; for (int i = 0; i < 16; i++) m |= (u32)(X({o[1].xmm}).b[i] >> 7) << i; {o[0].st("m")}'
        if mn == 'movmskpd': return o[0].st(f'(u32)((X({o[1].xmm}).q[0] >> 63) | ((X({o[1].xmm}).q[1] >> 63) << 1))')
        if mn == 'movmskps': return f'u32 m = 0; for (int i = 0; i < 4; i++) m |= (X({o[1].xmm}).d[i] >> 31) << i; {o[0].st("m")}'
        if mn == 'pextrw': return o[0].st(f'(u32)X({o[1].xmm}).w[{o[2].imm & 7}]', 4)
        if mn == 'pinsrw': return f'X({o[0].xmm}).w[{o[2].imm & 7}] = (u16){o[1].ld(2) if o[1].ismem else o[1].ld()};'
        if mn.startswith('cmp') and mn[-2:] in ('sd', 'pd', 'ss', 'ps') and mn[3:-2] in CMPPRED:
            pred = CMPPRED[mn[3:-2]]; kind = mn[-2:]
            f, m, n = {'sd': ('pd', 'q', 1), 'pd': ('pd', 'q', 2), 'ss': ('f', 'd', 1), 'ps': ('f', 'd', 4)}[kind]
            T = 'double' if f == 'pd' else 'float'
            if n == 1:
                return f'{T} a = X({o[0].xmm}).{f}[0], b = {o[1].xs(f)}; X({o[0].xmm}).{m}[0] = ({pred}) ? ~(__typeof__(X(0).{m}[0]))0 : 0;'
            return (f'xmm_t d = X({o[0].xmm}), s = {o[1].xfull()}; for (int i = 0; i < {n}; i++) {{ {T} a = d.{f}[i], b = s.{f}[i]; '
                    f'd.{m}[i] = ({pred}) ? ~(__typeof__(d.{m}[0]))0 : 0; }} X({o[0].xmm}) = d;')
        raise Unsupported('insn')

# ---- driver ---------------------------------------------------------------------------------------------------
os.makedirs(OUTDIR, exist_ok=True)
entries = sorted(funcs)
total = sum(len(funcs[e]) for e in entries); per = total // NCHUNK + 1
chunks, cur, n = [], [], 0
for e in entries:
    cur.append(e); n += len(funcs[e])
    if n >= per: chunks.append(cur); cur, n = [], 0
if cur: chunks.append(cur)
with open(f'{OUTDIR}/recomp.h', 'w') as f:
    f.write('#pragma once\n#include "cpu.h"\n')
    for e in entries: f.write(f'void f_{e:x}(CPU *restrict c);\n')
for i, ch in enumerate(chunks):
    with open(f'{OUTDIR}/chunk_{i:02d}.c', 'w') as f:
        f.write('#include "recomp.h"\n\n')
        for e in ch: f.write(FuncEmitter(e).emit())
with open(f'{OUTDIR}/ftable.c', 'w') as f:
    f.write('#include "recomp.h"\n')
    f.write(f'const u32 recomp_text_start = {A["text"][0]:#x}u, recomp_text_end = {A["text"][1]:#x}u, recomp_entry = {A["entry"]:#x}u;\n')
    f.write(f'const u32 recomp_nfuncs = {len(entries)};\n')
    f.write('const u32 recomp_faddr[] = {' + ','.join(f'{e:#x}u' for e in entries) + '};\n')
    f.write('const recomp_fn recomp_fptr[] = {' + ','.join(f'f_{e:x}' for e in entries) + '};\n')
print(f'{len(entries)} functions, {total} instructions, {len(chunks)} chunks')
print('unimplemented:', sum(unimpl.values()), dict(unimpl.most_common()))
