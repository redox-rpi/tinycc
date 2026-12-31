import re,sys,collections,subprocess
P=__import__("os").path.expanduser("~/rbc-build/toolchains/prefix/bin/vc4-elf-objdump")
def hist(objs):
    c=collections.Counter()
    for o in objs:
        out=subprocess.run([P,"-d",o],capture_output=True,text=True).stdout
        for l in out.splitlines():
            p=l.split('\t')
            if len(p)>=3 and re.match(r'^ *[0-9a-f]+:$',p[0]):
                t=p[2].strip(); op=t.split()[0]
                if op=='mov':
                    a=t.split()[1]
                    op='mov r,r' if re.match(r'r\d+,r\d+$',a) else 'mov r,imm'
                elif op in('ld','ldb','ldh','st','stb','sth'):
                    op+=' fp' if '(r7' in t else (' sp' if '(sp' in t else (' pc' if '(pc' in t else ''))
                elif re.match(r'b(eq|ne|lt|ge|gt|le|cc|cs|hi|ls|mi|pl)$',op): op='bcc'+(' fused' if t.count(',')>=2 else '')
                elif op.startswith('addcmpb'): op='addcmpb'
                c[op]+=2*len(p[1].split())//2
    return c
d=sys.argv[1]; g=sys.argv[2]
mods="arm clock fat fdt libc main monitor printf sd sdram timer uart".split()
t=hist([f"{d}/{m}-tcc.o" for m in mods]); gg=hist([f"{g}/{m}.o" for m in mods])
rows=sorted(set(t)|set(gg),key=lambda k:-(t[k]-gg[k]))
print("op tcc gcc diff (bytes)")
for k in rows[:22]: print(f"{k:14} {t[k]:6} {gg[k]:6} {t[k]-gg[k]:+6}")
print("...");
for k in rows[-8:]: print(f"{k:14} {t[k]:6} {gg[k]:6} {t[k]-gg[k]:+6}")
print("total",sum(t.values()),sum(gg.values()))
