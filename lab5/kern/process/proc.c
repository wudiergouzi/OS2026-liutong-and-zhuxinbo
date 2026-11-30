#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>
#include <sbi.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

//lab4 2411526
void proc_run(struct proc_struct *proc)
{
    if (proc != current) {
        bool intr_flag;
        local_intr_save(intr_flag);
        struct proc_struct *prev = current;
        current = proc;
        write_csr(satp, ((uintptr_t)SATP_MODE_SV39 << 60) | (proc->pgdir >> RISCV_PGSHIFT));
        flush_tlb();
        switch_to(&prev->context, &proc->context);
        local_intr_restore(intr_flag);
    }
}

//lab5 function2 2411339
static struct proc_struct *alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(*proc));
    if (proc != NULL) {
        memset(proc, 0, sizeof(*proc));
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->pgdir = boot_pgdir_pa;
        list_init(&proc->list_link);
        list_init(&proc->hash_link);
    }
    return proc;
}


// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return memcpy(proc->name, name, PROC_NAME_LEN);
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}






// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}

//lab5 function2 2411339
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(tf));
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;
    tf.epc = (uintptr_t)kernel_thread_entry;
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}


// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}

// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}

//lab5 function3 2411339
static int copy_mm(uint32_t flags, struct proc_struct *proc) {
    struct mm_struct *mm=current->mm;
    if(!mm) return 0;
    if(!(flags&CLONE_VM)) {
        struct mm_struct *new=mm_create();
        if(!new) return -E_NO_MEM;
        if(setup_pgdir(new)) {mm_destroy(new);return -E_NO_MEM;}
        lock_mm(mm);int ret=dup_mmap(new,mm);unlock_mm(mm);
        if(ret) {exit_mmap(new);put_pgdir(new);mm_destroy(new);return ret;}
        mm=new;
    }
    mm_count_inc(mm);proc->mm=mm;proc->pgdir=PADDR(mm->pgdir);return 0;
}




//lab5 function2 2411339


//lab5 function3 2411339
static void copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf)
{
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    memcpy(proc->tf, tf, sizeof(*tf));
    proc->tf->gpr.a0 = 0;
    proc->tf->gpr.sp = esp != 0 ? esp : (uintptr_t)proc->tf;
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)proc->tf;
}
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    if (nr_process >= MAX_PROCESS) return -E_NO_FREE_PROC;
    struct proc_struct *proc = alloc_proc();
    if (proc == NULL) return -E_NO_MEM;
    proc->parent = current;
    if (setup_kstack(proc) != 0) goto free_proc;
    int ret = copy_mm(clone_flags, proc);
    if (ret != 0) {
        put_kstack(proc);
        kfree(proc);
        return ret;
    }
    copy_thread(proc, stack, tf);
    bool intr_flag;
    local_intr_save(intr_flag);
    proc->pid = get_pid();
    hash_proc(proc);
    set_links(proc);
    wakeup_proc(proc);
    local_intr_restore(intr_flag);
    return proc->pid;
free_proc:
    kfree(proc);
    return -E_NO_MEM;
}


