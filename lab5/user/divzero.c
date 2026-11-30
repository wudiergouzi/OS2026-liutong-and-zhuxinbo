#include <stdio.h>
#include <ulib.h>

int zero;

int
main(void) {
    int value;
    // C division by zero is undefined; exercise the RISC-V DIV instruction.
    asm volatile("divw %0, %1, %2" : "=r"(value) : "r"(1), "r"(zero));
    cprintf("value is %d.\n", value);
    panic("FAIL: T.T\n");
}
