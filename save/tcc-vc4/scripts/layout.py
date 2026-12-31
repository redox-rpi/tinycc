#!/usr/bin/env python3
# layout.py: hot loop positions per measured layout and the Pi times
import re, sys, subprocess
def loops(dis, fns):
    out = {}; fn = None; ins = []
    for line in open(dis):
        m = re.match(r'^([0-9a-f]{8}) <([^>]+)>:', line)
        if m: fn = m.group(2); continue
        m = re.match(r'^\s*([0-9a-f]+):\s+((?:[0-9a-f]{2} )+)\s*(\S+)\s*(.*)', line)
        if not m or fn not in fns: continue
        a = int(m.group(1), 16); n = len(m.group(2).split()); op = m.group(3)
        t = re.search(r'([0-9a-f]{8}) <', m.group(4))
        if t and op != 'bl' and (op.startswith('b') or op.startswith('addcmpb')):
            ta = int(t.group(1), 16)
            if ta <= a:
                out.setdefault(fn, []).append((ta, a + n))
    return out
D = sys.argv[1]
lay = {'T': ('main', 0), 'T38': ('pr38', 0), 'P4': ('pr38', 4), 'P8': ('pr38', 8),
       'P12': ('pr38', 12), 'P16': ('pr38', 16), 'TA': ('align', 0), "TB": ("align2", 0), "TC": ("align3", 0)}
fb = {'T': 3.11, 'T38': 3.51, 'P4': 3.21, 'P8': 3.21, 'P12': 3.11, 'P16': 3.16, 'TA': 3.31, "TB": 3.31, "TC": 0}
f7 = {'T': .70, 'T38': .75, 'P4': .70, 'P8': .70, 'P12': .70, 'P16': .70, 'TA': .75, "TB": .75, "TC": 0}
fl = {'T': 4.11, 'T38': 4.21, 'P4': 4.11, 'P8': 4.11, 'P12': 4.11, 'P16': 4.11, 'TA': 4.16, "TB": 4.17, "TC": 0}
fns = ['crc32', 'fb_pattern', 'fb_pixel', 'pattern_rgb']
for k, (d, sh) in lay.items():
    L = loops('%s/d-%s.txt' % (D, d), fns)
    s = []
    for f in fns:
        for h, e in sorted(L.get(f, [])):
            if f == 'fb_pattern' and e - h > 64: continue
            s.append('%s %02x-%02x/%03x' % (f[:5], (h+sh) & 31, (e+sh) & 31, (h+sh) & 0xfff))
    print('%-4s fb %.2f fb7 %.2f fl %.2f | %s' % (k, fb[k], f7[k], fl[k], '  '.join(s)))
