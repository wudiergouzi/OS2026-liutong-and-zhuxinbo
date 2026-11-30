set pagination off
set confirm off
break riscv_cpu_do_interrupt if ((RISCVCPU *)cs)->env.priv == 0 && cs->exception_index == 8
commands
silent
printf "HOST ECALL: priv=%ld pc=%#lx syscall=%ld\n", ((RISCVCPU *)cs)->env.priv, ((RISCVCPU *)cs)->env.pc, ((RISCVCPU *)cs)->env.gpr[10]
disable 1
continue
end
break helper_sret if env->sepc < 0x80000000
commands
silent
printf "HOST SRET: priv=%ld sepc=%#lx mstatus=%#lx\n", env->priv, env->sepc, env->mstatus
continue
end
run
