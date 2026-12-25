#!/usr/bin/env python3
"""COM vtable layouts straight from the mingw-w64 headers (tools/mingw/.../include).

  com_vtables.py gen IFACE        print a METHOD_TODO table (slot order, nargs incl. `this`)
  com_vtables.py dump IFACE       print slot / vtable offset / nargs / name
  com_vtables.py check FILE...    verify every table tagged `// vtable: IFACE` in the C files:
                                  entries IMPL(...)/METHOD_TODO(...) must match header order and nargs

nargs = number of 4-byte stack slots: `this` + one per parameter, 2 for 64-bit scalars.
By-value struct parameters are reported as errors (they would need their real size).
Preprocessor conditionals inside interface bodies are evaluated with the versions below.
"""
import os, re, sys

INC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "mingw/usr/share/mingw-w64/include")
HEADERS = ["d3d9.h", "d3dx9core.h", "d3dx9effect.h", "d3dx9math.h", "d3dx9shader.h", "d3dx9tex.h",
           "dsound.h", "dinput.h", "unknwn.h", "strmif.h", "control.h", "qedit.h"]
DEFINES = {"D3DX_SDK_VERSION": 36, "DIRECTINPUT_VERSION": 0x0800, "DIRECT3D_VERSION": 0x0900,
           "DIRECTSOUND_VERSION": 0x0900, "__cplusplus": None, "CINTERFACE": None, "__WINESRC__": None}
WIDE = {"double", "DOUBLE", "LONGLONG", "ULONGLONG", "LARGE_INTEGER", "ULARGE_INTEGER", "INT64", "UINT64",
        "__int64", "DWORD64", "REFERENCE_TIME", "REFTIME"}


def pp_eval(expr):
    expr = re.sub(r"/\*.*?\*/|//.*", "", expr).strip()
    expr = re.sub(r"defined\s*\(?\s*(\w+)\s*\)?", lambda m: "1" if DEFINES.get(m.group(1), None) is not None else "0", expr)
    expr = re.sub(r"\b([A-Za-z_]\w*)\b", lambda m: str(DEFINES.get(m.group(1)) or 0), expr)
    expr = expr.replace("&&", " and ").replace("||", " or ").replace("!", " not ").replace("not =", "!=")
    return bool(eval(expr))


def strip_comments(s):
    return re.sub(r"/\*.*?\*/", "", s, flags=re.S)


def load():
    ifaces, structs = {}, set()
    for h in HEADERS:
        p = os.path.join(INC, h)
        if not os.path.exists(p):
            continue
        src = strip_comments(open(p, encoding="latin-1").read())
        for m in re.finditer(r"typedef\s+struct\s+\w*\s*\{.*?\}\s*([\w\s,*]+);", src, re.S):
            for n in m.group(1).split(","):
                n = n.strip()
                if n and "*" not in n:
                    structs.add(n)
        for m in re.finditer(r"DECLARE_INTERFACE(?:_IID)?_?\(\s*(\w+)[^)]*\)\s*\{(.*?)\n\s*\};", src, re.S):
            name, body = m.group(1), m.group(2)
            lines, stack = [], [True]
            for ln in body.split("\n"):
                s = ln.strip()
                if s.startswith("#"):
                    d = s[1:].strip()
                    if d.startswith("ifdef"):
                        stack.append(stack[-1] and DEFINES.get(d.split()[1]) is not None)
                    elif d.startswith("ifndef"):
                        stack.append(stack[-1] and DEFINES.get(d.split()[1]) is None)
                    elif d.startswith("if"):
                        stack.append(stack[-1] and pp_eval(d[2:]))
                    elif d.startswith("elif"):
                        raise SystemExit("elif in %s not supported" % name)
                    elif d.startswith("else"):
                        stack[-1] = (not stack[-1]) and stack[-2]
                    elif d.startswith("endif"):
                        stack.pop()
                    continue
                if stack[-1]:
                    lines.append(re.sub(r"//.*", "", ln))
            text = " ".join(lines)
            methods = []
            for mm in re.finditer(r"STDMETHOD(_)?\s*\(([^;]*?)\)\s*\(\s*THIS(_)?\s*(.*?)\)\s*(PURE)?\s*;", text):
                ret_name = mm.group(2)
                mname = ret_name.split(",")[-1].strip() if mm.group(1) else ret_name.strip()
                params = mm.group(4).strip() if mm.group(3) else ""
                methods.append((mname, params))
            ifaces[name] = methods
        # widl-generated headers (strmif.h, control.h, qedit.h): the C vtable structs
        for m in re.finditer(r"typedef\s+struct\s+(\w+)Vtbl\s*\{\s*BEGIN_INTERFACE(.*?)END_INTERFACE", src, re.S):
            methods = []
            for mm in re.finditer(r"\(\s*(?:STDMETHODCALLTYPE|WINAPI)\s*\*\s*(\w+)\s*\)\s*\((.*?)\)\s*;", m.group(2), re.S):
                methods.append((mm.group(1), ", ".join(split_params(mm.group(2))[1:])))   # without `This`
            if not ifaces.get(m.group(1)):
                ifaces[m.group(1)] = methods
    return ifaces, structs


