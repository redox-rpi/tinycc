/*
 *  VideoCore IV (VPU) code generator for TinyCC.
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Spike (redox-rpi): integer subset only. ABI as the vc4-toolchain GCC port,
 *  so objects link with GCC's: arguments in r0-r5 then on the stack at the
 *  caller's sp, result in r0 (r0:r1), structs returned through a hidden
 *  pointer in r0, r6-r23 saved by the callee, sp = r25, lr = r26.
 *
 *  Frame:   stm r6-r7,lr,(--sp) ; mov r7,sp ; add sp,sp,-frame
 *           locals at r7 - n, stack arguments at r7 + 12 + 4k
 *  Registers: TCC register n is VC4 register rn. r0-r5 are allocatable,
 *  r6 is the scratch register (saved in the prologue), r7 the frame pointer.
 */
#ifdef TARGET_DEFS_ONLY

/* r0-r5 are allocated; r6-r23 have no class: r8-r23 can stand on the
   value stack as the old value of a pointer register variable after p++
   (see vc4_inc_regvar) */
#define NB_REGS 24

#define RC_INT     (1 << 0)
#define RC_FLOAT   (1 << 1)        /* no float registers (yet) */
#define RC_R(x)    (1 << (2 + (x))) /* x = 0..5 */

#define RC_IRET    RC_R(0)
#define RC_IRE2    RC_R(1)
#define RC_FRET    RC_R(0)

#define REG_IRET   0
#define REG_IRE2   1
#define REG_FRET   0

#define TREG_R6    6   /* scratch */

/* r7 points VC4_FP_BIAS bytes below the frame's top, so that the first
   locals (r7 + 0..60) fit the 16-bit "ld rd,(rs+off)" form */
#define VC4_FP_BIAS 64

#define PTR_SIZE 4
#define LDOUBLE_SIZE  8
#define LDOUBLE_ALIGN 4
#define MAX_ALIGN     8

#define CHAR_IS_UNSIGNED

/* no PROMOTE_RET: the callee extends char/short/_Bool results to 32 bits
   (GCC 6.2.1 ends such functions with signext/bmask and its callers use r0
   as it is; vc4-tcc does the same in gfunc_return), so the caller does
   not extend them again (tinycc #13) */

#else /* !TARGET_DEFS_ONLY */

#define USING_GLOBALS
#include "tcc.h"

static void o16(unsigned h);
#define VC4_EMIT16(h) o16(h)
#include "vc4-enc.h"

ST_DATA const char * const target_machine_defs =
    "__vc4__\0"
    "__VC4__\0"
    ;

ST_DATA int reg_classes[NB_REGS] = {
    RC_INT | RC_R(0),
    RC_INT | RC_R(1),
    RC_INT | RC_R(2),
    RC_INT | RC_R(3),
    RC_INT | RC_R(4),
    RC_INT | RC_R(5),
    0, /* r6: scratch */
    0, 0, 0, 0, 0, 0, 0, 0, 0, /* r7 (frame), r8-r15 (register variables) */
    0, 0, 0, 0, 0, 0, 0, 0     /* r16-r23 (register variables, 32-bit forms only) */
};

#define FP 7

static int func_sub_sp_offset;

/* store-to-load forwarding: "st rX,(r7+n)" right before "ld rY,(r7+n)"
   with no label in between becomes "mov rY,rX" (or nothing) */
static int st_end = -1, st_reg, st_off;
ST_DATA int vc4_label_ind = -1;   /* last code address that is a jump target */

/* the last compare: "cmp ra,rb" (rb >= 0) or "cmp ra,#imm" (rb < 0), for
   the fused compare-and-branch forms */
static struct { int pos, end, ra, rb, imm; } lc = { -1, -1 };

/* branch sites of the current function, for vc4_relax(); a B32 site
   with cmp >= 0 directly follows that compare */
/* BR_DEL is no branch: imm bytes at pos that are dropped (the frame
   set-up of a function that does not use its frame) */
enum { BR_B32 = 1, BR_B16, BR_CREG, BR_CIMM, BR_DEL };
typedef struct { int pos, kind, cmp, ra, rb, imm, cc, tgt, st, inv; } VC4Br;
static VC4Br *brs;
static int nb_brs, max_brs, fn_start, fn_reloc, fn_asm;
static Sym *fn_sym;   /* the function being compiled (vc4_align_loops) */
/* code positions of accesses to fixed addresses (hardware registers) in
   the current function: a loop with one waits for the hardware, and its
   placement does not matter (vc4_align_loops) */
static int *hwp, nb_hwp, max_hwp;

static void vc4_hw_mark(void)
{
    if (nocode_wanted)
        return;
    if (nb_hwp == max_hwp) {
        max_hwp = max_hwp ? 2 * max_hwp : 32;
        hwp = tcc_realloc(hwp, max_hwp * sizeof *hwp);
    }
    hwp[nb_hwp++] = ind;
}
static int fp_used;   /* r7 (the frame) read since the prologue */
static int func_regsave;   /* variadic: r0-r5, r6, r7, lr saved one by one */
static int r6_used;   /* r6 (scratch, callee-saved) written */

/* Leaf functions (no call, see regvar_leaf): the first VC4_LEAF_ARGS
   parameters that the scan picked stay in their argument register, which
   is then not allocated (r4 and r5 remain), and picked locals take the
   rest of r0-r3; with no other register variable
   and no frame there is nothing to save, and the function is its body
   and "rts", as GCC's. */
#define VC4_LEAF_ARGS 4
static int fn_leaf, argrv_off[VC4_LEAF_ARGS], argrv_reg[VC4_LEAF_ARGS], nb_argrv;

/* Stack arguments lie above the registers the prologue saves, whose
   number gfunc_epilog fixes (r8.. for the register variables). The
   prologue copies each word with a 32-bit "ld rd,(r7+off)" into a frame
   slot or a register variable; the epilog patches off once it knows. */
#define SARG_MAX 32
static int sarg_pos[SARG_MAX], sarg_off[SARG_MAX], sarg_rd[SARG_MAX], nb_sarg;
static int argrv_sz[VC4_LEAF_ARGS];

/* a pending p++ on the pointer register variable rv (vc4_inc_regvar) */
static struct { int rv, d, on; } pinc;
/* the last "mov r,rv; add rv,#d" of an x++ on a register variable: if the
   old value r is dropped (as in "n++;"), the mov goes */
static struct { int pos, add, end, r; unsigned char b[16]; } pi = { -1, -1, -1 };
static void vc4_inc_flush_sv(SValue *extra);

static void vc4_br_add(int pos, int kind, int fuse)
{
    VC4Br *b;
    if (nocode_wanted)
        return;
    if (nb_brs == max_brs) {
        max_brs = max_brs ? 2 * max_brs : 64;
        brs = tcc_realloc(brs, max_brs * sizeof *brs);
    }
    b = &brs[nb_brs++];
    b->pos = pos, b->kind = kind, b->cmp = -1, b->st = 0, b->inv = 0;
    if (fuse && lc.end == pos && vc4_label_ind != pos)
        b->cmp = lc.pos, b->ra = lc.ra, b->rb = lc.rb, b->imm = lc.imm;
}

/* Register variables: locals and parameters whose names tccgen.c's scan
   picked (regvar_ids) live in r8-r23 (callee-saved, saved with r6 and r7)
   instead of their frame slot; regvar_off[i] is the slot (offset) held in
   r8 + i, or REGVAR_FREE. A local's register is free again when its scope
   ends (frame slots are never reused, so a slot names one variable);
   nb_regvar is one more than the highest register used, for the push.
   Only 4-byte scalars, and none in variadic functions or functions with
   stack arguments. */
#define REGVAR_FREE 1   /* no frame slot is at a positive offset */
#define REGVAR_TEMP 3   /* a value kept across a call (vc4_save_regs) */
static int regvar_off[REGVAR_MAX], nb_regvar, regpush_ind;
/* the load size code (vc4_accsz) of each register variable's type: a
   char, short or _Bool variable's register always holds its value zero
   or sign extended, as a load from memory gives it */
static int regvar_sz[REGVAR_MAX];

/* a free register variable index, or -1. r8-r15 have the 16-bit forms
   and the fused compare-and-branch, so they go to the names the scan
   weighted highest (regvar_ids[] is sorted, the first REGVAR_LOW are
   "hot"); the others take r16-r23 first. */
#ifndef REGVAR_LOW
#define REGVAR_LOW 8
#endif
static int vc4_held(int r);

static int vc4_regvar_free_from(int i)
{
    for (; i < REGVAR_MAX; i++)
        if (i >= nb_regvar || regvar_off[i] == REGVAR_FREE
            || (regvar_off[i] == REGVAR_TEMP && !vc4_held(8 + i)))
            return i;
    return -1;
}

static int vc4_regvar_rank(int v)
{
    int i;
    v &= ~SYM_FIELD;
    for (i = 0; i < nb_regvar_ids && regvar_ids[i] != v; i++)
        ;
    return i;
}

static int vc4_regvar_free(int v)
{
    int i = -1;
    if (vc4_regvar_rank(v) >= REGVAR_LOW)
        i = vc4_regvar_free_from(REGVAR_LOW);
    return i >= 0 ? i : vc4_regvar_free_from(0);
}

static int vc4_regvar_name(int v, CType *type)
{
    int i, bt = type->t & VT_BTYPE;
    if (func_var)
        return 0;
    if ((type->t & (VT_VOLATILE | VT_ARRAY | VT_VLA))
        || (bt != VT_INT && bt != VT_PTR && bt != VT_BYTE && bt != VT_SHORT
            && bt != VT_BOOL))
        return 0;
    v &= ~SYM_FIELD;
    for (i = 0; i < nb_regvar_ids; i++)
        if (regvar_ids[i] == v)
            return 1;
    return 0;
}

static int vc4_regvar_wanted(int v, CType *type)
{
    return vc4_regvar_free(v) >= 0 && vc4_regvar_name(v, type);
}

static int vc4_accsz(CType *type, int is_store);

/* take a free register variable for slot fc of name v and type type;
   returns its register */
static int vc4_regvar_take(int v, int fc, CType *type)
{
    int i = vc4_regvar_free(v);
    while (nb_regvar <= i)
        regvar_off[nb_regvar++] = REGVAR_FREE;
    regvar_off[i] = fc;
    regvar_sz[i] = vc4_accsz(type, 0);
    return 8 + i;
}

/* a free one of r0-r3 for a local of a leaf function, or -1: not held by
   a parameter or another local, and not on the value stack (a
   declaration inside a statement expression) */
static int vc4_leaf_reg(void)
{
    int r, i;
    SValue *p;
    if (!fn_leaf || nb_argrv >= VC4_LEAF_ARGS)
        return -1;
    for (r = 0; r < VC4_LEAF_ARGS; r++) {
        for (i = 0; i < nb_argrv && argrv_reg[i] != r; i++)
            ;
        if (i < nb_argrv)
            continue;
        for (p = vc4_vstack(); p <= vtop; p++)
            if ((p->r & VT_VALMASK) == r || p->r2 == r)
                break;
        if (p > vtop)
            return r;
    }
    return -1;
}

/* register r is held by an entry of the value stack */
static int vc4_held(int r)
{
    SValue *p;
    for (p = vc4_vstack(); p <= vtop; p++)
        if ((p->r & VT_VALMASK) == r || p->r2 == r)
            return 1;
    return 0;
}

/* an allocatable register other than busy that nothing on the value stack
   holds, or -1 */
static int vc4_free_tmp(int busy)
{
    int r;
    SValue *p;
    for (r = 5; r >= 0; r--) {
        if (r == busy || !(reg_classes[r] & RC_INT))
            continue;
        for (p = vc4_vstack(); p <= vtop; p++)
            if ((p->r & VT_VALMASK) == r || p->r2 == r)
                break;
        if (p > vtop)
            return r;
    }
    return -1;
}

