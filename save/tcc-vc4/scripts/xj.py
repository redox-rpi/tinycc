# crossjumping estimate: blocks ending in "b T" (and the fall-through into T) with equal instruction tails
import re,sys,collections,subprocess
P=__import__("os").path.expanduser("~/rbc-build/toolchains/prefix/bin/vc4-elf-objdump")
tot=0
for o in sys.argv[1:]:
    out=subprocess.run([P,"-d","-r",o],capture_output=True,text=True).stdout
    funcs=[];ins=None
    for l in out.splitlines():
        if re.match(r'^[0-9a-f]+ <.*>:$',l): ins=[]; funcs.append(ins); continue
        p=l.split('\t')
        if ins is not None and len(p)>=3 and re.match(r'^ *[0-9a-f]+:$',p[0]):
            ins.append([int(p[0].strip()[:-1],16),len(p[1].split()),re.sub(r' <.*','',p[2].strip())])
        elif 'R_VC4' in l and ins: ins[-1][2]+=' REL'+l.split()[-1]
    for ins in funcs:
        tg=set()
        for a,s,t in ins:
            m=re.search(r'\b([0-9a-f]{2,})$',t)
            if t.split()[0].startswith(('b','addcmpb')) and m: tg.add(int(m.group(1),16))
        idx={a:i for i,(a,s,t) in enumerate(ins)}
        groups=collections.defaultdict(list)
        for i,(a,s,t) in enumerate(ins):
            m=re.match(r'b ([0-9a-f]+)$',t)
            if m and int(m.group(1),16) in idx:
                groups[int(m.group(1),16)].append(i-1)   # tail ends before the b
        for T,ends in groups.items():
            j=idx[T]-1
            if j>=0 and not re.match(r'(b|rts|ldm)',ins[j][2]): ends.append(j)  # fall-through
            if len(ends)<2: continue
            # pairwise: each extra site can jump into the longest common tail with any other
            for e in ends[1:]:
                best=0
                for f in ends:
                    if f==e: continue
                    k=0;by=0
                    while e-k>=0 and f-k>=0 and ins[e-k][2]==ins[f-k][2] and 'REL' not in ins[e-k][2] and ins[e-k][0] not in tg:
                        by+=ins[e-k][1]; k+=1
                    best=max(best,by)
                tot+=max(0,best-2)
print(tot)
