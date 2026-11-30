#include <ulib.h>
#include <stdio.h>

static volatile int data[2048] __attribute__((aligned(4096)));
static void __attribute__((noinline,used)) readonly_target(void) {asm volatile("nop");}
int main(void) {
    data[0]=17;data[1024]=31;
    int pid=fork(),code;
    assert(pid>=0);
    if(pid==0) {
        assert(data[0]==17 && data[1024]==31);
        data[0]=99;
        int nested=fork();assert(nested>=0);
        if(nested==0) {data[1024]=77;exit(7);}
        assert(waitpid(nested,&code)==0 && code==7);
        assert(data[0]==99 && data[1024]==31);
        exit(37);
    }
    assert(waitpid(pid,&code)==0 && code==37);
    assert(data[0]==17 && data[1024]==31);
    cprintf("COW user store/nested fork isolation pass.\n");

    // Status copy spans two COW pages. A second live child retains both pages.
    int *status=(int *)((char *)data+4094);
    int sentinel=fork();assert(sentinel>=0);
    if(sentinel==0) {for(int i=0;i<30;i++) yield();assert(data[0]==17 && data[1024]==31);exit(0);}
    pid=fork();assert(pid>=0);
    if(pid==0) exit(0x12345678);
    assert(waitpid(pid,status)==0);
    assert(*(volatile unsigned char *)status==0x78);
    assert(*((volatile unsigned char *)status+3)==0x12);
    assert(waitpid(sentinel,&code)==0 && code==0);
    cprintf("COW cross-page kernel copyout pass.\n");

    pid=fork();assert(pid>=0);
    if(pid==0) {*(volatile unsigned char *)(uintptr_t)readonly_target=0;exit(99);}
    assert(waitpid(pid,&code)==0 && code==-3);
    readonly_target();
    cprintf("COW readonly text protection pass.\n");
    return 0;
}