ST_FUNC void vc4_local_var(Sym *sym)
{
    int r;
    if (!vc4_regvar_name(sym->v, &sym->type))
        return;
    /* in a leaf, r0-r3 first: then often nothing needs saving */
    if ((r = vc4_leaf_reg()) >= 0) {
        argrv_off[nb_argrv] = sym->c;
        argrv_sz[nb_argrv] = vc4_accsz(&sym->type, 0);
        argrv_reg[nb_argrv++] = r;
        reg_classes[r] &= ~RC_INT;
    } else if (vc4_regvar_wanted(sym->v, &sym->type)) {
        vc4_regvar_take(sym->v, sym->c, &sym->type);
    }
}

/* the end of a scope: the registers of its locals (syms from top down to
   bottom) are free, unless the value stack still refers to the variable
   (the result of a statement expression) */
ST_FUNC void vc4_scope_end(Sym *top, Sym *bottom)
{
    Sym *s;
    SValue *p;
    int i;

    vc4_inc_flush_sv(NULL);   /* a pending p++ writes the register */
    for (s = top; s && s != bottom; s = s->prev) {
        if ((s->r & VT_VALMASK) != VT_LOCAL || s->c >= 0)
            continue;
        for (i = 0; i < nb_regvar && regvar_off[i] != s->c; i++)
            ;
        if (i == nb_regvar)
            continue;
        for (p = vc4_vstack(); p <= vtop; p++)
            if ((p->r & VT_VALMASK) == VT_LOCAL && p->c.i == s->c)
                break;
        if (p > vtop)
            regvar_off[i] = REGVAR_FREE;
    }
}

/* the load size code of the register variable in slot fc */
static int vc4_slot_sz(int fc)
{
    int i;
    for (i = 0; i < nb_argrv; i++)
        if (argrv_off[i] == fc)
            return argrv_sz[i];
    for (i = 0; i < nb_regvar; i++)
        if (regvar_off[i] == fc)
            return regvar_sz[i];
    return VC4_LD;
}

static int vc4_slot_reg(int fc)
{
    int i;
    for (i = 0; i < nb_argrv; i++)
        if (argrv_off[i] == fc)
            return argrv_reg[i];
    for (i = 0; i < nb_regvar; i++)
        if (regvar_off[i] == fc)
            return 8 + i;
    return -1;
}

/* the register of a register variable used as an operand, or -1 */
static int vc4_regvar_of(SValue *sv)
{
    int bt = sv->type.t & VT_BTYPE;
    int r;
    if (sv->r != (VT_LOCAL | VT_LVAL)
        || !(bt == VT_INT || bt == VT_PTR || bt == VT_BYTE || bt == VT_SHORT
             || bt == VT_BOOL))
        return -1;
    r = vc4_slot_reg(sv->c.i);
    /* read as its own type (not through a cast lvalue such as
       (uint8_t)v): the register is the value */
    if (r >= 0 && vc4_accsz(&sv->type, 0) != vc4_slot_sz(sv->c.i))
        return -1;
    if (r >= 0 && pinc.on && r == pinc.rv)
        vc4_inc_flush_sv(NULL);   /* p is read: p++ first */
    return r;
}

/* an operand that is a register used as it is: a register variable, or
   a value in r8-r23 (kept across a call, or a pointer's old value) */
static int vc4_opreg(SValue *sv)
{
    int r = vc4_regvar_of(sv), bt = sv->type.t & VT_BTYPE;
    if (r >= 0)
        return r;
    r = sv->r & VT_VALMASK;
    if (!(sv->r & (VT_LVAL | VT_SYM)) && r >= 8 && r < 8 + REGVAR_MAX
        && sv->r2 >= VT_CONST && bt != VT_LLONG && !is_float(bt))
        return r;
    return -1;
}

/* a widening cast of a char, short or _Bool register variable (as for
   the integer promotions): its register already holds the value
   extended, so it is the cast's value, with no copy (as for
   vc4_indir_regvar, the variable is not written before the value is
   used) */
ST_FUNC int vc4_widen_regvar(void)
{
    int r = vc4_regvar_of(vtop);
    if (r < 0 || nocode_wanted)
        return 0;
    vtop->r = r;
    vtop->r2 = VT_CONST;
    vtop->c.i = 0;
    vtop->sym = NULL;
    return 1;
}

/* indir() of a register variable p: *p is an lvalue in p's register,
   with no copy (p is not written before the lvalue is used: that would
   be an unsequenced access in C) */
ST_FUNC int vc4_indir_regvar(void)
{
    int r = vc4_regvar_of(vtop);
    if (r < 0 || nocode_wanted)
        return 0;
    vtop->r = r;
    vtop->r2 = VT_CONST;
    vtop->c.i = 0;
    vtop->sym = NULL;
    return 1;
}

static void o16(unsigned h)
{
    int ind1 = ind + 2;
    if (nocode_wanted)
        return;
    if (ind1 > cur_text_section->data_allocated)
        section_realloc(cur_text_section, ind1);
    write16le(cur_text_section->data + ind, h);
    ind = ind1;
}

ST_FUNC void o(unsigned int c)
{
    o16(c);
}


/* ---- small helpers that pick the shortest form ---- */

/* the last "mov rd,rs" emitted: a "mov rs,rd" right after it (no label
   between, its bytes still there) is dropped */
static struct { int pos, end, rd, rs; unsigned char b[4]; } lm = { -1, -1 };

/* "mov rd,rs" as written (the assembler): always emitted */
static void vc4_mov_reg_asm(int rd, int rs)
{
    if (VC4_FAST(rd) && VC4_FAST(rs))
        vc4_alu16(VC4_MOV, rd, rs);
    else
        vc4_alu32(VC4_MOV, VC4_AL, rd, 0, rs);
}

static void vc4_mov_reg(int rd, int rs)
{
    if (rd == rs)
        return;
    if (lm.end == ind && lm.rd == rs && lm.rs == rd && vc4_label_ind != ind
        && !nocode_wanted
        && !memcmp(cur_text_section->data + lm.pos, lm.b, lm.end - lm.pos))
        return;
    lm.pos = ind;
    if (VC4_FAST(rd) && VC4_FAST(rs))
        vc4_alu16(VC4_MOV, rd, rs);
    else
        vc4_alu32(VC4_MOV, VC4_AL, rd, 0, rs);
    if (nocode_wanted) {
        lm.end = -1;
        return;
    }
    lm.end = ind, lm.rd = rd, lm.rs = rs;
    memcpy(lm.b, cur_text_section->data + lm.pos, ind - lm.pos);
}

static void vc4_mov_imm(int rd, int32_t v)
{
    if (VC4_FAST(rd) && v >= 0 && v < 32)
        vc4_alu16i(VC4_MOV, rd, v);
    else if (VC4_FITS_S(v, 16))
        vc4_alu32i16(VC4_MOV, rd, v);
    else
        vc4_mov48(rd, v);
}

/* rd = rs zero or sign extended for load size code sz (rd == rs: in place) */
static void vc4_norm(int rd, int rs, int sz)
{
    int op, n;
    switch (sz) {
    case VC4_LDB: op = VC4_BMASK, n = 8; break;
    case VC4_LDSB: op = VC4_SIGNEXT, n = 7; break;
    case VC4_LDH: op = VC4_BMASK, n = 16; break;
    case VC4_LDSH: op = VC4_SIGNEXT, n = 15; break;
    default: vc4_mov_reg(rd, rs); return;
    }
    if (rd == rs && VC4_FAST(rd))
        vc4_alu16i(op, rd, n);
    else
        vc4_alu32i(op, VC4_AL, rd, rs, n);
}

/* rd = ra + v */
static void vc4_add_imm(int rd, int ra, int32_t v)
{
    if (ra == FP)
        fp_used = 1;
    if (rd == ra) {
        if (v == 0)
            return;
        if (VC4_FAST(rd) && v > 0 && v < 32) {
            vc4_alu16i(VC4_ADD, rd, v);
            return;
        }
        if (VC4_FAST(rd) && v < 0 && v > -32) {
            vc4_alu16i(VC4_SUB, rd, -v);
            return;
        }
    }
    if (VC4_FITS_S(v, 6))
        vc4_alu32i(VC4_ADD, VC4_AL, rd, ra, v);
    else if (rd == ra && VC4_FITS_S(v, 16))
        vc4_alu32i16(VC4_ADD, rd, v);
    else
        vc4_add_ri(rd, ra, v);
}

static void vc4_ldst(int sz, int rd, int base, int32_t off)
{
    if (base == FP)
        fp_used = 1;
    if ((sz == VC4_LD || sz == VC4_ST) && base == VC4_SP && VC4_FAST(rd)
        && off >= 0 && off <= 124 && !(off & 3))
        vc4_ldst16_sp(sz == VC4_ST, rd, off);
    else if (off == 0 && VC4_FAST(rd) && VC4_FAST(base))
        vc4_ldst16(sz, rd, base);
    else if ((sz == VC4_LD || sz == VC4_ST) && VC4_FAST(rd) && VC4_FAST(base)
             && off >= 0 && off <= 60 && !(off & 3))
        vc4_ldst16_off(sz == VC4_ST, rd, base, off);
    else if (VC4_FITS_S(off, 12))
        vc4_ldst32(sz, rd, base, off);
    else if (VC4_FITS_S(off, 27))
        vc4_ldst48(sz, rd, base, off);
    else
        tcc_error("VC4: load/store offset out of range");
}

/* rd = &sym + addend */
static void vc4_sym_addr(int rd, Sym *sym, int addend)
{
    greloca(cur_text_section, sym, ind, R_VC4_IMM32, addend);
    vc4_mov48(rd, 0);
}

static int vc4_cc(int op)
{
    switch (op) {
    case TOK_EQ:  return VC4_EQ;
    case TOK_NE:  return VC4_NE;
    case TOK_ULT: return VC4_LO;
    case TOK_UGE: return VC4_HS;
    case TOK_ULE: return VC4_LS;
    case TOK_UGT: return VC4_HI;
    case TOK_LT:  return VC4_LT;
    case TOK_GE:  return VC4_GE;
    case TOK_LE:  return VC4_LE;
    case TOK_GT:  return VC4_GT;
    }
    tcc_error("VC4: unknown condition %d", op);
    return VC4_AL;
}

/* access size code for a load (sign from the type) or a store */
static int vc4_accsz(CType *type, int is_store)
{
    int align, size = type_size(type, &align);
    int bt = type->t & VT_BTYPE;
    int uns = (type->t & VT_UNSIGNED) || bt == VT_BOOL;

    /* a long long moves one word at a time: tccgen.c spills and loads
       its register pair with two accesses of its type (as on ARM) */
    if (bt == VT_PTR || bt == VT_FUNC || bt == VT_LLONG)
        size = 4;
    switch (size) {
    case 1: return is_store ? VC4_STB : uns ? VC4_LDB : VC4_LDSB;
    case 2: return is_store ? VC4_STH : uns ? VC4_LDH : VC4_LDSH;
    case 4: return is_store ? VC4_ST : VC4_LD;
    }
    tcc_error("VC4: %d-byte loads and stores not supported yet", size);
    return 0;
}

/* ---- jumps ----
   Forward jumps are 32-bit "b<cc> pcrel23". While unresolved, the offset
   field of each holds the address of the next jump in the chain (0 ends it);
   the condition stays in place. */

static void vc4_put_bcc32(int pos, int cc, int off)
{
    unsigned char *p = cur_text_section->data + pos;
    uint32_t o = (uint32_t)(off >> 1) & 0x7fffff;
    write16le(p, 0x9000 | cc << 8 | (o >> 16));
    write16le(p + 2, o);
}

static int vc4_chain_next(int pos, int *cc)
{
    unsigned char *p = cur_text_section->data + pos;
    unsigned h0 = read16le(p), h1 = read16le(p + 2);
    if (cc)
        *cc = (h0 >> 8) & 15;
    return (int)(((h0 & 0x7f) << 16 | h1) << 1);
}

ST_FUNC void gsym_addr(int t, int a)
{
    int cc, next;
    if (t && a == ind) {
        if (pinc.on) {
            vc4_inc_flush_sv(NULL);   /* on the path falling into the label */
            a = ind;
        }
        vc4_label_ind = ind;
    }
    while (t) {
        next = vc4_chain_next(t, &cc);
        if (!VC4_FITS_S(a - t, 24))
            tcc_error("VC4: branch out of range");
        vc4_put_bcc32(t, cc, a - t);
        t = next;
    }
}