//lab5 function4 2411339
int do_yield(void) {current->need_resched=1;return 0;}
int do_kill(int pid) {
    struct proc_struct *p=find_proc(pid);
    if(!p || p==idleproc || p==initproc) return -E_INVAL;
    if(p->flags&PF_EXITING) return -E_KILLED;
    p->flags|=PF_EXITING;
    if(p->wait_state&WT_INTERRUPTED) wakeup_proc(p);
    return 0;
}
static void release_mm(void) {
    struct mm_struct *mm=current->mm;
    if(!mm) return;
    lsatp(boot_pgdir_pa);flush_tlb();
    current->mm=NULL;current->pgdir=boot_pgdir_pa;
    if(mm_count_dec(mm)==0) {exit_mmap(mm);put_pgdir(mm);mm_destroy(mm);}
}
int do_exit(int code) {
    assert(current!=idleproc && current!=initproc);
    release_mm();
    bool flag;local_intr_save(flag);
    current->exit_code=code;current->state=PROC_ZOMBIE;
    if(current->parent->wait_state==WT_CHILD) wakeup_proc(current->parent);
    while(current->cptr) {
        struct proc_struct *p=current->cptr;
        remove_links(p);p->parent=initproc;set_links(p);
        if(p->state==PROC_ZOMBIE && initproc->wait_state==WT_CHILD) wakeup_proc(initproc);
    }
    schedule();panic("zombie resumed");
}
int do_wait(int pid, int *code_store) {
    if(code_store && !user_mem_check(current->mm,(uintptr_t)code_store,sizeof(int),1)) return -E_INVAL;
    bool flag;local_intr_save(flag);
    for(;;) {
        bool found=0;
        for(struct proc_struct *p=current->cptr;p;p=p->optr) {
            if(pid!=0 && p->pid!=pid) continue;
            found=1;
            if(p->state==PROC_ZOMBIE) {
                if(code_store && !copy_to_user(current->mm,code_store,&p->exit_code,sizeof(int))) {
                    local_intr_restore(flag);return -E_NO_MEM;
                }
                unhash_proc(p);remove_links(p);put_kstack(p);kfree(p);
                local_intr_restore(flag);return 0;
            }
        }
        if(!found) {local_intr_restore(flag);return -E_BAD_PROC;}
        current->state=PROC_SLEEPING;current->wait_state=WT_CHILD;schedule();
        if(current->flags&PF_EXITING) {local_intr_restore(flag);do_exit(-E_KILLED);}
    }
}

