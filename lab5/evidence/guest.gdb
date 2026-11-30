set pagination off
set confirm off
file bin/kernel
set architecture riscv:rv64
target remote localhost:1235
add-symbol-file obj/__user_hello.out
tbreak *0x8000a2
continue
printf "GUEST BEFORE ECALL: pc=%#lx a0=%ld a1=%ld\n", $pc, $a0, $a1
x/i $pc
tbreak __alltraps
continue
printf "GUEST AFTER ECALL: pc=%#lx\n", $pc
break exception_handler if tf->cause == 8
continue
printf "GUEST ECALL: cause=%ld epc=%#lx a0=%ld a1=%ld status=%#lx\n", tf->cause, tf->epc, tf->gpr.a0, tf->gpr.a1, tf->status
x/i tf->epc
set $saved_tf = tf
disable breakpoints
tbreak __trapret
continue
printf "GUEST AFTER DISPATCH: epc=%#lx result=%ld\n", $saved_tf->epc, $saved_tf->gpr.a0
tbreak *0xffffffffc0200d9e
continue
printf "GUEST BEFORE SRET: pc=%#lx sepc=%#lx sstatus=%#lx\n", $pc, $saved_tf->epc, $saved_tf->status
x/i $pc
tbreak *$saved_tf->epc
continue
printf "GUEST AFTER SRET: pc=%#lx result=%ld\n", $pc, $a0
continue
