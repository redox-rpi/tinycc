# estimate: redundant 32-bit constant loads (mov rX,#K where some register holds K)
import re,sys,collections,subprocess
P=__import__("os").path.expanduser("~/rbc-build/toolchains/prefix/bin/vc4-elf-objdump")
tot=collections.Counter()
for o in sys.argv[1:]:
    out=subprocess.run([P,"-d","-r",o],capture_output=True,text=True).stdout
    ins=[];fn=[]
    for l in out.splitlines():
        p=l.split('\t')
        if '>:' in l and not l.startswith(' '): ins.append(None); continue
        if len(p)>=3 and re.match(r'^ *[0-9a-f]+:$',p[0]):
            ins.append([int(p[0].strip()[:-1],16),len(p[1].split()),p[2].strip(),False])
        elif 'R_VC4' in l and ins and ins[-1]: ins[-1][3]=True
    targets=set()
    for x in ins:
        if x and re.match(r'(b|bl|addcmpb|b[a-z]{2}) ',x[2]):
            m=re.search(r'([0-9a-f]+) <',x[2])
            if m: targets.add(int(m.group(1),16))
    known={}
    for x in ins:
        if x is None: known={}; continue
        a,s,t,rel=x
        if a in targets: known={}
        op=t.split()[0]; args=t[len(op):].strip()
        m=re.match(r'mov (r\d+),(0x[0-9a-f]+|-?\d+)$',t)
        if m and not rel and s>=4:
            d,k=m.groups(); k=int(k,0)&0xffffffff
            if known.get(d)==k: tot['same reg, drop']+=s
            elif k in known.values(): tot['other reg: mov r,r']+=s-2
            elif any(abs(k-v)<=0x7fff and v>=0x7e000000 for v in known.values()) and k>=0x7e000000: tot['near hw base']+=s
            known[d]=k; continue
        if op in('bl','b') or op.startswith('ldm') or op.startswith('rts'):
            known={}; continue
        regs=re.findall(r'\br\d+\b',args)
        # first register operand of most ALU/ld/mov ops is written; stores/cmp/branches write nothing
        if op.startswith(('st','cmp','b','addcmp')) and not op.startswith(('bmask','bitset','bitclear','btest')):
            for r in re.findall(r'(r\d+)\+\+|--(r\d+)',args):
                for rr in r:
                    if rr: known.pop(rr,None)
            continue
        if op.startswith('btest'): continue
        if regs: known.pop(regs[0],None)
        for rr in re.findall(r'\((r\d+)\+\+\)',args): known.pop(rr,None)
        if op.startswith('ldm') or op.startswith('stm'): known={}
print(dict(tot), sum(tot.values()))
