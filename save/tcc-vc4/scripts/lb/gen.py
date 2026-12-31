# loopbench.S: tight VPU loops at every even offset in a 32-byte block,
# for the monitor g command (tinycc #40). g 81000000 KIND OFF N ADDR
# returns the run time in us (ST_CLO). Linked at 0x81000000.
KINDS = {
 # name: (head offset from entry, body)
 "alu6": (0, """
H:  add r3, 1
    addcmpbne r2, -1, 0, H
    rts"""),
 "alu18": (2, """
    mov r0, r2
H:  lsr r4, r2, 1
    signext r2, 0
    and r2, 0xedb88320
    eor r2, r4
    addcmpbne r0, -1, 0, H
    rts"""),
 "alu30": (2, """
    mov r0, r2
H:  lsr r4, r2, 1
    signext r2, 0
    and r2, 0xedb88320
    eor r2, r4
    add r5, r4
    add r5, 1
    eor r5, r4
    add r3, r5
    or r3, r4
    add r3, 1
    addcmpbne r0, -1, 0, H
    rts"""),
 "crc32": (0x18, """
    add r1, r0
    not r2, 0
L1: bne r0, r1, L2
    not r0, r2
    rts
L2: add r3, r0, 1
    ldb r0, (r0)
    bmask r0, 8
    eor r2, r0
    mov r0, 8
H:  lsr r4, r2, 1
    signext r2, 0
    and r2, 0xedb88320
    eor r2, r4
    addcmpbne r0, -1, 0, H
    mov r0, r3
    b L1"""),
 "memset": (6, """
    add r2, r0
    mov r3, r0
    bmask r1, 8
H:  bne r3, r2, X
    rts
X:  stb r1, (r3)
    add r3, 1
    b H"""),
}
out = [""".text
.globl loopbench
loopbench:
    stm r6-r7, lr, (--sp)
    shl r0, 4
    lsr r1, 1
    add r0, r1
    shl r0, 2
    mov r5, table
    add r5, r0
    ld r4, (r5)
    mov r0, r3
    mov r1, r2
    mov r6, 0x7e003004
    ld r7, (r6)
    bl r4
    ld r0, (r6)
    sub r0, r7
    ldm r6-r7, pc, (sp++)
"""]
names = []
for k, (name, (hoff, body)) in enumerate(KINDS.items()):
    for o in range(16):
        off = 2 * o
        lab = "%s_%02x" % (name, off)
        names.append(lab)
        pad = (off - hoff) & 31
        b = body.replace("H:", lab + "_H:").replace(", H", ", %s_H" % lab).replace(" H\n", " %s_H\n" % lab)
        b = b.replace("L1", lab + "_L1").replace("L2", lab + "_L2").replace("X", lab + "_X") if name in ("crc32", "memset") else b
        if b.rstrip().endswith(" H"):
            b = b.rstrip()[:-1] + lab + "_H"
        out.append("    .balign 32\n    .fill %d, 2, 0x0001\n%s:%s\n" % (pad // 2, lab, b))
out.append("    .balign 4\ntable:\n" + "".join("    .long %s\n" % n for n in names))
open("loopbench.S", "w").write("".join(out))
print(list(KINDS))
