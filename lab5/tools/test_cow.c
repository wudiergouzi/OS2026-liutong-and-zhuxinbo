#include <vmm.h>
#include <pmm.h>
#include <kmalloc.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include <error.h>

static struct mm_struct *test_mm(void) {
    struct mm_struct *mm=mm_create();
    assert(mm);
    struct Page *root=alloc_page();assert(root);
    mm->pgdir=page2kva(root);
    memcpy(mm->pgdir,boot_pgdir_va,PGSIZE);
    return mm;
}
static void drop_mm(struct mm_struct *mm) {
    exit_mmap(mm);free_page(kva2page(mm->pgdir));mm_destroy(mm);
}
void test_cow(void) {
    size_t before=nr_free_pages();
    struct mm_struct *a=test_mm(),*b=test_mm();
    assert(mm_map(a,UTEXT,PGSIZE,VM_READ|VM_WRITE,NULL)==0);
    struct Page *original=pgdir_alloc_page(a->pgdir,UTEXT,PTE_U|PTE_R|PTE_W);
    assert(original);memset(page2kva(original),0,PGSIZE);
    *(int *)page2kva(original)=17;
    assert(dup_mmap(b,a)==0);
    pte_t *ap=get_pte(a->pgdir,UTEXT,0),*bp=get_pte(b->pgdir,UTEXT,0);
    assert(pte2page(*ap)==pte2page(*bp) && page_ref(original)==2);
    assert((*ap&PTE_COW) && (*bp&PTE_COW) && !(*ap&PTE_W) && !(*bp&PTE_W));
    cprintf("[COW shared PFN and readonly flags] PASS\n");

    // A minimal, deliberately unsafe kernel alias writer models bypassing
    // COW during privileged access. Never exposed as a syscall.
    *(int *)page2kva(pte2page(*bp))=99;
    assert(*(int *)page2kva(pte2page(*ap))==99);
    cprintf("[Dirty COW model: unsafe alias corrupts other mapping] REPRODUCED\n");
    *(int *)page2kva(original)=17;

    // Exhaust physical pages: splitting must fail without changing either PTE.
    struct Page *held=NULL,*p;
    while((p=alloc_page())!=NULL) {*(struct Page **)page2kva(p)=held;held=p;}
    pte_t olda=*ap,oldb=*bp;
    assert(cow_resolve(b,UTEXT)==-E_NO_MEM);
    assert(*ap==olda && *bp==oldb && page_ref(original)==2);
    int value=23;
    assert(!copy_to_user(b,(void *)UTEXT,&value,sizeof(value)));
    assert(*(int *)page2kva(original)==17);
    while(held) {p=held;held=*(struct Page **)page2kva(p);free_page(p);}
    cprintf("[COW OOM leaves mappings and contents intact] PASS\n");

    // Deterministic interleaving model: pin the old page, split the mapping,
    // then let a stale privileged writer use its previously captured alias.
    struct Page *pinned=pte2page(*bp);
    page_ref_inc(pinned);
    assert(cow_resolve(b,UTEXT)==0);
    *(int *)page2kva(pinned)=99;
    assert(*(int *)page2kva(pte2page(*ap))==99);
    assert(*(int *)page2kva(pte2page(*bp))==17);
    *(int *)page2kva(pinned)=17;
    page_ref_dec(pinned);
    cprintf("[Dirty COW model: stale pinned alias after split] REPRODUCED\n");

    assert(copy_to_user(b,(void *)UTEXT,&value,sizeof(value)));
    assert(pte2page(*ap)!=pte2page(*bp));
    assert(*(int *)page2kva(pte2page(*ap))==17);
    assert(*(int *)page2kva(pte2page(*bp))==23);
    assert((*bp&PTE_W) && !(*bp&PTE_COW));
    cprintf("[Dirty COW model: checked kernel write isolates pages] PASS\n");
    size_t pages=nr_free_pages();
    assert(cow_resolve(a,UTEXT)==0);
    assert(nr_free_pages()==pages && (*ap&PTE_W) && !(*ap&PTE_COW));
    cprintf("[COW last owner restores W without allocation] PASS\n");

    assert(mm_map(a,UTEXT+PGSIZE,PGSIZE,VM_READ,NULL)==0);
    p=pgdir_alloc_page(a->pgdir,UTEXT+PGSIZE,PTE_U|PTE_R);assert(p);
    memset(page2kva(p),0,PGSIZE);
    assert(!copy_to_user(a,(void *)(UTEXT+PGSIZE),&value,sizeof(value)));
    assert(cow_resolve(a,UTEXT+PGSIZE)==-E_INVAL);
    assert(*(int *)page2kva(p)==0);
    unsigned char pair[2]={0x12,0x34};
    unsigned char prior=*((unsigned char *)page2kva(pte2page(*ap))+PGSIZE-1);
    assert(!copy_to_user(a,(void *)(UTEXT+PGSIZE-1),pair,sizeof(pair)));
    assert(*((unsigned char *)page2kva(pte2page(*ap))+PGSIZE-1)==prior);
    cprintf("[COW true readonly page never becomes writable] PASS\n");
    drop_mm(b);drop_mm(a);
    assert(nr_free_pages()==before);
    cprintf("[COW all references and page tables reclaimed] PASS\n");
}