static int vc4_gjmp_cc(int cc, int t)
{
    int r;
    if (nocode_wanted)
        return t;
    vc4_inc_flush_sv(NULL);
    r = ind;
    o16(0);
    o16(0);
    vc4_put_bcc32(r, cc, t);
    vc4_br_add(r, BR_B32, cc != VC4_AL);
    return r;
}

ST_FUNC int gjmp(int t)
{
    return vc4_gjmp_cc(VC4_AL, t);
}

ST_FUNC int gjmp_cond(int op, int t)
{
    return vc4_gjmp_cc(vc4_cc(op), t);
}

ST_FUNC void gjmp_addr(int a)
{
    int r, pos;
    vc4_inc_flush_sv(NULL);
    pos = ind, r = a - ind;
    if (r >= -128 && r < 128) {
        vc4_bcc16(VC4_AL, r);
        vc4_br_add(pos, BR_B16, 0);
    } else {
        vc4_bcc32(VC4_AL, r);
        vc4_br_add(pos, BR_B32, 0);
    }
}

ST_FUNC int gjmp_append(int n, int t)
{
    int n1, n2, cc;
    if (n) {
        n1 = n;
        while ((n2 = vc4_chain_next(n1, NULL)))
            n1 = n2;
        vc4_chain_next(n1, &cc);
        vc4_put_bcc32(n1, cc, t);
        t = n;
    }
    return t;
}

ST_FUNC void gen_fill_nops(int bytes)
{
    if (bytes & 1)
        tcc_error("VC4: odd code alignment");
    while (bytes > 0) {
        vc4_nop();
        bytes -= 2;
    }
}

/* ---- retargeting into register variables ----
   "op rT,..; mov rV,rT" for a store into a register variable becomes
   "op rV,..": the last instruction that computed a fresh register is
   remembered here, and store() emits it again with rV as target. */

/* LA_LD: a load, size code in b; LA_SYM: "mov rd,#sym" (a relocation
   at pos, so it is patched in place) */
enum { LA_ALU = 1, LA_ALUI, LA_ADD48, LA_MOVI, LA_MOV, LA_LD, LA_SYM };
static struct { int pos, end, rd, kind, op, a, b; int32_t c; } la = { -1, -1 };

static void la_set(int pos, int rd, int kind, int op, int a, int b, int32_t c)
{
    if (op == VC4_CMP || op == VC4_BTEST || nocode_wanted)
        return;
    la.pos = pos, la.end = ind, la.rd = rd, la.kind = kind;
    la.op = op, la.a = a, la.b = b, la.c = c;
}

static int la_retarget(int r, int rv)
{
    if (la.end != ind || la.rd != r || vc4_label_ind == ind || nocode_wanted)
        return 0;
    /* nothing follows the instruction: emit it again at its place, its
       length may change */
    ind = la.pos;
    switch (la.kind) {
    case LA_ALU: vc4_alu32(la.op, VC4_AL, rv, la.a, la.b); break;
    case LA_ALUI: vc4_alu32i(la.op, VC4_AL, rv, la.a, la.c); break;
    case LA_ADD48: vc4_add_ri(rv, la.a, la.c); break;
    case LA_MOVI: vc4_mov_imm(rv, la.c); break;
    case LA_MOV: vc4_mov_reg(rv, la.a); break;
    case LA_LD: vc4_ldst(la.b, rv, la.a, la.c); break;
    case LA_SYM:
        write16le(cur_text_section->data + la.pos, 0xe800 | rv);
        ind = la.end;
        break;
    }
    la.end = -1;
    return 1;
}

/* ---- fused loop branches ----
   "add rd,#i; cmp rd,rs; b<cc> top" at the bottom of a loop becomes one
   "addcmpb<cc> rd,#i,rs,top" (i = 0: "b<cc> rd,rs,top"), as GCC does:
   rd, rs in r0-r15, i in -8..7, top within 10 bits of halfwords. A
   compare with a constant 0..63 gives "addcmpb<cc> rd,#i,#imm,top", top
   within 8 bits of halfwords. */

static struct { int pos, end, rd, d; } li = { -1, -1 };

static void lc_set(int pos, int ra, int rb)
{
    lc.pos = pos, lc.end = ind, lc.ra = ra, lc.rb = rb, lc.imm = 0;
}

static void lc_set_imm(int pos, int ra, int imm)
{
    lc.pos = pos, lc.end = ind, lc.ra = ra, lc.rb = -1, lc.imm = imm;
}

/* ---- single-bit tests ----
   "r = src & (1 << n)" (and, or bmask r,1 for bit 0) right before a
   compare of r with 0 for == or != becomes "btest src,n": the flags are
   the same for eq/ne, and r is not needed after the compare (GCC's
   btest; tinycc #13). lb remembers the last such instruction. */

static struct { int pos, end, r, src, bit; } lb = { -1, -1 };

static void lb_set(int pos, int r, int src, int vop, int32_t c)
{
    int n = 0;
    if (vop == VC4_BMASK && c == 1)
        n = 0;
    else if (vop == VC4_AND && c && !(c & (c - 1)))
        while ((uint32_t)c >> n != 1)
            n++;
    else
        return;
    lb.pos = pos, lb.end = ind, lb.r = r, lb.src = src, lb.bit = n;
}

/* the compare "r ==/!= 0" in place of the and that computed r: emit
   btest on its source instead and return 1 */
static int lb_btest(int op, int r)
{
    SValue *p;
    if (lb.end != ind || lb.r != r || vc4_label_ind == ind || nocode_wanted
        || (op != TOK_EQ && op != TOK_NE))
        return 0;
    for (p = vc4_vstack(); p < vtop - 1; p++)
        if ((p->r & VT_VALMASK) == r || p->r2 == r)
            return 0;
    ind = lb.pos;
    if (VC4_FAST(lb.src))
        vc4_alu16i(VC4_BTEST, lb.src, lb.bit);
    else
        vc4_alu32i(VC4_BTEST, VC4_AL, 0, lb.src, lb.bit);
    lb.end = la.end = lc.end = -1;
    return 1;
}

ST_FUNC int vc4_loop_branch(int c)
{
    int start, off, imm = 0, rd, rs;

    vc4_inc_flush_sv(NULL);
    rd = lc.ra, rs = lc.rb;
    if (vtop->r != VT_CMP || vtop->jtrue || vtop->jfalse || nocode_wanted
        || vtop->cmp_op <= 1 || lc.end != ind || vc4_label_ind == ind
        || rd > 15 || rs > 15 || (rs < 0 && (lc.imm < 0 || lc.imm > 63)))
        return 0;
    start = lc.pos;
    if (li.end == lc.pos && li.rd == rd && vc4_label_ind != lc.pos)
        start = li.pos, imm = li.d;
    off = (c - start) >> 1;
    if (rs >= 0 ? off < -512 || off > 511 : off < -128 || off > 127)
        return 0;
    ind = start;
    if (rs >= 0)
        vc4_addcmpb_reg(vc4_cc(vtop->cmp_op), rd, imm, rs, off * 2);
    else
        vc4_addcmpb_imm(vc4_cc(vtop->cmp_op), rd, imm, lc.imm, off * 2);
    vc4_br_add(start, rs >= 0 ? BR_CREG : BR_CIMM, 0);
    lc.end = li.end = -1;
    vtop--;
    return 1;
}

/* ---- postponed p++ on pointer register variables ----
   "*p++ = v" and "v = *p++" with p in a register become one
   "st/ld v,(rp++)" (as GCC's auto-inc-dec). p++ leaves the old value on
   the value stack as the register rp itself and the increment pending;
   a load or store through it with the pointer's access size folds the
   increment in. Anything else that could see p (a read or write of p, a
   jump, a label, a call, the end of the statement or a dropped value)
   first emits the increment, after copying the old value where the
   value stack still holds it. */

static int vc4_inc_refs(SValue *skip)
{
    SValue *p;
    int n = 0;
    for (p = vc4_vstack(); p <= vtop; p++)
        if (p != skip && ((p->r & VT_VALMASK) == pinc.rv || p->r2 == pinc.rv))
            n++;
    return n;
}

static int vc4_on_vstack(SValue *sv)
{
    return sv >= vc4_vstack() && sv <= vtop;
}

static void vc4_inc_fix(SValue *p, int *r)
{
    if ((p->r & VT_VALMASK) != pinc.rv && p->r2 != pinc.rv)
        return;
    if (*r < 0) {
        *r = get_reg(RC_INT);
        vc4_mov_reg(*r, pinc.rv);
    }
    if ((p->r & VT_VALMASK) == pinc.rv)
        p->r = (p->r & ~VT_VALMASK) | *r;
    if (p->r2 == pinc.rv)
        p->r2 = *r;
}

static void vc4_inc_flush_sv(SValue *extra)
{
    SValue *p;
    int r = -1, cmp_len = 0;
    unsigned char cmp[8];

    if (!pinc.on || nocode_wanted)
        return;
    pinc.on = 0;
    /* a compare right before: keep it next to its branch, in case the
       increment touches the flags */
    if (lc.end == ind && vc4_label_ind != ind && ind - lc.pos <= 8) {
        cmp_len = ind - lc.pos;
        memcpy(cmp, cur_text_section->data + lc.pos, cmp_len);
        ind = lc.pos;
    }
    for (p = vc4_vstack(); p <= vtop; p++)
        vc4_inc_fix(p, &r);
    if (extra && !vc4_on_vstack(extra))
        vc4_inc_fix(extra, &r);
    li.pos = ind;
    vc4_add_imm(pinc.rv, pinc.rv, pinc.d);
    li.end = ind, li.rd = pinc.rv, li.d = pinc.d;
    if (cmp_len) {
        int i;
        lc.pos = ind;
        for (i = 0; i < cmp_len; i += 2)
            o16(read16le(cmp + i));
        lc.end = ind;
        li.end = -1;
    }
    la.end = -1;
}

ST_FUNC void vc4_inc_flush(void)
{
    vc4_inc_flush_sv(NULL);
}

/* vpop: a dropped p++ (as in "p++;") still increments p */
ST_FUNC void vc4_vpop(void)
{
    if (pi.end == ind && !nocode_wanted && vtop->r == pi.r
        && vtop->r2 >= VT_CONST && vc4_label_ind != ind
        && !memcmp(cur_text_section->data + pi.pos, pi.b, pi.end - pi.pos)) {
        /* "n++;": only the add */
        int n = pi.end - pi.add;
        memmove(cur_text_section->data + pi.pos,
                cur_text_section->data + pi.add, n);
        ind = pi.pos + n;
        if (li.end == pi.end)
            li.pos = pi.pos, li.end = ind;
        la.end = lm.end = pi.end = -1;
        vtop->r = VT_CONST;
        return;
    }
    if (pinc.on && !nocode_wanted
        && ((vtop->r & VT_VALMASK) == pinc.rv || vtop->r2 == pinc.rv)) {
        vtop->r = vtop->r2 = VT_CONST;
        vc4_inc_flush_sv(NULL);
    }
}

ST_FUNC void vc4_note_asm(void)
{
    vc4_inc_flush_sv(NULL);
    fn_asm = 1;
    fp_used = r6_used = 1;   /* the asm may use r6, r7 */
}

/* &&label: the label's address goes into data or code through a symbol
   that tccgen.c defines only after gfunc_epilog(), so vc4_relax() cannot
   see it; the function keeps its code as emitted */
ST_FUNC void vc4_note_label_addr(void)
{
    fn_asm = 1;
}

/* access size in bytes of a load/store size code */
static int vc4_sz_bytes(int sz)
{
    return sz == VC4_LD || sz == VC4_ST ? 4
         : sz == VC4_LDH || sz == VC4_STH || sz == VC4_LDSH ? 2 : 1;
}

/* ---- loads and stores ---- */

