/*
 * ABI and code generation test for the VC4 backend.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * abi-sim.sh compiles this file twice: with the host compiler
 * (-funsigned-char, like the VPU) and run natively, and with vc4-tcc and
 * run in resim together with abi-main.c (vc4-elf-gcc). Both outputs must be
 * the same. Only types of the same size on both sides: no long, no
 * pointers printed.
 */
#include <stdarg.h>

int printf(const char *fmt, ...);

/* ---- variadic definitions, called from GCC code and from here ---- */

static int vsum(int n, va_list ap)
{
    int s = 0;
    while (n--)
        s = s * 3 + va_arg(ap, int);
    return s;
}

int sum(int n, ...)
{
    va_list ap;
    int s;
    va_start(ap, n);
    s = vsum(n, ap);
    va_end(ap);
    return s;
}

/* a named argument after the first one, more than six arguments */
int sum2(int a, int n, ...)
{
    va_list ap;
    int s = a;
    va_start(ap, n);
    while (n--)
        s = s * 5 + va_arg(ap, int);
    va_end(ap);
    return s;
}

/* ---- many arguments, mixed widths ---- */

int args8(int a, short b, unsigned char c, int d, int e, signed char f, int g, int h)
{
    return a * 1 + b * 3 + c * 7 + d * 11 + e * 13 + f * 17 + g * 19 + h * 23;
}

static int call8(void)
{
    return args8(1, -2, 200, 4, 5, -6, 7, 8);
}

/* ---- integer operations ---- */

static unsigned ops(unsigned a, unsigned b, int x, int y)
{
    unsigned r = 0;
    r = r * 31 + (a + b);
    r = r * 31 + (a - b);
    r = r * 31 + (a * b);
    r = r * 31 + a / b;
    r = r * 31 + a % b;
    r = r * 31 + (unsigned)(x / y);
    r = r * 31 + (unsigned)(x % y);
    r = r * 31 + (a & b) + (a | b) + (a ^ b);
    r = r * 31 + (a << 5) + (a >> 3) + (unsigned)(x >> 3) + (unsigned)(x << 2);
    r = r * 31 + (a << (b & 31)) + (unsigned)(x >> (b & 31));
    r = r * 31 + ~a + (unsigned)-x;
    r = r * 31 + (a < b) + (a <= b) * 2 + (a > b) * 4 + (a >= b) * 8;
    r = r * 31 + (x < y) + (x <= y) * 2 + (x > y) * 4 + (x >= y) * 8;
    r = r * 31 + (a == b) + (a != b) * 2 + !a * 4 + (x && y) * 8 + (x || 0) * 16;
    r = r * 31 + (a + 1000) + (a - 100000) + (a * 77) + (a & 0xff00) + (a | 0x10001);
    r = r * 31 + (x < -40) + (x > 1000000) * 2 + (a == 0x12345678) * 4;
    return r;
}

/* ---- narrow types, signed and unsigned loads and stores ---- */

static signed char sc[4] = { -1, -128, 127, 5 };
static unsigned char uc[4] = { 255, 128, 127, 5 };
static short ss[3] = { -1, -32768, 1234 };
static unsigned short us[3] = { 65535, 32768, 1234 };
int gi = 42;
int *gp = &gi;               /* data relocation */
/* data relocations with an offset: the offset must be in the RELA addend,
   GNU ld ignores the data word (csmith, tinycc#6) */
static int ga[4] = { 10, 20, 30, 40 };
static struct { int a; short b, c; } gs = { 1, 2, 3 };
static int *gpa = &ga[2];
static short *gpb = &gs.c;
static char *gstr = "abcdef" + 3;
static int *gpt[2] = { &ga[1], &ga[3] };
static int data_offsets(void)
{
    return *gpa + *gpb + *gstr + *gpt[0] + *gpt[1];
}

static int narrow(void)
{
    int s = 0, i;
    for (i = 0; i < 4; i++)
        s = s * 7 + sc[i] + uc[i];
    for (i = 0; i < 3; i++)
        s = s * 7 + ss[i] + us[i];
    sc[0] = (signed char)300;
    ss[0] = (short)70000;
    uc[0] = (unsigned char)-3;
    s = s * 7 + sc[0] + ss[0] + uc[0];
    *gp += 1;
    return s + gi;
}

/* ---- control flow ---- */

static int sw(int x)
{
    switch (x) {
    case 0: return 10;
    case 1: return 11;
    case 2:
    case 3: return 23;
    case 100: return 1000;
    case -5: return -50;
    default: return x * 2;
    }
}

