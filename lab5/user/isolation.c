#include <ulib.h>
#include <stdio.h>

static volatile int shared_value = 17;
int main(void) {
    int pid = fork(), code = 0;
    assert(pid >= 0);
    if (pid == 0) {
        assert(shared_value == 17);
        shared_value = 99;
        exit(37);
    }
    assert(waitpid(pid, &code) == 0 && code == 37);
    assert(shared_value == 17);
    assert(waitpid(pid, NULL) != 0);
    for (int i = 0; i < 64; i++) {
        pid = fork();
        assert(pid >= 0);
        if (pid == 0) exit(i);
        assert(waitpid(pid, &code) == 0 && code == i);
    }
    cprintf("isolation/status/repeated reap pass.\n");
    return 0;
}