ST_FUNC void load(int r, SValue *sv)
{
    int fr = sv->r, v = fr & VT_VALMASK, fc = sv->c.i;

    if ((fr & VT_LVAL) && v == VT_CONST && !(fr & VT_SYM))
        vc4_hw_mark();

    if (pinc.on && !nocode_wanted) {
        if (v == pinc.rv && (fr & VT_LVAL) && vc4_on_vstack(sv)
            && !vc4_inc_refs(sv)) {
            int sz = vc4_accsz(&sv->type, 0);
            if (vc4_sz_bytes(sz) == pinc.d) {
                /* v = *p++ */
                pinc.on = 0;
                vc4_ldst_postinc(sz == VC4_LDSB ? VC4_LDB
                                 : sz == VC4_LDSH ? VC4_LDH : sz, r, pinc.rv);
                if (sz == VC4_LDSB || sz == VC4_LDSH)
                    vc4_alu16i(VC4_SIGNEXT, r, sz == VC4_LDSB ? 7 : 15);
                return;
            }
        }
        if (((fr & VT_LVAL) && v == pinc.rv) || (v & ~1) == VT_JMP
            || (v == VT_LOCAL && vc4_slot_reg(fc) == pinc.rv)) {
            vc4_inc_flush_sv(sv);
            fr = sv->r, v = fr & VT_VALMASK;
        }
    }

    if ((v == VT_LOCAL || v == VT_LLOCAL) && vc4_slot_reg(fc) >= 0) {
        int rr = vc4_slot_reg(fc), sz, sh;
        if (v == VT_LLOCAL || !(fr & VT_LVAL)) {
            if (nocode_wanted)   /* as in store() */
                return;
            tcc_error("VC4: internal: register variable used as memory");
        }
        /* a cast lvalue such as (uint8_t)v reads the low bytes
           (little-endian): move, then zero or sign extend */
        sz = vc4_accsz(&sv->type, 0);
        {
            int pos = ind;
            vc4_mov_reg(r, rr);
            if (sz == VC4_LD || sz == vc4_slot_sz(fc))
                la_set(pos, r, LA_MOV, VC4_MOV, rr, 0, 0);
        }
        sh = sz == vc4_slot_sz(fc) ? 0   /* the register holds it so */
           : (sz == VC4_LDB || sz == VC4_LDSB) ? 8
           : (sz == VC4_LDH || sz == VC4_LDSH) ? 16 : 0;
        if (sh) {
            if (sz == VC4_LDSB || sz == VC4_LDSH)
                vc4_alu16i(VC4_SIGNEXT, r, sh - 1);
            else
                vc4_alu16i(VC4_BMASK, r, sh);
        }
        return;
    }
    if (fr & VT_LVAL) {
        int base = r, off = 0, sz = vc4_accsz(&sv->type, 0);
        if (v == VT_LOCAL) {
            base = FP, off = fc + VC4_FP_BIAS;
            if (sz == VC4_LD && ind == st_end && vc4_label_ind != ind
                && off == st_off && !(sv->type.t & VT_VOLATILE)) {
                vc4_mov_reg(r, st_reg);
                return;
            }
        } else if (v == VT_LLOCAL) {
            vc4_ldst(VC4_LD, r, FP, fc + VC4_FP_BIAS);
        } else if (v == VT_CONST) {
            if (fr & VT_SYM) {
                /* global: one 48-bit "ld rd,(pc+sym)" as GCC does */
                greloca(cur_text_section, sv->sym, ind, R_VC4_PCREL27, fc);
                if (sz == VC4_LDSB) {
                    vc4_ldst48(VC4_LDB, r, VC4_PC, 0);
                    vc4_alu16i(VC4_SIGNEXT, r, 7);
                } else {
                    vc4_ldst48(sz, r, VC4_PC, 0);
                }
                return;
            }
            vc4_mov_imm(r, fc);
        } else if (v < VT_CONST) {
            base = v;
            /* "add rB,ra,#c; ld rd,(rB)" -> "ld rd,(ra+c)" when rB is
               used nowhere else (p->field, p[3]) */
            if (sv == vtop && la.end == ind && la.rd == v && la.op == VC4_ADD
                && (la.kind == LA_ALUI || la.kind == LA_ADD48)
                && vc4_label_ind != ind && !nocode_wanted) {
                SValue *p;
                for (p = vc4_vstack(); p < vtop; p++)
                    if ((p->r & VT_VALMASK) == v || p->r2 == v)
                        break;
                if (p == vtop) {
                    ind = la.pos;
                    la.end = lm.end = -1;
                    base = la.a, off = la.c;
                }
            }
            /* "add rB,ra,rb; ldb rd,(rB)" -> "ldb rd,(ra+rb)" when rB
               is used nowhere else */
            if ((sz == VC4_LDB || sz == VC4_LDSB) && sv == vtop
                && la.end == ind && la.kind == LA_ALU && la.op == VC4_ADD
                && la.rd == v && vc4_label_ind != ind && !nocode_wanted) {
                SValue *p;
                for (p = vc4_vstack(); p < vtop; p++)
                    if ((p->r & VT_VALMASK) == v || p->r2 == v)
                        break;
                if (p == vtop) {
                    ind = la.pos;
                    la.end = -1;
                    VC4_EMIT16(0xa080 | r);
                    VC4_EMIT16(la.a << 11 | 0x0700 | la.b);
                    if (sz == VC4_LDSB)
                        vc4_alu16i(VC4_SIGNEXT, r, 7);
                    return;
                }
            }
        } else {
            tcc_error("VC4: load: unhandled lvalue %x", fr);
        }
        if (sz == VC4_LDSB) {
            /* GCC uses the 32-bit ldsb, but resim does not know it: ldb
               and a 16-bit signext */
            vc4_ldst(VC4_LDB, r, base, off);
            vc4_alu16i(VC4_SIGNEXT, r, 7);
        } else {
            int pos = ind;
            vc4_ldst(sz, r, base, off);
            la_set(pos, r, LA_LD, VC4_MOV, base, sz, off);
        }
    } else if (v == VT_CONST) {
        if (is_float(sv->type.t))
            tcc_error("VC4: floating point not supported yet");
        if (fr & VT_SYM) {
            int pos = ind;
            vc4_sym_addr(r, sv->sym, fc);
            la_set(pos, r, LA_SYM, VC4_MOV, 0, 0, 0);
        } else {
            int pos = ind;
            vc4_mov_imm(r, fc);
            la_set(pos, r, LA_MOVI, VC4_MOV, 0, 0, fc);
        }
    } else if (v == VT_LOCAL) {
        vc4_add_imm(r, FP, fc + VC4_FP_BIAS);
    } else if (v < VT_CONST) {
        vc4_mov_reg(r, v);
    } else if (v == VT_CMP) {
        int cc = vc4_cc(sv->cmp_op);
        vc4_alu32i(VC4_MOV, cc ^ 1, r, 0, 0);
        vc4_alu32i(VC4_MOV, cc, r, 0, 1);
    } else if ((v & ~1) == VT_JMP) {
        int t = v & 1, pos;
        vc4_mov_imm(r, t);
        pos = ind;
        vc4_bcc16(VC4_AL, 4);  /* skip the next 16-bit insn */
        vc4_br_add(pos, BR_B16, 0);
        gsym(fc);
        vc4_mov_imm(r, t ^ 1);
    } else {
        tcc_error("VC4: load: unhandled value %x", fr);
    }
}

ST_FUNC void store(int r, SValue *sv)
{
    int fr = sv->r & VT_VALMASK, fc = sv->c.i;
    int base, off = 0, sz;

    if ((sv->type.t & VT_BTYPE) == VT_STRUCT)
        tcc_error("VC4: struct store");
    sz = vc4_accsz(&sv->type, 1);
    if ((sv->r & VT_LVAL) && fr == VT_CONST && !(sv->r & VT_SYM))
        vc4_hw_mark();
    if (pinc.on && !nocode_wanted) {
        if (fr == pinc.rv && (sv->r & VT_LVAL) && r != pinc.rv
            && vc4_sz_bytes(sz) == pinc.d && vc4_on_vstack(sv)
            && !vc4_inc_refs(sv)) {
            /* *p++ = v */
            pinc.on = 0;
            vc4_ldst_postinc(sz, r, pinc.rv);
            return;
        }
        if (fr == pinc.rv || ((fr == VT_LOCAL || fr == VT_LLOCAL)
                              && vc4_slot_reg(fc) == pinc.rv)) {
            vc4_inc_flush_sv(sv);
            fr = sv->r & VT_VALMASK;
        }
    }
    if ((fr == VT_LOCAL || fr == VT_LLOCAL) && vc4_slot_reg(fc) >= 0) {
        int rv = vc4_slot_reg(fc), dsz = vc4_slot_sz(fc);
        if (fr == VT_LLOCAL || vc4_accsz(&sv->type, 0) != dsz) {
            /* a compound literal in typeof or sizeof gets size 0 and may
               sit on a register variable's slot; no code is made */
            if (nocode_wanted)
                return;
            tcc_error("VC4: internal: register variable used as memory");
        }
        if (dsz != VC4_LD) {
            /* char, short, _Bool: kept extended. A constant is stored
               extended at once */
            /* (a cast to the variable's type may still be pending:
               VT_MUSTCAST; the extension below is that cast) */
            if (sv == vtop - 1 && vtop->r == r && la.kind == LA_LD
                && la.b == dsz && la_retarget(r, rv)) {
                ;   /* loaded straight into the variable */
            } else if (sv == vtop - 1 && (vtop->r & VT_VALMASK) == r && la.end == ind
                && la.rd == r && la.kind == LA_MOVI && vc4_label_ind != ind
                && !nocode_wanted) {
                int32_t c = la.c;
                c = dsz == VC4_LDB ? (uint8_t)c : dsz == VC4_LDSB ? (int8_t)c
                  : dsz == VC4_LDH ? (uint16_t)c : (int16_t)c;
                ind = la.pos;
                la.end = lm.end = -1;
                vc4_mov_imm(rv, c);
            } else {
                vc4_norm(rv, r, dsz);
                la.end = -1;
            }
            if (sv == vtop - 1 && (vtop->r & VT_VALMASK) == r) {
                /* the assignment's value is the variable's now */
                vtop->r = VT_LOCAL | VT_LVAL;
                vtop->r2 = VT_CONST;
                vtop->c.i = fc;
                vtop->type = sv->type;
                vtop->sym = sv->sym;
            }
            return;
        }
        if (sv == vtop - 1 && vtop->r == r && la_retarget(r, rv)) {
            /* the stored value is now the variable itself */
            vtop->r = VT_LOCAL | VT_LVAL;
            vtop->r2 = VT_CONST;
            vtop->c.i = fc;
            vtop->type = sv->type;
            vtop->sym = sv->sym;
            return;
        }
        vc4_mov_reg(rv, r);
        return;
    }
    if (fr == VT_LOCAL) {
        base = FP, off = fc + VC4_FP_BIAS;
    } else if (fr == VT_LLOCAL) {
        vc4_ldst(VC4_LD, TREG_R6, FP, fc + VC4_FP_BIAS);
        base = TREG_R6;
        r6_used = 1;
    } else if (fr == VT_CONST) {
        if (sv->r & VT_SYM) {
            greloca(cur_text_section, sv->sym, ind, R_VC4_PCREL27, fc);
            vc4_ldst48(sz, r, VC4_PC, 0);
            return;
        }
        /* a fixed address (a hardware register): in a leaf a free
           temporary instead of r6, which would have to be saved */
        base = fn_leaf ? vc4_free_tmp(r) : -1;
        if (base < 0)
            base = TREG_R6, r6_used = 1;
        vc4_mov_imm(base, fc);
    } else if (fr < VT_CONST) {
        base = fr;
    } else {
        tcc_error("VC4: store: unhandled lvalue %x", sv->r);
        return;
    }
    vc4_ldst(sz, r, base, off);
    if (fr == VT_LOCAL && sz == VC4_ST && !nocode_wanted
        && !(sv->type.t & VT_VOLATILE))
        st_end = ind, st_reg = r, st_off = off;
}

/* ---- calls ---- */

static void vc4_check_arg_type(CType *type)
{
    int bt = type->t & VT_BTYPE;
    if (bt == VT_STRUCT || bt == VT_LLONG || is_float(bt))
        tcc_error("VC4: struct, long long and float arguments not supported yet");
}

