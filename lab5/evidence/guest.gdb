set pagination off
set confirm off
file bin/kernel
set architecture riscv:rv64
target remote localhost:1235
break exception_handler if tf->cause == 8
continue
printf "GUEST ECALL: cause=%ld epc=%#lx a0=%ld a1=%ld status=%#lx\n", tf->cause, tf->epc, tf->gpr.a0, tf->gpr.a1, tf->status
x/i tf->epc
set $saved_tf = tf
disable 1
tbreak __trapret
continue
printf "GUEST AFTER DISPATCH: epc=%#lx result=%ld\n", $saved_tf->epc, $saved_tf->gpr.a0
continue