static int loops(int n)
{
    int i, j, s = 0;
    for (i = 0; i < n; i++) {
        if (i == 3)
            continue;
        j = 0;
        do {
            s += i * j;
            if (s > 5000)
                break;
        } while (++j < i);
        while (s & 1)
            s += 3;
    }
    return s;
}

static int fib(int n)
{
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

/* ---- function pointers, arrays, structs in memory ---- */

static int twice(int x) { return 2 * x; }
static int square(int x) { return x * x; }
static int (*const table[])(int) = { twice, square, fib };

struct big { int a, b, c; };

struct big mkbig(int x)
{
    struct big r;
    r.a = x;
    r.b = x * 2;
    r.c = x * 3;
    return r;
}

static int structs(void)
{
    struct big b = mkbig(7), arr[3];
    int i, s = 0;
    for (i = 0; i < 3; i++) {
        arr[i].a = i;
        arr[i].b = b.b + i;
        arr[i].c = table[i](i + 3);
    }
    for (i = 0; i < 3; i++)
        s = s * 13 + arr[i].a + arr[i].b + arr[i].c;
    return s + b.a + b.c;
}

static int strings(const char *p)
{
    int h = 0;
    while (*p)
        h = h * 33 + *p++;
    return h;
}

/* every call into a variable first: the order in which printf's arguments
   are evaluated is unspecified, and the host's differs from TCC's */
/* asr by a variable 0 (resim needs a fix for it, see README-vc4.md) */
static volatile int zero = 0;
static int asr0(int a) { return a >> zero; }

/* the address of a loop variable taken behind a cast: it must stay in
   memory (review of PR #1) */
static void set7(int *p) { *p += 7; }
static int addr_cast(void)
{
    int x = 0, i;
    for (i = 0; i < 10; i++)
        x += i;
    set7((int *)&x);
    return x;
}

/* register variables in r8-r23 (callee-saved): live across calls, with
   14 of them (stm/ldm r6-r21 is a special case, so r6-r22 is saved)
   and with 16 */
static int id(int x) { return x; }
static int regs14(int s)
{
    int v0 = s, v1 = s + 1, v2 = s + 2, v3 = s + 3, v4 = s + 4, v5 = s + 5;
    int v6 = s + 6, v7 = s + 7, v8 = s + 8, v9 = s + 9, v10 = s + 10;
    int i, t = 0;
    for (i = 0; i < 3; i++)
        t += id(v0 + i) * v1 + v2 - v3 + v4 * v5 + v6 - v7 + v8 + v9 * v10;
    return t + v0 + v1 + v2 + v3 + v4 + v5 + v6 + v7 + v8 + v9 + v10;
}

static int regs16(int s)
{
    int v0 = s, v1 = s + 1, v2 = s + 2, v3 = s + 3, v4 = s + 4, v5 = s + 5;
    int v6 = s + 6, v7 = s + 7, v8 = s + 8, v9 = s + 9, v10 = s + 10;
    int v11 = s + 11, v12 = s + 12;
    int i, t = 0;
    for (i = 0; i < 3; i++)
        t += id(v0 + i) * v1 + v2 - v3 + v4 * v5 + v6 - v7 + v8 + v9 * v10
             - v11 + v12;
    return t + v0 + v1 + v2 + v3 + v4 + v5 + v6 + v7 + v8 + v9 + v10 + v11
           + v12 + regs14(t);
}

/* inline asm in a function with register variables: its clobbers of
   r8-r23 are saved around it, its operands come in r0-r5 */
static int asm_regs(int n)
{
    int i, s = 0, t = 3;
    for (i = 0; i < n; i++) {
#ifdef __vc4__
        __asm__ volatile("mov r8, r0\n\tmov r9, r0" ::: "r8", "r9");
        s += i * t;
        __asm__ volatile("add %0, %1" : "+r"(s) : "r"(i));
#else   /* the host's reference */
        s += i * t;
        s += i;
#endif
    }
    return s + t;
}

/* char, short and _Bool register variables widened to int (the integer
   promotions) are used in their register, with no copy: the variable
   written while its promoted value is still in use */
static int widen_regs(int n)
{
    unsigned char c = (unsigned char)(n * 37);
    signed char d = (signed char)(n * -29);
    short h = (short)(n * -1000);
    _Bool b = n & 1;
    int t = 0, k;
    for (k = 0; k < 6; k++) {
        t += c * 3 + d - h + (b ? 7 : 11);
        t ^= (c << 3) | (d >> 1);
        c = c * 5 + c;               /* the old value on both sides */
        d = (signed char)(d - (d >> 2) + id(d));
        h = (short)(h + c - d);
        t += (c > d) + (h < 0) + (d < 0 ? d : -d);
        t += id(c) + id(d) + id(h) + id(b);
        t += c++;
        t += c + d--;
        t += d;
        b = !b;
    }
    return t + c + d + h + b;
}

/* long long arguments to GCC code (ll_mix, ll_split in abi-main.c) and
   the 32x32 -> 64 multiply */
unsigned long long ll_mix(int a, unsigned long long b, int c, int d, int e,
                          unsigned long long f);
unsigned long long ll_split(int a, int b, int c, int d, int e, unsigned long long f);
static unsigned ll_calls(unsigned x)
{
    unsigned long long m = (unsigned long long)x * (x + 12345u);
    unsigned long long r = ll_mix(1, m, 2, 3, 4, m + 0x123456789ull);
    unsigned long long s = ll_split(5, 6, 7, 8, 9, m * 7);
    return (unsigned)m ^ (unsigned)(m >> 32) ^ (unsigned)r ^ (unsigned)(r >> 32)
           ^ (unsigned)s ^ (unsigned)(s >> 32);
}

/* a call in code that never runs (3 || f(x)) must not move the
   register that holds the store's address */
static int dead_target, *dead_p = &dead_target, **dead_pp = &dead_p;
static int dead_f(int x) { return x + 1; }
static int dead_call(int e)
{
    **dead_pp = 3 || dead_f(e);
    **dead_pp += 0 && dead_f(e + 1);
    return dead_target;
}

/* stack arguments in functions with register variables (#44): the
   saved registers grow with them, the arguments stay where the caller
   put them */
static int sa_g(int x) { return x * 3 + 1; }
static int stack_args(int a, int b, int c, int d, int e, int f, short g,
                      unsigned char h, int *p)
{
    int i, s = 0;
    short *pg = &g;
    for (i = 0; i < h; i++)
        s += sa_g(i + g) ^ (a + b * c - d + e * f);
    *p = s;
    return s + *pg + h;
}
static unsigned long long ll_stack(int a, int b, int c, int d, int e, int f,
                                   unsigned long long g, int h)
{
    int i;
    unsigned long long s = 0;
    for (i = 0; i < h; i++)
        s += g * (unsigned)(a + i) + sa_g(b + c + d + e + f);
    return s;
}

/* "?:" (#48): a value below it that does not fit r4/r5 moves to r8-r23,
   not the frame, and both values meet in one register; an empty first
   value leaves "b<cc> X; b Y; X:", which becomes one inverted branch */
static void cond_px(unsigned short *p, unsigned bits, unsigned sh,
                    unsigned fg, unsigned bg, unsigned n)
{
    unsigned b;
    for (b = 0; b < n; b++)
        p[b] = bits & (0x80u >> (b >> sh)) ? fg : bg;
}
static int cond_mix(int a, int b, int c, int d, int e)
{
    return a + (b > c ? sa_g(d) : e) * (c ? (d < e ? d : sa_g(e)) : b);
}
static unsigned cond_ll(unsigned long long x, int k, unsigned y)
{
    return (unsigned)(k > 2 ? x >> 4 : x) + (y ? y : k) * (x ? 3 : 5);
}

/* complete unrolling with -O2 (#14): the loop variable becomes a
   constant in each copy; loops that must stay loops (break, k changed,
   &k, a label) give their body back to the parser */
struct kk { int k; };
static unsigned ur_crc(const unsigned char *p, unsigned n)
{
    unsigned crc = 0xffffffffu;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xedb88320u & -(crc & 1));
    }
    return ~crc;
}
static int ur_mix(int *a, struct kk *q)
{
    int s = 0, k, j;
    unsigned char c;
    short h;
    for (k = 0; k < 4; k++)
        s += a[k] * k + q->k;          /* k after the loop: 4 */
    s = s * 7 + k;
    for (c = 3; c != 0; c--)
        s = s * 10 + c - 1;            /* unsigned char: c - 1 is int */
    for (h = 9; h >= -3; h -= 4) {
        int k = h * 2;                 /* a k of its own */
        s += k ? k : h;
    }
    for (k = 2; k < 2; k++)            /* runs never: k stays 2 */
        s += 1000;
    s += k;
    for (k = 0; (k <= 2); k++)         /* in parentheses, as csmith writes it */
        for (j = 0; j < 3; j++)        /* nested: both unrolled */
            s = s * 3 + (k == j ? 5 : k - j);
    for (k = 0; k < 5; k++) {          /* break: stays a loop */
        if (a[k] > 30)
            break;
        s += a[k];
    }
    for (k = 0; k < 2; k++)
        s = s * 2 + 59 + k;            /* a constant 59 (';') before the end */
    for (k = 0; k < 3; k++)            /* k changed: stays a loop */
        s += k++;
    for (k = 0; k < 4; k++) {          /* labels and goto: stay a loop */
        if (k == 1)
            goto skip;
        s += 3;
    skip:
        s ^= k;
    }
    for (k = 0; k < 3; k++)
        if (k & 1) s += 11; else s -= 2;  /* starts with if: not read ahead */
    return s;
}
static unsigned ur_uns(unsigned x)
{
    unsigned k, r = 0;
    for (k = 0; k < 3; k++)
        r += (x - k) >> 30;            /* unsigned int k: unsigned arithmetic */
    for (k = 6; k > 0; k -= 2)
        r = r * 5 + k;
    return r + k;
}