static void gcall_or_jmp(int is_call)
{
    if ((vtop->r & (VT_VALMASK | VT_LVAL)) == VT_CONST && (vtop->r & VT_SYM)) {
        greloca(cur_text_section, vtop->sym, ind,
                is_call ? R_VC4_PCREL27_MUL2 : R_VC4_PCREL23_MUL2, vtop->c.i);
        if (is_call)
            vc4_bl32(0);
        else
            vc4_bcc32(VC4_AL, 0);
    } else {
        load(TREG_R6, vtop);
        if (is_call)
            vc4_bl_reg(TREG_R6);
        else
            vc4_b_reg(TREG_R6);
    }
}

/* argument i goes into ri: another value there (an argument not yet
   placed, or a value below the call) moves to a free register instead
   of the frame, to its own argument register if that is free */

static void vc4_free_arg_reg(int i, int nb_args)
{
    SValue *p;
    int t;
    /* a call that is never run (the right side of 3 || f(x)): its moves
       are not emitted, so the value stack must not record them */
    if (nocode_wanted)
        return;
    for (p = vc4_vstack(); p < vtop; p++) {
        if ((p->r & VT_VALMASK) != i && p->r2 != i)
            continue;
        /* a value below the call: straight to where it survives the call */
        if (p <= vtop - nb_args && vc4_keep_reg(p, vtop - 1))
            return;
        t = vc4_free_tmp(i);
        if (t < 0 || (vtop->r & VT_VALMASK) == t || vtop->r2 == t)
            return;   /* tccgen.c's get_reg() spills it */
        vc4_mov_reg(t, i);
        for (; p < vtop; p++) {
            if ((p->r & VT_VALMASK) == i)
                p->r = (p->r & ~VT_VALMASK) | t;
            if (p->r2 == i)
                p->r2 = t;
        }
        return;
    }
}

/* before a call: values below the call's entries that sit in r0-r5 move
   to a free one of r8-r23 (callee-saved, the push is widened as for
   register variables) instead of the frame; values in r8-r23 survive
   the call as they are. The register is free again once nothing on the
   value stack holds it. Not in functions whose saved registers have a
   fixed layout (variadic) or with inline asm. */
/* move p's register (one of r0-r5) to a free one of r8-r23, for p and
   every entry up to end that holds it; 0 if not possible */
ST_FUNC int vc4_keep_reg(SValue *p, SValue *end)
{
    SValue *q;
    int r = p->r & VT_VALMASK, i;
    if (r >= VT_CONST || r > 5 || p->r2 < VT_CONST || nocode_wanted
        || func_regsave || regvar_asm
        || (i = vc4_regvar_free_from(0)) < 0)
        return 0;
    while (nb_regvar <= i)
        regvar_off[nb_regvar++] = REGVAR_FREE;
    regvar_off[i] = REGVAR_TEMP;
    vc4_mov_reg(8 + i, r);
    for (q = p; q <= end; q++)
        if ((q->r & VT_VALMASK) == r)
            q->r = (q->r & ~VT_VALMASK) | (8 + i);
    return 1;
}

ST_FUNC void vc4_save_regs(int n)
{
    SValue *p;
    int r;
    for (p = vc4_vstack(); p <= vtop - n; p++) {
        r = p->r & VT_VALMASK;
        if (r >= 8 && r < 8 + REGVAR_MAX && p->r2 >= VT_CONST)
            continue;
        if (!vc4_keep_reg(p, vtop - n))
            save_reg_upstack(p->r, n);
    }
}

ST_FUNC void gfunc_call(int nb_args)
{
    int i, nreg = nb_args < 6 ? nb_args : 6;
    int stack = (nb_args - nreg) * 4;

    if (fn_leaf)
        tcc_error("VC4: internal: a call in %s, taken as a leaf function", funcname);
    vc4_inc_flush_sv(NULL);
    /* a long long argument is two words, low first, in the next two
       registers with no alignment, split between r5 and the stack when
       it starts in r5 (as GCC does): it becomes two int arguments */
    for (i = 0; i < nb_args; i++) {
        int k = nb_args - i - 1;   /* arguments after it */
        if ((vtop[1 + i - nb_args].type.t & VT_BTYPE) != VT_LLONG)
            continue;
        vrotb(k + 1);
        lexpand();          /* low, high on top */
        vrott(k + 2);       /* high before the later arguments */
        vrott(k + 2);       /* low before high */
        nb_args++, i++;
    }
    nreg = nb_args < 6 ? nb_args : 6;
    stack = (nb_args - nreg) * 4;
    for (i = 0; i < nb_args; i++)
        vc4_check_arg_type(&vtop[1 + i - nb_args].type);

    if (stack) {
        vc4_add_imm(VC4_SP, VC4_SP, -stack);
        for (i = nreg; i < nb_args; i++) {
            int r;
            vrotb(nb_args - i);
            r = gv(RC_INT);
            vc4_ldst(VC4_ST, r, VC4_SP, (i - nreg) * 4);
            vtop->r = VT_CONST; /* done */
            vtop->c.i = 0;
            vrott(nb_args - i);
        }
    }
    for (i = 0; i < nreg; i++) {
        vrotb(nb_args - i);
        vc4_free_arg_reg(i, nb_args);
        gv(RC_R(i));
        vrott(nb_args - i);
    }
    for (i = 0; i < nreg; i++)
        if (vtop[1 + i - nb_args].r != i)
            tcc_error("VC4: internal: argument %d not in r%d", i, i);

    vrotb(nb_args + 1);
    vc4_save_regs(nb_args + 1);
    gcall_or_jmp(1);
    vtop -= nb_args + 1;
    if (stack)
        vc4_add_imm(VC4_SP, VC4_SP, stack);
}

ST_FUNC int gfunc_sret(CType *vt, int variadic, CType *ret, int *ret_align, int *regsize)
{
    /* structs always come back through the hidden pointer (as GCC does
       for the sizes checked so far) */
    *ret_align = 1;
    *regsize = 4;
    return 0;
}

/* Variadic functions: the prologue first stores r0-r5 just below the
   caller's stack arguments (as GCC does), so that all arguments lie in one
   row in memory and va_list is a plain pointer (the i386 definition in
   tccdefs.h):
       r7 + 0, 4, 8      saved r6, r7, lr
       r7 + 12 .. 32     r0 .. r5
       r7 + 36 ...       stack arguments                                  */
/* rd = the stack argument word at addr (offset above the frame pointer
   with r6, r7, lr saved), patched by gfunc_epilog */
static void vc4_stack_arg(int rd, int addr)
{
    if (nb_sarg == SARG_MAX)
        tcc_error("VC4: more than %d words of stack arguments", SARG_MAX);
    if (rd == TREG_R6)
        r6_used = 1;
    fp_used = 1;
    sarg_pos[nb_sarg] = ind;
    sarg_off[nb_sarg] = addr + VC4_FP_BIAS;
    sarg_rd[nb_sarg++] = rd;
    vc4_ldst32(VC4_LD, rd, FP, addr + VC4_FP_BIAS);
}

ST_FUNC void gfunc_prolog(Sym *func_sym)
{
    CType *func_type = &func_sym->type;
    Sym *sym = func_type->ref;
    int n = 0, addr, i;

    loc = 0;
    func_vc = 0;
    nb_regvar = 0;
    for (i = 0; i < 6; i++)   /* after an error in the last function */
        reg_classes[i] |= RC_INT;
    fn_start = ind;
    fn_sym = func_sym;
    nb_hwp = 0;
    nb_brs = 0;
    fn_asm = 0;
    pinc.on = 0;
    fn_reloc = cur_text_section->reloc ? cur_text_section->reloc->data_offset : 0;
    func_regsave = func_var;
    if (func_regsave) {
        /* r0-r5 right below the stack arguments, so va_arg walks both;
           r6, r7, lr saved one by one in a layout of our own (the order
           stm uses is not documented) */
        vc4_add_imm(VC4_SP, VC4_SP, -36);
        for (i = 0; i < 6; i++)
            vc4_ldst(VC4_ST, i, VC4_SP, 12 + i * 4);
        vc4_ldst(VC4_ST, 6, VC4_SP, 0);
        vc4_ldst(VC4_ST, FP, VC4_SP, 4);
        vc4_ldst(VC4_ST, VC4_LR, VC4_SP, 8);
    } else {
        /* widened to r6-r(7+n) by gfunc_epilog for n register variables */
        regpush_ind = ind;
        vc4_push_r6_r7_lr();
    }
    vc4_add_imm(FP, VC4_SP, -VC4_FP_BIAS);
    fp_used = 0;
    func_sub_sp_offset = ind;
    vc4_alu32i16(VC4_ADD, VC4_SP, 0); /* patched by gfunc_epilog */
    addr = func_regsave ? 36 : 12;
    nb_sarg = 0;
    sym = func_type->ref;
    i = func_vt.t & VT_BTYPE;
    fn_leaf = regvar_leaf && !func_regsave
        && i != VT_STRUCT && i != VT_LLONG && !is_float(i)
        && !tcc_state->do_bounds_check && !tcc_state->test_coverage;
    nb_argrv = 0;
    r6_used = 0;

    if ((func_vt.t & VT_BTYPE) == VT_STRUCT) {
        if (func_regsave) {
            func_vc = 12;
        } else {
            loc -= 4;
            vc4_ldst(VC4_ST, 0, FP, loc + VC4_FP_BIAS);
            func_vc = loc;
        }
        n++;
    }
    while ((sym = sym->next) != NULL) {
        if ((sym->type.t & VT_BTYPE) == VT_LLONG) {
            /* two words, low first, in the next two registers; one
               starting in r5 has its high word on the stack (as GCC) */
            if (n >= 6 && func_regsave) {
                gfunc_set_param(sym, addr, 0);
                addr += 8;
            } else if (n >= 6) {
                loc = (loc - 8) & -8;
                vc4_stack_arg(TREG_R6, addr);
                vc4_ldst(VC4_ST, TREG_R6, FP, loc + VC4_FP_BIAS);
                vc4_stack_arg(TREG_R6, addr + 4);
                vc4_ldst(VC4_ST, TREG_R6, FP, loc + 4 + VC4_FP_BIAS);
                addr += 8;
                gfunc_set_param(sym, loc, 0);
            } else if (func_regsave) {
                /* r0-r5 and the stack arguments lie in one row */
                gfunc_set_param(sym, 12 + 4 * n, 0);
                if (n == 5)
                    addr += 4;
                n += 2;
            } else {
                loc = (loc - 8) & -8;
                vc4_ldst(VC4_ST, n++, FP, loc + VC4_FP_BIAS);
                if (n < 6) {
                    vc4_ldst(VC4_ST, n++, FP, loc + 4 + VC4_FP_BIAS);
                } else {
                    vc4_stack_arg(TREG_R6, addr);
                    vc4_ldst(VC4_ST, TREG_R6, FP, loc + 4 + VC4_FP_BIAS);
                    addr += 4;
                    n++;
                }
                gfunc_set_param(sym, loc, 0);
            }
            continue;
        }
        vc4_check_arg_type(&sym->type);
        if (n < 6 && func_regsave) {
            gfunc_set_param(sym, 12 + 4 * n++, 0);
        } else if (n < 6) {
            loc -= 4;
            if (fn_leaf && n < VC4_LEAF_ARGS
                && vc4_regvar_name(sym->v, &sym->type)) {
                /* stays in rn, which is no longer allocated */
                argrv_off[nb_argrv] = loc;
                argrv_sz[nb_argrv] = vc4_accsz(&sym->type, 0);
                argrv_reg[nb_argrv++] = n;
                reg_classes[n] &= ~RC_INT;
                if (argrv_sz[nb_argrv - 1] != VC4_LD)
                    vc4_norm(n, n, argrv_sz[nb_argrv - 1]);
                n++;
            } else if (vc4_regvar_wanted(sym->v, &sym->type)) {
                int rv = vc4_regvar_take(sym->v, loc, &sym->type);
                vc4_norm(rv, n++, vc4_accsz(&sym->type, 0));
            } else {
                vc4_ldst(VC4_ST, n++, FP, loc + VC4_FP_BIAS);
            }
            gfunc_set_param(sym, loc, 0);
        } else if (func_regsave) {
            gfunc_set_param(sym, addr, 0);
            addr += 4;
        } else {
            loc -= 4;
            if (vc4_regvar_wanted(sym->v, &sym->type)) {
                int rv = vc4_regvar_take(sym->v, loc, &sym->type);
                vc4_stack_arg(rv, addr);
                vc4_norm(rv, rv, vc4_accsz(&sym->type, 0));
            } else {
                vc4_stack_arg(TREG_R6, addr);
                vc4_ldst(VC4_ST, TREG_R6, FP, loc + VC4_FP_BIAS);
            }
            addr += 4;
            gfunc_set_param(sym, loc, 0);
        }
    }
}