//lab5 function2 2411339
static int load_icode(unsigned char *binary, size_t size) {
    if(size<sizeof(struct elfhdr)) return -E_INVAL_ELF;
    struct elfhdr *elf=(void *)binary;
    if(elf->e_magic!=ELF_MAGIC || elf->e_phentsize!=sizeof(struct proghdr) ||
       elf->e_phoff>size || elf->e_phnum>(size-elf->e_phoff)/sizeof(struct proghdr)) return -E_INVAL_ELF;
    struct mm_struct *mm=mm_create();
    if(!mm) return -E_NO_MEM;
    if(setup_pgdir(mm)) {mm_destroy(mm);return -E_NO_MEM;}
    int ret=-E_INVAL_ELF;
    struct proghdr *ph=(void *)(binary+elf->e_phoff);
    for(int i=0;i<elf->e_phnum;i++,ph++) {
        if(ph->p_type!=ELF_PT_LOAD || !ph->p_memsz) continue;
        if(ph->p_filesz>ph->p_memsz || ph->p_offset>size || ph->p_filesz>size-ph->p_offset ||
           ph->p_va+ph->p_memsz<ph->p_va || !USER_ACCESS(ph->p_va,ph->p_va+ph->p_memsz)) goto fail;
        uint32_t flags=0,perm=PTE_U;
        if(ph->p_flags&ELF_PF_R) {flags|=VM_READ;perm|=PTE_R;}
        if(ph->p_flags&ELF_PF_W) {flags|=VM_WRITE;perm|=PTE_W|PTE_R;}
        if(ph->p_flags&ELF_PF_X) {flags|=VM_EXEC;perm|=PTE_X;}
        if((ret=mm_map(mm,ph->p_va,ph->p_memsz,flags,NULL))) goto fail;
        for(uintptr_t a=ROUNDDOWN(ph->p_va,PGSIZE);a<ph->p_va+ph->p_memsz;a+=PGSIZE) {
            struct Page *p=pgdir_alloc_page(mm->pgdir,a,perm);
            if(!p) {ret=-E_NO_MEM;goto fail;}
            memset(page2kva(p),0,PGSIZE);
            uintptr_t lo=a>ph->p_va?a:ph->p_va,hi=a+PGSIZE;
            if(hi>ph->p_va+ph->p_filesz) hi=ph->p_va+ph->p_filesz;
            if(hi>lo) memcpy(page2kva(p)+(lo-a),binary+ph->p_offset+(lo-ph->p_va),hi-lo);
        }
    }
    struct vma_struct *entry=find_vma(mm,elf->e_entry);
    if(!entry || !(entry->vm_flags&VM_EXEC)) {ret=-E_INVAL_ELF;goto fail;}
    if((ret=mm_map(mm,USTACKTOP-USTACKSIZE,USTACKSIZE,VM_READ|VM_WRITE|VM_STACK,NULL))) goto fail;
    for(uintptr_t a=USTACKTOP-USTACKSIZE+PGSIZE;a<USTACKTOP;a+=PGSIZE) {
        struct Page *p=pgdir_alloc_page(mm->pgdir,a,PTE_U|PTE_R|PTE_W);
        if(!p) {ret=-E_NO_MEM;goto fail;}
        memset(page2kva(p),0,PGSIZE);
    }
    mm_count_inc(mm);current->mm=mm;current->pgdir=PADDR(mm->pgdir);
    uintptr_t status=current->tf->status;
    memset(current->tf,0,sizeof(*current->tf));
    current->tf->gpr.sp=USTACKTOP;current->tf->epc=elf->e_entry;
    current->tf->status=(status|SSTATUS_SPIE)&~(SSTATUS_SPP|SSTATUS_SIE);
    lsatp(current->pgdir);flush_tlb();asm volatile("fence.i" ::: "memory");return 0;
fail:
    exit_mmap(mm);put_pgdir(mm);mm_destroy(mm);return ret;
}
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size) {
    char local[PROC_NAME_LEN+1];
    if(len>PROC_NAME_LEN) len=PROC_NAME_LEN;
    if(!user_mem_check(current->mm,(uintptr_t)name,len,0) ||
       !user_mem_check(current->mm,(uintptr_t)binary,size,0)) return -E_INVAL;
    memset(local,0,sizeof(local));memcpy(local,name,len);
    // Preserve a user-supplied ELF across destruction of its old address space.
    unsigned char *image=binary;
    if(current->mm) {image=kmalloc(size);if(!image) return -E_NO_MEM;memcpy(image,binary,size);}
    bool copied=current->mm!=NULL;
    release_mm();int ret=load_icode(image,size);
    if(copied) kfree(image);
    if(ret) do_exit(ret);
    set_proc_name(current,local);return 0;
}
static int kernel_execve(const char *name, unsigned char *binary, size_t size) {
    struct trapframe tf;
    memset(&tf,0,sizeof(tf));tf.status=read_csr(sstatus);
    struct trapframe *saved=current->tf;current->tf=&tf;
    int ret=do_execve(name,strlen(name),binary,size);
    if(ret) {current->tf=saved;return ret;}
    forkrets(&tf);panic("exec returned");
}



#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)


//lab5 function2 2411339




static int user_main(void *arg) {
#ifdef TEST
    KERNEL_EXECVE2(TEST,TESTSTART,TESTSIZE);
#else
    KERNEL_EXECVE(hello);
#endif
    panic("user_main returned");
}
static int init_main(void *arg) {
    size_t free_before=nr_free_pages();
    int pid=kernel_thread(user_main,NULL,0);assert(pid>0);
    while(do_wait(0,NULL)==0) schedule();
    cprintf("all user-mode processes have quit.\n");
    assert(nr_free_pages()==free_before);
    cprintf("init check memory pass.\n");
    sbi_shutdown();return 0;
}

void proc_init(void)
{
    list_init(&proc_list);
    for (int i = 0; i < HASH_LIST_SIZE; i++) list_init(&hash_list[i]);
    idleproc = alloc_proc();
    assert(idleproc != NULL);
    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, "idle");
    nr_process++;
    current = idleproc;
    int pid = kernel_thread(init_main, "Hello world!!", 0);
    assert(pid > 0);
    initproc = find_proc(pid);
    assert(initproc != NULL && initproc->pid == 1);
    set_proc_name(initproc, "init");
}
void cpu_idle(void) {while(1) if(current->need_resched) schedule();}
