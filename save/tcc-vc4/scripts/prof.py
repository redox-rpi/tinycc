import sys, subprocess, bisect, collections
elf, a, b = sys.argv[1:4]
nm = subprocess.run([sys.argv[4] + "nm", "-n", elf], capture_output=True, text=True).stdout.split("\n")
syms = [(int(l.split()[0], 16), l.split()[2]) for l in nm if len(l.split()) == 3 and l.split()[1] in "tT"]
addrs = [s[0] for s in syms]
def load(p):
    d = collections.Counter()
    for l in open(p):
        pc, n = l.split(); pc = int(pc, 16); n = int(n)
        i = bisect.bisect_right(addrs, pc) - 1
        d[syms[i][1] + "@%08x" % syms[i][0]] += n
    return d
x, y = load(a), load(b)
diff = collections.Counter({k: y[k] - x.get(k, 0) for k in y})
tot = sum(v for v in diff.values() if v > 0)
print("bs total", tot)
for k, v in diff.most_common(25):
    print("%9d %5.1f%% %s" % (v, 100 * v / tot, k))
