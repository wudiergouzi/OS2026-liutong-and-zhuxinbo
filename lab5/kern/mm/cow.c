#include <vmm.h>
#include <pmm.h>
#include <error.h>
#include <string.h>
#include <sync.h>

//lab5 Challenge 2411526: single-core COW transaction, including kernel writers.
int cow_resolve(struct mm_struct *mm, uintptr_t addr) {
    if(!mm) return -E_INVAL;
    bool flag;
    local_intr_save(flag);
    struct vma_struct *vma=find_vma(mm,addr);
    pte_t *pte=get_pte(mm->pgdir,addr,0);
    int ret=-E_INVAL;
    if(!vma || !(vma->vm_flags&VM_WRITE) || !pte ||
       ((*pte&(PTE_V|PTE_U|PTE_COW))!=(PTE_V|PTE_U|PTE_COW))) goto out;
    struct Page *old=pte2page(*pte);
    uint32_t perm=(*pte&(PTE_USER|PTE_A|PTE_D))|PTE_W;
    if(page_ref(old)==1) {
        *pte=(*pte&~PTE_COW)|PTE_W;
        tlb_invalidate(mm->pgdir,addr);
        ret=0;
    } else {
        struct Page *new=alloc_page();
        if(!new) {ret=-E_NO_MEM;goto out;}
        memcpy(page2kva(new),page2kva(old),PGSIZE);
        ret=page_insert(mm->pgdir,new,ROUNDDOWN(addr,PGSIZE),perm);
        if(ret) free_page(new);
    }
out:
    local_intr_restore(flag);
    return ret;
}