def split_params(p):
    out, depth, cur = [], 0, ""
    for c in p:
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
        if c == "," and depth == 0:
            out.append(cur); cur = ""
        else:
            cur += c
    if cur.strip():
        out.append(cur)
    return [x.strip() for x in out if x.strip() and x.strip() != "void"]


def slots(iface, mname, params, structs, errors):
    n = 1
    for prm in split_params(params):
        if "*" in prm or "[" in prm or "(" in prm:
            n += 1; continue
        toks = [t for t in re.findall(r"\w+", prm) if t not in ("const", "struct", "CONST", "unsigned", "signed")]
        ty = toks[0] if toks else ""
        if ty in WIDE:
            n += 2
        elif ty in structs and not re.match(r"^(LP|LPC|P|REF)[A-Z]", ty):
            errors.append("%s::%s: by-value struct parameter '%s'" % (iface, mname, prm)); n += 1
        else:
            n += 1
    return n


def layout(name):
    ifaces, structs = load()
    if name not in ifaces:
        raise SystemExit("unknown interface " + name)
    errs = []
    res = [(m, slots(name, m, p, structs, errs)) for m, p in ifaces[name]]
    for e in errs:
        print("ERROR:", e, file=sys.stderr)
    return res


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    cmd = sys.argv[1]
    if cmd in ("gen", "dump"):
        for i, (m, n) in enumerate(layout(sys.argv[2])):
            if cmd == "gen":
                print("    METHOD_TODO(%s, %s, %d)," % (sys.argv[2], m, n))
            else:
                print("%3d  +0x%03x  %2d  %s" % (i, i * 4, n, m))
        return
    if cmd != "check":
        raise SystemExit(__doc__)
    bad = 0; ntab = 0
    for f in sys.argv[2:]:
        src = open(f).read()
        for m in re.finditer(r"//\s*vtable:\s*(\w+)\s*\n(.*?)\n\s*\};", src, re.S):
            iface, body = m.group(1), m.group(2)
            want = layout(iface)
            got = re.findall(r"\b(?:IMPL|METHOD_TODO)\s*\(\s*(\w+)\s*,\s*(\w+)\s*,\s*(\d+)\s*\)", body)
            ntab += 1
            if len(got) != len(want):
                print("%s: %s: %d entries, header has %d" % (f, iface, len(got), len(want))); bad += 1
            for i, ((gi, gm, gn), (wm, wn)) in enumerate(zip(got, want)):
                if gi != iface or gm != wm or int(gn) != wn:
                    print("%s: %s slot %d: have %s::%s/%s, header %s/%d" % (f, iface, i, gi, gm, gn, wm, wn)); bad += 1
    print("checked %d vtables, %d problems" % (ntab, bad))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