/* ++/-- on a register variable: one "add rv,#d" (and a copy of the old
   value for x++). Returns 0 when tccgen.c's generic path must do it. */
ST_FUNC int vc4_inc_regvar(int post, int d)
{
    int rv = vc4_regvar_of(vtop), r = 0, align, sz;

    /* _Bool: tccgen.c's path (x++ sets it to 1) */
    if (rv < 0 || nocode_wanted || (vtop->type.t & VT_BTYPE) == VT_BOOL)
        return 0;
    vc4_inc_flush_sv(NULL);   /* an earlier p++ */
    if ((vtop->type.t & VT_BTYPE) == VT_PTR) {
        int s = type_size(pointed_type(&vtop->type), &align);
        if (s <= 0)
            return 0;
        d *= s;
        if (post && d == s && (s == 1 || s == 2 || s == 4)) {
            /* p++: the old value is rv itself, the increment waits */
            pinc.rv = rv, pinc.d = d, pinc.on = 1;
            vtop->r = rv;
            vtop->r2 = VT_CONST;
            return 1;
        }
    }
    if (post) {
        r = get_reg(RC_INT);
        pi.pos = ind;
        vc4_mov_reg(r, rv);
    }
    li.pos = ind;
    vc4_add_imm(rv, rv, d);
    li.end = ind, li.rd = rv, li.d = d;
    if (d < -8 || d > 7)
        li.end = -1;
    if ((sz = vc4_slot_sz(vtop->c.i)) != VC4_LD) {
        vc4_norm(rv, rv, sz);   /* char, short: wraps as in memory */
        li.end = -1;
    }
    if (post) {
        vtop->r = r;
        vtop->r2 = VT_CONST;
        pi.add = li.pos, pi.end = ind, pi.r = r;
        if (pi.end - pi.pos <= (int)sizeof pi.b)
            memcpy(pi.b, cur_text_section->data + pi.pos, pi.end - pi.pos);
        else
            pi.end = -1;
    }
    return 1;
}

/* ---- branch relaxation at the end of a function ----
   Forward jumps are emitted as 32-bit "b<cc>" because the target is not
   known yet. Once the function is complete: "cmp ra,rb|#imm; b<cc> L"
   becomes one fused "b<cc> ra,rb|#imm,L" (as GCC emits it, ra/rb in
   r0-r15, imm 0..63, L within 1 KB, or 256 bytes with imm), and other
   jumps within 128 bytes become 16-bit. Every edit only shrinks code, so
   distances only shrink; sites that do not fit after a pass go back to
   the longer form until nothing changes. Not done for functions with
   inline asm, debug or coverage code, or symbols defined inside them. */

static int vc4_br_cmp(const void *a, const void *b)
{
    const VC4Br *x = a, *y = b;
    return x->pos - y->pos;
}

static int vc4_sext(unsigned v, int bits)
{
    return (int)(v << (32 - bits)) >> (32 - bits);
}

/* the edited region of a site in state st: [start, end), new length */
static int vc4_br_start(VC4Br *b) { return b->st == 2 ? b->cmp : b->pos; }
static int vc4_br_end(VC4Br *b)
{
    return b->pos + (b->kind == BR_DEL ? b->imm : b->kind == BR_B16 ? 2 : 4);
}
static int vc4_br_len(VC4Br *b)
{
    return b->kind == BR_DEL || b->st == 3 ? 0
         : b->kind == BR_B16 || (b->kind == BR_B32 && b->st == 1) ? 2 : 4;
}

/* new address of the old address x; sav[i] = bytes saved by sites < i */
static int vc4_relax_map(int x, int *sav)
{
    int lo = 0, hi = nb_brs;   /* first site with start >= x */
    while (lo < hi) {
        int m = (lo + hi) >> 1;
        if (vc4_br_start(&brs[m]) < x)
            lo = m + 1;
        else
            hi = m;
    }
    return x - sav[lo];
}

/* Loop placement (tinycc #40). On the Pi's VPU a tight loop (innermost,
   at most 32 bytes, no call, no access to a fixed address) loses a cycle
   per iteration when one of its instructions starts in the 32-byte fetch
   block after the one its head is in, and two with its head at offset 30
   (pi-tests 1354: loops of 6-18 bytes at all 16 offsets; straddling a
   boundary alone costs nothing, a 30-byte loop is flat). Smaller, for
   crc32 (pi-tests 1213, 1354): a loop that ends exactly at a block end is
   fastest. The function [start, end) is the last code in the section;
   loop i runs from head[i] to tail[i] (the end of its backward branch),
   weight[i] its weight, negative for an innermost loop without fixed-
   address access (vc4_relax). A function moves only if one of its tight
   loops is slow where it is; then each tight loop scores 8 with its head
   at 30, 4 with an instruction starting in the next block, 0 when it
   ends at a block end and 1 otherwise, times its weight, and the function
   moves by the smallest even shift 2..30 with the least score (rule TG,
   pi-tests 1355: as fast as always aiming at the block end, at about half
   the code). The gap before it is filled with nops and never runs; its
   relocations and symbol move with it. */
static int vc4_insn_len(unsigned h)
{
    return h < 0x8000 ? 2 : h < 0xe000 ? 4 : h < 0xf800 ? 6 : 10;
}

#ifndef VC4_LOOP_PLACEMENT
#define VC4_LOOP_PLACEMENT 0
#endif

static void vc4_align_loops(int *head, int *tail, int *weight, int n,
                            int start, int end)
{
    unsigned char *d;
    int s, i, best = 0, bestw = -1, w, a, len, hp, ep, sc, slow;
    int *last;
    ElfW_Rel *rel;

    /* tight: innermost (negative weight, see vc4_relax), at most 32
       bytes, no call (bl: 1001 cccc 1...) */
    for (i = 0; i < n; i++) {
        if (weight[i] > 0 || tail[i] - head[i] > 32) {
            if (weight[i] < 0)
                weight[i] = -weight[i];
            continue;
        }
        for (a = head[i]; a < tail[i]; a += len) {
            unsigned h = read16le(cur_text_section->data + a);
            len = vc4_insn_len(h);
            if ((h & 0xf080) == 0x9080)
                break;
        }
        if (a < tail[i])
            weight[i] = -weight[i];
    }
    for (i = 0; i < n && weight[i] > 0; i++)
        ;
    if (i == n)
        return;   /* no tight loop */
    /* 32-byte aligned text from now on: an offset in the section is an
       address modulo 32. Raised only here, so objects without tight loops
       keep their alignment; the offsets of earlier functions stay valid,
       as the section's start becomes a multiple of 32 */
    if (cur_text_section->sh_addralign < 32)
        cur_text_section->sh_addralign = 32;

    last = tcc_malloc(n * sizeof *last);
    for (i = 0; i < n; i++) {   /* last[i]: start of the last instruction */
        last[i] = head[i];
        if (weight[i] > 0)
            continue;
        for (a = head[i]; a < tail[i]; a += len)
            last[i] = a, len = vc4_insn_len(read16le(cur_text_section->data + a));
    }
    for (s = 0; s < 32; s += 2) {
        for (i = w = slow = 0; i < n; i++) {
            if (weight[i] > 0)
                continue;
            hp = (head[i] + s) & 31, ep = (tail[i] + s) & 31;
            if (hp == 30)
                sc = 8;
            else if (((head[i] + s) ^ (last[i] + s)) & ~31)
                sc = 4;
            else
                sc = ep == 0 ? 0 : 1;
            slow |= sc >= 4;
            w -= weight[i] * sc;
        }
        if (s == 0 && !slow)
            break;   /* no slow loop where it is: keep it */
        if (bestw < 0 || w < bestw)
            best = s, bestw = w;
        if (w == 0)
            break;
    }
    tcc_free(last);
    if (best == 0)
        return;
    if (end + best > cur_text_section->data_allocated)
        section_realloc(cur_text_section, end + best);
    d = cur_text_section->data;
    memmove(d + start + best, d + start, end - start);
    for (i = 0; i < best; i += 2)
        write16le(d + start + i, 0x0001);   /* nop */
    if (cur_text_section->reloc) {
        Section *sr = cur_text_section->reloc;
        for (rel = (ElfW_Rel *)(sr->data + fn_reloc);
             rel < (ElfW_Rel *)(sr->data + sr->data_offset); rel++)
            if (rel->r_offset >= (unsigned)start && rel->r_offset < (unsigned)end)
                rel->r_offset += best;
    }
    elfsym(fn_sym)->st_value += best;
    func_ind += best;
    ind = end + best;
}

