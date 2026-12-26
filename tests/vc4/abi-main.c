/*
 * Driver for abi-test.c in the resim simulator (built with vc4-elf-gcc).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
void sim_uart_init(void);
void run_tests(void);
int printf(const char *fmt, ...);
int sum(int n, ...);
/* long long arguments from vc4-tcc code (abi-test.c ll_calls): in the
   next two registers, low first, split between r5 and the stack */
unsigned long long ll_mix(int a, unsigned long long b, int c, int d, int e,
                          unsigned long long f)
{
    return b * 3 + f + (unsigned long long)(unsigned)(a + c * 5 + d * 7 + e * 11) * 0x10001u;
}
unsigned long long ll_split(int a, int b, int c, int d, int e, unsigned long long f)
{
    return f ^ ((unsigned long long)(unsigned)(a + b + c + d + e) << 33);
}

int main(void)
{
    sim_uart_init();
    run_tests();
    /* a variadic TCC function called from GCC code */
    printf("gcc-calls-sum %d\n", sum(7, 7, 6, 5, 4, 3, 2, 1));
    return 0;
}
