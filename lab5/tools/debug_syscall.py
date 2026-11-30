"""Run guest and host GDB together; host GDB starts QEMU to avoid ptrace attach."""
import pathlib, subprocess, time, re

root = pathlib.Path(__file__).resolve().parents[1]
ev = root / 'evidence'
qemu = pathlib.Path('/home/wudiergouzi/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64')
bios = qemu.parents[1] / 'pc-bios/opensbi-riscv64-virt-fw_jump.bin'
def instruction_address(elf, instruction):
    dump=subprocess.check_output(['riscv64-unknown-elf-objdump','-d',elf],cwd=root,text=True)
    match=re.search(r'^\s*([0-9a-f]+):\s+[0-9a-f]+\s+'+instruction+r'\b',dump,re.M)
    assert match,(elf,instruction)
    return match.group(1)
ecall=instruction_address('obj/__user_hello.out','ecall')
sret=instruction_address('bin/kernel','sret')
host_commands = '''set pagination off
set confirm off
break riscv_cpu_do_interrupt if ((RISCVCPU *)cs)->env.priv == 0 && cs->exception_index == 8
commands
silent
printf "HOST ECALL: priv=%ld pc=%#lx syscall=%ld\\n", ((RISCVCPU *)cs)->env.priv, ((RISCVCPU *)cs)->env.pc, ((RISCVCPU *)cs)->env.gpr[10]
disable 1
continue
end
break helper_sret if env->sepc < 0x80000000
commands
silent
printf "HOST SRET: priv=%ld sepc=%#lx mstatus=%#lx\\n", env->priv, env->sepc, env->mstatus
continue
end
break trans_ecall if ctx->base.pc_next < 0x80000000
commands
silent
printf "HOST TCG: translating user ECALL at %#lx\\n", ctx->base.pc_next
disable 3
continue
end
break trans_sret
commands
silent
printf "HOST TCG: translating SRET at %#lx\\n", ctx->base.pc_next
disable 4
continue
end
run
'''
guest_commands = '''set pagination off
set confirm off
file bin/kernel
set architecture riscv:rv64
target remote localhost:1235
add-symbol-file obj/__user_hello.out
tbreak *0xECALL_ADDRESS
continue
printf "GUEST BEFORE ECALL: pc=%#lx a0=%ld a1=%ld\\n", $pc, $a0, $a1
x/i $pc
tbreak __alltraps
continue
printf "GUEST AFTER ECALL: pc=%#lx\\n", $pc
break exception_handler if tf->cause == 8
continue
printf "GUEST ECALL: cause=%ld epc=%#lx a0=%ld a1=%ld status=%#lx\\n", tf->cause, tf->epc, tf->gpr.a0, tf->gpr.a1, tf->status
x/i tf->epc
set $saved_tf = tf
disable breakpoints
tbreak __trapret
continue
printf "GUEST AFTER DISPATCH: epc=%#lx result=%ld\\n", $saved_tf->epc, $saved_tf->gpr.a0
tbreak *0xSRET_ADDRESS
continue
printf "GUEST BEFORE SRET: pc=%#lx sepc=%#lx sstatus=%#lx\\n", $pc, $saved_tf->epc, $saved_tf->status
x/i $pc
tbreak *$saved_tf->epc
continue
printf "GUEST AFTER SRET: pc=%#lx result=%ld\\n", $pc, $a0
continue
'''
guest_commands=guest_commands.replace('ECALL_ADDRESS',ecall).replace('SRET_ADDRESS',sret)
(ev/'host.gdb').write_text(host_commands)
(ev/'guest.gdb').write_text(guest_commands)
with (ev/'host-gdb.log').open('w') as hostlog:
    host = subprocess.Popen(['gdb','-q','-batch','-x',str(ev/'host.gdb'),'--args',str(qemu),
        '-machine','virt','-nographic','-bios',str(bios),'-kernel','bin/ucore.img',
        '-S','-gdb','tcp::1235'], cwd=root, stdout=hostlog, stderr=subprocess.STDOUT)
    try:
        time.sleep(2)
        guest = subprocess.run(['gdb-multiarch','-q','-batch','-x',str(ev/'guest.gdb')],
            cwd=root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=40)
        (ev/'guest-gdb.log').write_bytes(guest.stdout)
        host.wait(timeout=10)
    finally:
        if host.poll() is None: host.terminate(); host.wait(timeout=5)
assert 'HOST ECALL:' in (ev/'host-gdb.log').read_text()
assert 'HOST SRET:' in (ev/'host-gdb.log').read_text()
assert 'HOST TCG:' in (ev/'host-gdb.log').read_text()
assert 'translating user ECALL' in (ev/'host-gdb.log').read_text()
assert 'translating SRET' in (ev/'host-gdb.log').read_text()
assert 'GUEST AFTER DISPATCH:' in (ev/'guest-gdb.log').read_text()
assert 'GUEST AFTER SRET:' in (ev/'guest-gdb.log').read_text()
guest_text=(ev/'guest-gdb.log').read_text()
before=int(re.search(r'GUEST BEFORE ECALL: pc=(0x[0-9a-f]+)',guest_text)[1],16)
after=int(re.search(r'GUEST AFTER SRET: pc=(0x[0-9a-f]+) result=0',guest_text)[1],16)
assert after==before+4
assert 'exited normally' in (ev/'host-gdb.log').read_text()
print('Dual GDB syscall observation captured.')