static void vc4_relax(void)
{
    unsigned char *d = cur_text_section->data, *old;
    int i, j, n, changed, end = ind, *sav, done = 0, nh = 0;
    int *head = NULL, *tail, *weight;
    VC4Br *bk = NULL;
    ElfW(Sym) *sym;
    ElfW_Rel *rel;

    if (nocode_wanted || fn_asm || tcc_state->do_debug
        || tcc_state->test_coverage || nb_brs == 0)
        goto reset;
    /* symbols (labels whose address is taken) inside the function */
    n = symtab_section->data_offset / sizeof(ElfW(Sym));
    sym = (ElfW(Sym) *)symtab_section->data;
    for (i = 1; i < n; i++)
        if (sym[i].st_shndx == cur_text_section->sh_num
            && sym[i].st_value > (unsigned)fn_start && sym[i].st_value < (unsigned)end)
            goto reset;

    qsort(brs, nb_brs, sizeof *brs, vc4_br_cmp);
    for (i = j = 0; i < nb_brs; i++)   /* drop duplicates, stale sites */
        if (brs[i].pos >= fn_start && brs[i].pos < end
            && (j == 0 || brs[j - 1].pos != brs[i].pos))
            brs[j++] = brs[i];
    nb_brs = j;

    /* decode */
    for (i = 0; i < nb_brs; i++) {
        VC4Br *b = &brs[i];
        unsigned h0 = read16le(d + b->pos), h1;
        if (vc4_br_end(b) > end)
            goto reset;
        if (b->kind == BR_DEL) {
            b->tgt = -1;
            continue;
        }
        h1 = b->kind == BR_B16 ? 0 : read16le(d + b->pos + 2);
        switch (b->kind) {
        case BR_B32:
            if ((h0 & 0xf080) != 0x9000)
                goto reset;
            b->cc = (h0 >> 8) & 15;
            b->tgt = b->pos + 2 * vc4_sext((h0 & 0x7f) << 16 | h1, 23);
            break;
        case BR_B16:
            if ((h0 & 0xf800) != 0x1800)
                goto reset;
            b->cc = (h0 >> 7) & 15;
            b->tgt = b->pos + 2 * vc4_sext(h0 & 0x7f, 7);
            break;
        case BR_CREG:
            if ((h0 & 0xf000) != 0x8000 || (h1 & 0xc000) != 0x4000)
                goto reset;
            b->tgt = b->pos + 2 * vc4_sext(h1 & 0x3ff, 10);
            break;
        case BR_CIMM:
            if ((h0 & 0xf000) != 0x8000 || (h1 & 0xc000) != 0xc000)
                goto reset;
            b->tgt = b->pos + 2 * vc4_sext(h1 & 0xff, 8);
            break;
        default:
            goto reset;
        }
        if (b->tgt < fn_start || b->tgt >= end)
            goto reset;
    }

    /* "b<cc> X; b Y; X:" becomes "b<!cc> Y", and the b a jump to the
       next instruction, which st 3 below drops (tccgen.c's "c ? a : b"
       with an a that needs no code). Not if anything jumps to the b.
       bk: the sites as decoded, back if the rewrite fails. */
    for (i = 0; i + 1 < nb_brs; i++) {
        VC4Br *b = &brs[i], *u = &brs[i + 1];
        int cc = b->kind == BR_CREG || b->kind == BR_CIMM
                 ? (read16le(d + b->pos) >> 8) & 15 : b->cc;
        if (b->kind == BR_DEL || cc >= VC4_AL
            || (u->kind != BR_B32 && u->kind != BR_B16) || u->cc != VC4_AL
            || u->pos != vc4_br_end(b) || b->tgt != vc4_br_end(u)
            || u->tgt == vc4_br_end(u))
            continue;
        for (j = 0; j < nb_brs && brs[j].tgt != u->pos; j++)
            ;
        if (j < nb_brs)
            continue;
        if (!bk) {
            bk = tcc_malloc(nb_brs * sizeof *bk);
            memcpy(bk, brs, nb_brs * sizeof *bk);
        }
        if (b->kind == BR_CREG || b->kind == BR_CIMM)
            b->inv ^= 1;
        else
            b->cc ^= 1;
        b->tgt = u->tgt;
        u->tgt = vc4_br_end(u);
    }

    /* optimistic start; st 3: an unconditional jump to the next
       instruction is dropped */
    for (i = 0; i < nb_brs; i++) {
        VC4Br *b = &brs[i];
        b->st = 0;
        if ((b->kind == BR_B32 || b->kind == BR_B16) && b->cc == VC4_AL
            && b->tgt == vc4_br_end(b)) {
            b->st = 3;
            continue;
        }
        if (b->kind != BR_B32)
            continue;
        b->st = 1;
        if (b->cc == VC4_AL || b->cmp < fn_start || b->ra > 15
            || (b->rb >= 0 ? b->rb > 15 : b->imm < 0 || b->imm > 63)
            || (i > 0 && b->cmp < vc4_br_end(&brs[i - 1])))
            continue;
        /* the flags must die here: a following b<cc> without its own
           compare (long long compares) still reads them */
        if (i + 1 < nb_brs && brs[i + 1].pos == b->pos + 4
            && brs[i + 1].kind == BR_B32 && brs[i + 1].cmp < 0
            && brs[i + 1].cc != VC4_AL)
            continue;
        for (j = 0; j < nb_brs; j++)   /* nothing may jump past the cmp */
            if (brs[j].tgt > b->cmp && brs[j].tgt <= b->pos)
                break;
        if (j == nb_brs)
            b->st = 2;
    }

    sav = tcc_malloc((nb_brs + 1) * sizeof *sav);
    do {
        changed = 0;
        for (i = sav[0] = 0; i < nb_brs; i++)
            sav[i + 1] = sav[i] + vc4_br_end(&brs[i]) - vc4_br_start(&brs[i])
                         - vc4_br_len(&brs[i]);
        for (i = 0; i < nb_brs; i++) {
            VC4Br *b = &brs[i];
            int at = vc4_relax_map(vc4_br_start(b), sav);
            int off = (vc4_relax_map(b->tgt, sav) - at) >> 1;
            int ok = b->st == 3 ? 1
                   : b->kind == BR_B16 || (b->kind == BR_B32 && b->st == 1)
                         ? off >= -64 && off < 64
                   : b->kind == BR_CIMM || (b->st == 2 && b->rb < 0)
                         ? off >= -128 && off < 128
                   : b->kind == BR_CREG || b->st == 2
                         ? off >= -512 && off < 512
                   : 1;
            if (!ok) {
                if (b->kind != BR_B32)
                    goto fail;   /* cannot happen: distances only shrink */
                b->st--;
                changed = 1;
            }
        }
    } while (changed);

    /* targets and relocations must not fall inside an edited region */
    for (i = 0; i < nb_brs; i++) {
        int s = vc4_br_start(&brs[i]), e = vc4_br_end(&brs[i]);
        for (j = 0; j < nb_brs; j++)
            if (brs[j].tgt > s && brs[j].tgt < e)
                goto fail;
    }
    if (cur_text_section->reloc) {
        Section *sr = cur_text_section->reloc;
        for (rel = (ElfW_Rel *)(sr->data + fn_reloc);
             rel < (ElfW_Rel *)(sr->data + sr->data_offset); rel++)
            for (i = 0; i < nb_brs; i++)
                if (rel->r_offset >= (unsigned)vc4_br_start(&brs[i])
                    && rel->r_offset < (unsigned)vc4_br_end(&brs[i]))
                    goto fail;
    }

    /* rewrite */
    old = tcc_malloc(end - fn_start);
    memcpy(old, d + fn_start, end - fn_start);
    {
        int src = fn_start;
        ind = fn_start;
        for (i = 0; i < nb_brs; i++) {
            VC4Br *b = &brs[i];
            int s = vc4_br_start(b), at, off;
            memcpy(d + ind, old + (src - fn_start), s - src);
            ind += s - src;
            at = ind;
            off = vc4_relax_map(b->tgt, sav) - at;
            switch (b->st == 3 ? BR_DEL : b->kind) {
            case BR_B32:
                if (b->st == 2 && b->rb >= 0)
                    vc4_bcmp_reg(b->cc, b->ra, b->rb, off);
                else if (b->st == 2)
                    vc4_bcmp_imm(b->cc, b->ra, b->imm, off);
                else if (b->st == 1)
                    vc4_bcc16(b->cc, off);
                else
                    vc4_bcc32(b->cc, off);
                break;
            case BR_B16:
                vc4_bcc16(b->cc, off);
                break;
            case BR_CREG:
            case BR_CIMM: {
                unsigned h1 = read16le(old + (b->pos + 2 - fn_start));
                memcpy(d + ind, old + (b->pos - fn_start), 2);
                ind += 2;
                if (b->inv)
                    d[ind - 1] ^= 1;   /* cc, bits 8-11 */
                if (b->kind == BR_CREG)
                    h1 = (h1 & ~0x3ff) | ((off >> 1) & 0x3ff);
                else
                    h1 = (h1 & ~0xff) | ((off >> 1) & 0xff);
                VC4_EMIT16(h1);
                break;
            }
            case BR_DEL:
                break;
            }
            src = vc4_br_end(b);
        }
        memcpy(d + ind, old + (src - fn_start), end - src);
        ind += end - src;
    }
    tcc_free(old);
    if (cur_text_section->reloc) {
        Section *sr = cur_text_section->reloc;
        for (rel = (ElfW_Rel *)(sr->data + fn_reloc);
             rel < (ElfW_Rel *)(sr->data + sr->data_offset); rel++)
            if (rel->r_offset >= (unsigned)fn_start && rel->r_offset < (unsigned)end)
                rel->r_offset = vc4_relax_map(rel->r_offset, sav);
    }
    done = 1;
fail:
    if (bk && !done)
        memcpy(brs, bk, nb_brs * sizeof *bk);
    tcc_free(bk);
    /* loop heads, at their new addresses if the code was rewritten; a
       loop inside k others weighs 4^k */
    head = tcc_malloc(3 * nb_brs * sizeof *head + 1);
    tail = head + nb_brs;
    weight = tail + nb_brs;
    for (i = 0; i < nb_brs; i++) {
        VC4Br *b = &brs[i];
        int k = 0;
        if (b->kind == BR_DEL || b->st == 3 || b->tgt > b->pos)
            continue;
        for (j = 0; j < nb_brs; j++)
            if (j != i && brs[j].kind != BR_DEL && brs[j].tgt <= b->tgt
                && brs[j].pos > b->pos && brs[j].tgt <= brs[j].pos)
                k++;
        for (j = 0; j < nb_brs; j++)   /* another loop inside this one? */
            if (j != i && brs[j].kind != BR_DEL && brs[j].tgt <= brs[j].pos
                && brs[j].tgt >= b->tgt && brs[j].pos < b->pos)
                break;
        head[nh] = done ? vc4_relax_map(b->tgt, sav) : b->tgt;
        tail[nh] = done ? vc4_relax_map(vc4_br_start(b), sav) + vc4_br_len(b)
                        : vc4_br_end(b);
        weight[nh] = 1 << (2 * (k < 8 ? k : 8));
        if (j == nb_brs) {   /* innermost: tight unless it polls hardware */
            int h0 = b->tgt, t0 = vc4_br_end(b);
            for (j = 0; j < nb_hwp && !(hwp[j] >= h0 && hwp[j] < t0); j++)
                ;
            if (j == nb_hwp)
                weight[nh] = -weight[nh];
        }
        nh++;
    }
    tcc_free(sav);
reset:
    nb_brs = 0;
    /* off for both goals (tinycc #14): on the Pi it gained nothing
       measurable over no placement and made bs 0.7 % slower (pi-tests
       1385, 1387); -DVC4_LOOP_PLACEMENT=1 builds it in again */
    if (nh && VC4_LOOP_PLACEMENT)
        vc4_align_loops(head, tail, weight, nh, fn_start, ind);
    tcc_free(head);
    if (ind != end) {
        lc.end = li.end = la.end = st_end = -1;
        vc4_label_ind = ind;
    }
}

ST_FUNC void gfunc_epilog(void)
{
    int v = (-loc + 3) & -4, saved_ind, frame, del, i;

    vc4_inc_flush_sv(NULL);
    /* a function that never reads r7 has no frame: sp stays where the
       push left it, and vc4_relax() drops "add r7,sp,..; add sp,.." from
       the prologue (if it cannot, they stay as "add sp,0" and an r7 that
       nobody reads) */
    frame = fp_used || func_regsave;
    if (frame)
        vc4_add_imm(VC4_SP, FP, VC4_FP_BIAS);
    else
        v = 0;
    for (i = 0; i < nb_argrv; i++)
        reg_classes[argrv_reg[i]] |= RC_INT;
    nb_argrv = 0;
    del = regpush_ind + 2;
    if (fn_leaf && !frame && !nb_regvar && !r6_used && !nocode_wanted) {
        /* nothing to save: the push becomes a nop (dropped below) */
        write16le(cur_text_section->data + regpush_ind, 0x0001);
        vc4_rts();
        del = regpush_ind;
    } else if (func_regsave) {
        vc4_ldst(VC4_LD, TREG_R6, VC4_SP, 0);
        vc4_ldst(VC4_LD, VC4_LR, VC4_SP, 8);
        vc4_ldst(VC4_LD, FP, VC4_SP, 4);
        vc4_add_imm(VC4_SP, VC4_SP, 36);
        vc4_rts();
    } else {
        /* r8.. hold the register variables: save them with r6, r7. A
           count field of 15 (r6-r21) is a special case in resim's
           stm/ldm with lr (it saves no register; GCC never emits it):
           save r22 as well */
        int n = nb_regvar == 14 ? 15 : nb_regvar;
        vc4_pop_r6_r7_pc_n(n);
        saved_ind = ind;
        ind = regpush_ind;
        vc4_push_r6_r7_lr_n(n);
        /* the stack arguments: n more words saved below them */
        for (i = 0; i < nb_sarg; i++) {
            if (!VC4_FITS_S(sarg_off[i] + 4 * n, 12))
                tcc_error("VC4: stack arguments out of reach");
            ind = sarg_pos[i];
            vc4_ldst32(VC4_LD, sarg_rd[i], FP, sarg_off[i] + 4 * n);
        }
        ind = saved_ind;
    }
    saved_ind = ind;
    ind = func_sub_sp_offset;
    if (v > 32768)
        tcc_error("VC4: stack frame of %d bytes, more than 32 KB", v);
    vc4_alu32i16(VC4_ADD, VC4_SP, -v);
    ind = saved_ind;
    if (!frame && !nocode_wanted) {
        vc4_br_add(del, BR_DEL, 0);
        if (nb_brs && brs[nb_brs - 1].pos == del)
            brs[nb_brs - 1].imm = func_sub_sp_offset + 4 - del;
    }
    fn_leaf = 0;
    nb_sarg = 0;
    vc4_relax();
}

