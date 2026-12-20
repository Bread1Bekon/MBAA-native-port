import pickle, sys
A = pickle.load(open('build/analysis.pkl','rb'))
insns, funcs, succs, term = A['insns'], A['funcs'], A['succs'], A['term']
owned = set(a for f in funcs.values() for a in f)
orph = sorted(a for a in insns if a not in owned)
runs = []
for a in orph:
    if runs and runs[-1][1] == a: runs[-1][1] = a + insns[a]
    else: runs.append([a, a + insns[a]])
print(len(orph), 'orphans in', len(runs), 'runs')
# who jumps to run starts
pred = {}
for a, ss in succs.items():
    for s in ss: pred.setdefault(s, []).append(a)
for s, e in runs[:25]:
    print(hex(s), hex(e), 'preds', [hex(p) + ('*' if p not in owned else '') for p in pred.get(s, [])][:4], 'label' if s in A['labels'] else '', 'jt' if any(s in t for t in A['jtables'].values()) else '')
