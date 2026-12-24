// Values returned in the flags, as handwritten assembly does (UPX' decompressor, for one).
#include <stdio.h>
__attribute__((naked, noinline)) static void odd(void) { __asm__("testl $1, %edi; stc; jnz 1f; clc; 1: ret"); }        // CF = edi & 1
__attribute__((naked, noinline)) static void zero(void) { __asm__("testl %edi, %edi; ret"); }                          // ZF, SF
__attribute__((naked, noinline)) static void pass(void) { __asm__("movl $0, %eax; adcl $0, %eax; ret"); }              // eax = CF, as it came
int main(void) {
    void (*volatile f)(void) = odd;
    void (*volatile p)(void) = pass;
    unsigned bits = 0, direct = 0, z = 0, in = 0;
    for (int round = 0; round < 3000; round++) {
        bits = direct = z = in = 0;
        for (unsigned i = 0; i < 32; i++) {
            unsigned v = 0x9E3779B9u >> i;
            __asm__ volatile("movl %2, %%edi; call *%1; adcl %0, %0" : "+r"(bits) : "r"(f), "r"(v) : "rdi", "cc", "memory");
            __asm__ volatile("movl %1, %%edi; call %P2; adcl %0, %0" : "+r"(direct) : "r"(v), "i"(odd) : "rdi", "cc", "memory");
            __asm__ volatile("movl %1, %%edi; call %P2; jz 1f; js 1f; incl %0; 1:" : "+r"(z) : "r"(v), "i"(zero) : "rdi", "cc", "memory");
            __asm__ volatile("btl $0, %1; call *%2; addl %%eax, %0; testl %%eax, %%eax" : "+r"(in) : "r"(v), "r"(p) : "rax", "cc", "memory");
        }
    }
    unsigned want = 0, ones = 0;
    for (int i = 0; i < 32; i++) { want = want << 1 | (0x9E3779B9u >> i & 1); ones += 0x9E3779B9u >> i & 1; }
    int ok = bits == want && direct == want && z == 31;
    printf("%s: flags across calls %08x %08x %08x, %u, %u of %u\n", ok ? "PASS" : "FAIL", want, bits, direct, z, in, ones);
    return !ok;
}