ST_FUNC void ggoto(void)
{
    vc4_inc_flush_sv(NULL);
    gcall_or_jmp(0);
    vtop--;
}

/* ---- integer operations ---- */

static int vc4_const_op(void)
{
    return (vtop->r & (VT_VALMASK | VT_LVAL | VT_SYM)) == VT_CONST;
}

ST_FUNC void gen_opi(int op)
{
    int r, fr, c, vop, is_cmp = op >= TOK_ULT && op <= TOK_GT;

    switch (op) {
    case '+': vop = VC4_ADD; break;
    case '-': vop = VC4_SUB; break;
    case '&': vop = VC4_AND; break;
    case '|': vop = VC4_OR; break;
    case '^': vop = VC4_EOR; break;
    case '*': vop = VC4_MUL; break;
    case TOK_UMULL: {
        /* unsigned 32x32 -> 64: "mulhd.uu hi,a,b; mul lo,a,b". a and b
           stay unchanged: tccgen's long long multiply uses them again */
        int a, b, hi, lo;
        gv2(RC_INT, RC_INT);
        a = vtop[-1].r, b = vtop->r;
        hi = get_reg(RC_INT);
        vc4_alu32(VC4_MULHD_UU, VC4_AL, hi, a, b);
        vtop->r2 = hi;   /* busy for the next get_reg */
        lo = get_reg(RC_INT);
        vtop->r2 = VT_CONST;
        /* get_reg spills the oldest value first, never a or b here */
        if (vtop[-1].r != a || vtop->r != b)
            tcc_error("VC4: internal: UMULL operand spilled");
        vc4_alu32(VC4_MUL, VC4_AL, lo, a, b);
        a = lo;
        la.end = -1;
        vtop--;
        vtop->r = a;
        vtop->r2 = hi;
        return;
    }
    case TOK_SHL: vop = VC4_SHL; break;
    case TOK_SHR: vop = VC4_LSR; break;
    case TOK_SAR: vop = VC4_ASR; break;
    case '/': case TOK_PDIV: case TOK_UDIV:
    case '%': case TOK_UMOD:
        gv2(RC_INT, RC_INT);
        r = vtop[-1].r;
        fr = vtop[0].r;
        vtop--;
        if (op == '%' || op == TOK_UMOD) {
            r6_used = 1;
            vc4_div(op == TOK_UMOD, TREG_R6, r, fr);
            vc4_alu16(VC4_MUL, TREG_R6, fr);
            vc4_alu16(VC4_SUB, r, TREG_R6);
        } else {
            vc4_div(op == TOK_UDIV, r, r, fr);
        }
        return;
    default:
        if (!is_cmp)
            tcc_error("VC4: operation %d not supported yet", op);
        vop = VC4_CMP;
        break;
    }

    /* 0 - x: neg; -(x & 1): signext from bit 0 */
    if (vop == VC4_SUB && !vc4_const_op()
        && (vtop[-1].r & (VT_VALMASK | VT_LVAL | VT_SYM)) == VT_CONST
        && vtop[-1].c.i == 0) {
        int rs = vc4_opreg(vtop), pos, tmp = rs < 0;
        if (rs < 0)
            rs = gv(RC_INT);
        r = tmp ? rs : get_reg(RC_INT);
        if (tmp && la.end == ind && la.rd == rs && vc4_label_ind != ind
            && la.kind == LA_ALUI && la.c == 1
            && (la.op == VC4_AND || la.op == VC4_BMASK)) {
            int a = la.a;
            ind = pos = la.pos;
            vc4_alu32i(VC4_SIGNEXT, VC4_AL, r, a, 0);
            la_set(pos, r, LA_ALUI, VC4_SIGNEXT, a, 0, 0);
        } else {
            if (VC4_FAST(rs))
                vc4_alu16(VC4_NEG, r, rs);
            else
                vc4_alu32(VC4_NEG, VC4_AL, r, 0, rs);
            la.end = -1;
        }
        vtop--;
        vtop->r = r;
        vtop->r2 = VT_CONST;
        return;
    }

    if (vc4_const_op()) {
        int lr = vc4_opreg(vtop - 1);
        c = vtop->c.i;
        if (op == TOK_SHL || op == TOK_SHR || op == TOK_SAR)
            c &= 31;
        if (lr >= 0) {
            /* register variable on the left: three-operand forms */
            if (vop == VC4_SUB)
                vop = VC4_ADD, c = -c;
            if (vop == VC4_CMP) {
                int pos = ind;
                if (VC4_FITS_S(c, 6))
                    vc4_alu32i(VC4_CMP, VC4_AL, 0, lr, c);
                else if (VC4_FITS_S(c, 16))
                    vc4_alu32i16(VC4_CMP, lr, c);
                else
                    vc4_alu48(VC4_CMP, lr, c);
                lc_set_imm(pos, lr, c);
                goto done;
            }
            r = get_reg(RC_INT);
            if (VC4_FITS_S(c, 6)) {
                int pos = ind;
                vc4_alu32i(vop, VC4_AL, r, lr, c);
                la_set(pos, r, LA_ALUI, vop, lr, 0, c);
                lb_set(pos, r, lr, vop, c);
            } else if (vop == VC4_ADD) {
                int pos = ind;
                vc4_add_ri(r, lr, c);
                la_set(pos, r, LA_ADD48, vop, lr, 0, c);
            } else {
                int pos = ind;
                vc4_mov_reg(r, lr);
                if (VC4_FITS_S(c, 16))
                    vc4_alu32i16(vop, r, c);
                else
                    vc4_alu48(vop, r, c);
                lb_set(pos, r, lr, vop, c);
            }
            vtop[-1].r = r;
            vtop[-1].r2 = VT_CONST;
            goto done;
        }
        if (op == '-' && c < 0 && c > -32)
            vop = VC4_ADD, c = -c;
        if (c >= 0 && c < 32 && vc4_op4[vop] >= 0) {
            vswap();
            r = gv(RC_INT);
            vswap();
            if ((vop == VC4_LSR || vop == VC4_ASR) && c > 0 && la.end == ind
                && la.rd == r && la.kind == LA_ALUI && la.op == VC4_SHL
                && la.c == c && vc4_label_ind != ind) {
                /* (x << c) >> c: bmask (unsigned) or signext (signed) */
                int a = la.a, nop = vop == VC4_LSR ? VC4_BMASK : VC4_SIGNEXT;
                int n = vop == VC4_LSR ? 32 - c : 31 - c, pos = la.pos;
                ind = pos;
                if (a == r)
                    vc4_alu16i(nop, r, n);
                else
                    vc4_alu32i(nop, VC4_AL, r, a, n);
                la_set(pos, r, LA_ALUI, nop, a, 0, n);
                goto done;
            }
            if (vop == VC4_CMP && c == 0 && lb_btest(op, r))
                goto done;
            {
                int pos = ind;
                vc4_alu16i(vop, r, c);
                la_set(pos, r, LA_ALUI, vop, r, 0, c);
                if (vop == VC4_CMP)
                    lc_set_imm(pos, r, c);
            }
            goto done;
        }
        /* single-bit masks: 16-bit bmask/bset/bclr */
        if (vop == VC4_AND && c != -1 && (c & (c + 1)) == 0) {
            int n = 0;
            while ((uint32_t)c >> n)
                n++;
            vop = VC4_BMASK, c = n;
        } else if (vop == VC4_OR && c && (c & (c - 1)) == 0) {
            int n = 0;
            while ((uint32_t)c >> n != 1)
                n++;
            vop = VC4_BSET, c = n;
        } else if (vop == VC4_AND && ~c && (~c & (~c - 1)) == 0) {
            int n = 0;
            while ((uint32_t)~c >> n != 1)
                n++;
            vop = VC4_BCLR, c = n;
        }
        if (c >= 0 && c < 32 && vc4_op4[vop] >= 0) {
            vswap();
            r = gv(RC_INT);
            vswap();
            if (vop == VC4_CMP && c == 0 && lb_btest(op, r))
                goto done;
            {
                int pos = ind;
                vc4_alu16i(vop, r, c);
                la_set(pos, r, LA_ALUI, vop, r, 0, c);
                lb_set(pos, r, r, vop, c);
            }
            goto done;
        }
        /* every ALU op has "op rd,#simm16" and "op rd,#imm32" forms */
        if (vop == VC4_SUB)
            vop = VC4_ADD, c = -c;
        vswap();
        r = gv(RC_INT);
        vswap();
        {
            int pos = ind;
            if (vop == VC4_ADD)
                vc4_add_imm(r, r, c);
            else if (vop == VC4_CMP && VC4_FITS_S(c, 6))
                vc4_alu32i(VC4_CMP, VC4_AL, 0, r, c);
            else if (VC4_FITS_S(c, 16))
                vc4_alu32i16(vop, r, c);
            else
                vc4_alu48(vop, r, c);
            if (vop == VC4_CMP)
                lc_set_imm(pos, r, c);
            lb_set(pos, r, r, vop, c);
        }
        goto done;
    }
    {
        int lr = vc4_opreg(vtop - 1), rr = vc4_opreg(vtop);
        if (lr >= 0 || rr >= 0) {
            fr = rr >= 0 ? rr : gv(RC_INT);
            if (lr >= 0) {
                if (vop == VC4_CMP) {
                    int pos = ind;
                    vc4_alu32(VC4_CMP, VC4_AL, 0, lr, fr);
                    lc_set(pos, lr, fr);
                    goto done;
                }
                int pos, n = 0;
                SValue *p;
                /* the right operand's register is free after the op:
                   the result goes there ("or r0,r9" for r0 = r9 | r0) */
                for (p = vc4_vstack(); p < vtop; p++)
                    n += (p->r & VT_VALMASK) == fr || p->r2 == fr;
                r = rr < 0 && !n && fr < 6 && (reg_classes[fr] & RC_INT)
                    ? fr : get_reg(RC_INT);
                pos = ind;
                if (r == fr && VC4_FAST(r) && VC4_FAST(lr)
                    && (vop == VC4_ADD || vop == VC4_AND || vop == VC4_OR
                        || vop == VC4_EOR || vop == VC4_MUL)) {
                    vc4_alu16(vop, r, lr);
                    la_set(pos, r, LA_ALU, vop, r, lr, 0);
                } else {
                    vc4_alu32(vop, VC4_AL, r, lr, fr);
                    la_set(pos, r, LA_ALU, vop, lr, fr, 0);
                }
                vtop[-1].r = r;
                vtop[-1].r2 = VT_CONST;
            } else {
                vswap();
                r = gv(RC_INT);
                vswap();
                int pos = ind;
                vc4_alu32(vop, VC4_AL, vop == VC4_CMP ? 0 : r, r, fr);
                la_set(pos, r, LA_ALU, vop, r, fr, 0);
                if (vop == VC4_CMP)
                    lc_set(pos, r, fr);
            }
            goto done;
        }
    }
    gv2(RC_INT, RC_INT);
    r = vtop[-1].r;
    fr = vtop[0].r;
    {
        int pos = ind;
        vc4_alu16(vop, r, fr);
        la_set(pos, r, LA_ALU, vop, r, fr, 0);
        if (vop == VC4_CMP)
            lc_set(pos, r, fr);
    }
done:
    vtop--;
    if (is_cmp)
        vset_VT_CMP(op);
}

ST_FUNC void gen_opf(int op)
{
    tcc_error("VC4: floating point not supported yet");
}

ST_FUNC void gen_cvt_itof(int t)
{
    tcc_error("VC4: floating point not supported yet");
}

ST_FUNC void gen_cvt_ftoi(int t)
{
    tcc_error("VC4: floating point not supported yet");
}

ST_FUNC void gen_cvt_ftof(int t)
{
    tcc_error("VC4: floating point not supported yet");
}

ST_FUNC void gen_vla_sp_save(int addr)
{
    tcc_error("VC4: variable-length arrays not supported yet");
}

ST_FUNC void gen_vla_sp_restore(int addr)
{
    tcc_error("VC4: variable-length arrays not supported yet");
}

ST_FUNC void gen_vla_alloc(CType *type, int align)
{
    tcc_error("VC4: variable-length arrays not supported yet");
}

#endif /* !TARGET_DEFS_ONLY */