void run_tests(void)
{
    int a, b, c, d, e, f;
    unsigned u, v, w;

    a = sum(0); b = sum(3, 1, 2, 3); c = sum(9, 1, 2, 3, 4, 5, 6, 7, 8, 9);
    printf("sum %d %d %d\n", a, b, c);
    a = sum2(4, 2, 7, 8); b = sum2(1, 7, 1, 2, 3, 4, 5, 6, 7);
    printf("sum2 %d %d\n", a, b);
    printf("args8 %d\n", call8());
    u = ops(1000, 7, -1001, 7); v = ops(7, 1000, 123456, -5);
    w = ops(0x12345678, 3, -40, 9);
    printf("ops %u %u %u\n", u, v, w);
    printf("narrow %d\n", narrow());
    a = sw(0); b = sw(1); c = sw(3); d = sw(100); e = sw(-5); f = sw(77);
    printf("sw %d %d %d %d %d %d\n", a, b, c, d, e, f);
    a = loops(10); b = loops(40);
    printf("loops %d %d\n", a, b);
    printf("fib %d\n", fib(15));
    printf("structs %d\n", structs());
    printf("strings %d\n", strings("hello, VPU"));
    printf("addr_cast %d\n", addr_cast());
    printf("data_offsets %d\n", data_offsets());
    a = asr0(-1000001); b = asr0(77);
    printf("asr0 %d %d\n", a, b);
    a = regs14(3); b = regs16(5); c = regs14(-7); d = regs16(-1);
    printf("regs %d %d %d %d %d\n", a, b, c, d, a + b + c + d);
    printf("asm_regs %d\n", asm_regs(10));
    printf("widen_regs %d %d %d\n", widen_regs(3), widen_regs(-5), widen_regs(200));
    printf("ll_calls %u %u %u\n", ll_calls(3), ll_calls(0x89abcdefu), ll_calls(0xffffffffu));
    printf("dead_call %d\n", dead_call(5));
    a = stack_args(1, 2, 3, 4, 5, 6, -7, 200, &b);
    printf("stack_args %d %d\n", a, b);
    {
        unsigned long long l = ll_stack(1, 2, 3, 4, 5, 6, 0x123456789ull, 5);
        printf("ll_stack %u %u\n", (unsigned)l, (unsigned)(l >> 32));
    }
    {
        unsigned short px[16];
        unsigned i, s = 0;
        cond_px(px, 0xa5, 1, 0x1234, 0xbeef, 16);
        for (i = 0; i < 16; i++)
            s = s * 31 + px[i];
        printf("cond %u %d %d %u %u\n", s, cond_mix(1, 5, 3, 4, 9),
               cond_mix(2, 1, 0, 7, 8), cond_ll(0x123456789ull, 4, 0),
               cond_ll(0, 1, 7));
    }
    {
        int arr[5] = { 3, 9, 27, 81, 5 };
        struct kk q = { 100 };
        unsigned char m[9] = "123456789";
        printf("unroll %u %d %u %u\n", ur_crc(m, 9), ur_mix(arr, &q),
               ur_uns(1), ur_uns(0x80000001u));
    }
}
