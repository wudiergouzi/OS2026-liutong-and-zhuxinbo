#include <unistd.h>
#include <proc.h>
#include <syscall.h>
#include <trap.h>
#include <stdio.h>
#include <pmm.h>
#include <assert.h>


#include <error.h>
#include <vmm.h>
//lab5 function1 2411526
static int sys_exit(uint64_t a[]) {return do_exit((int)a[0]);}
static int sys_fork(uint64_t a[]) {return do_fork(0,current->tf->gpr.sp,current->tf);}
static int sys_wait(uint64_t a[]) {return do_wait((int)a[0],(int *)a[1]);}
static int sys_exec(uint64_t a[]) {return do_execve((char *)a[0],a[1],(void *)a[2],a[3]);}
static int sys_yield(uint64_t a[]) {return do_yield();}
static int sys_kill(uint64_t a[]) {return do_kill((int)a[0]);}
static int sys_getpid(uint64_t a[]) {return current->pid;}
static int sys_putc(uint64_t a[]) {cputchar((int)a[0]);return 0;}
static int sys_pgdir(uint64_t a[]) {
    struct mm_struct *mm=current->mm;
    if (!mm) return 0;
    for(list_entry_t *le=list_next(&mm->mmap_list); le!=&mm->mmap_list; le=list_next(le)) {
        struct vma_struct *v=le2vma(le,list_link);
        cprintf("VMA [%016lx, %016lx) flags=%x\n",v->vm_start,v->vm_end,v->vm_flags);
        for(uintptr_t va=v->vm_start;va<v->vm_end;va+=PGSIZE) {
            pte_t *pte=get_pte(mm->pgdir,va,0);
            if(pte && (*pte&PTE_V)) cprintf("  %016lx -> %016lx flags=%x\n",va,PTE_ADDR(*pte),(unsigned)(*pte&0x3ff));
        }
    }
    return 0;
}
static int (*syscalls[])(uint64_t arg[]) = {
    [SYS_exit]              sys_exit,
    [SYS_fork]              sys_fork,
    [SYS_wait]              sys_wait,
    [SYS_exec]              sys_exec,
    [SYS_yield]             sys_yield,
    [SYS_kill]              sys_kill,
    [SYS_getpid]            sys_getpid,
    [SYS_putc]              sys_putc,
    [SYS_pgdir]             sys_pgdir,
};

#define NUM_SYSCALLS        ((sizeof(syscalls)) / (sizeof(syscalls[0])))

//lab5 function1 2411526

void syscall(void) {
    struct pushregs *r=&current->tf->gpr;
    uint64_t n=r->a0, args[]={r->a1,r->a2,r->a3,r->a4,r->a5};
    r->a0=(n<NUM_SYSCALLS && syscalls[n]) ? syscalls[n](args) : -E_INVAL;
}
