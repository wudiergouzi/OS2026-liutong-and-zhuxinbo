# Lab 5：用户进程与系统调用实验报告

小组成员：刘通（2411526）、朱信博（2411339）。实验日期：2026-12-01。

本报告依据课程提供的 Lab 5 初始代码和本地实验指导编写。代码由 AI 辅助实现，在 WSL 的 RISC-V 工具链、QEMU/OpenSBI 环境中实测。下面的 spec 和 prompt 是本次实现约束及提示内容的整理，不是历史对话的逐字记录。

## 1. 小组分工

| 成员 | 分工任务 |
| --- | --- |
| 刘通（2411526） | 系统调用分发、用户态异常入口和恢复、页表与物理页复制；整理系统调用调试证据、异常与地址空间相关说明。 |
| 朱信博（2411339） | 进程创建、ELF 加载、fork、exit/wait/kill；整理生命周期测试、内存回收问题及报告。 |

两人共同复核接口、测试结果和报告。

## 2. 实验整体逻辑

Lab 2 提供物理页分配，Lab 3 提供 Trap 现场保存和恢复，Lab 4 提供内核线程及上下文切换。Lab 5 在这些基础上补齐用户地址空间、系统调用、程序装载及用户进程生命周期。

执行顺序为：

```text
kern_init → pmm_init / idt_init / vmm_init → proc_init
  → idle(pid=0) → schedule → init_main(pid=1)
  → kernel_thread(user_main) → user_main(pid=2)
  → kernel_execve → do_execve → load_icode
  → forkrets → __trapret → sret → 用户程序

用户库 → ecall → __alltraps → trap → exception_handler
  → syscall → sys_* → do_* → __trapret → sret → 用户程序

用户 exit → do_exit → 释放用户地址空间、标记 ZOMBIE
  → 唤醒父进程 → schedule
  → 父进程 do_wait → 删除进程关系、释放子进程栈和 PCB
```

与 Lab 4 不同，本实验的 init 保留为等待和收养子进程的内核线程，不允许通过 do_exit 退出。全部用户进程结束后，init 验证空闲物理页恢复，打印结果并通过 SBI 关机。

时钟中断会设置 need_resched；用户态 Trap 返回前检查该标志，因此能抢占持续执行的用户程序。内核执行期间不进行任意位置抢占。

## 3. 继承模块与 Sv39 页表

继承 Best-Fit 页分配、DTB 内存识别、schedule、proc_run 和 switch_to。课程接口名称 default_pmm_manager 保留，内部选择满足请求的最小空闲块。

启动期先使用大页映射完成地址转换，再建立独立的 4 KiB 内核页表并写入 satp。不能直接把临时 1 GiB 叶子项当成下一级页表指针。

get_pte 沿 Sv39 三级页表查询，缺失时按需分配中间页表。中间页表项只设置 V，不设置 U/A/D；内存不足时回滚本次新建的中间表。page_insert 更新映射与引用计数，同页重复映射时抵消额外引用；page_remove 删除映射并在引用归零时释放物理页。

课程原来的 `assert(boot_pgdir_va[0] & PTE_U)` 不符合 Sv39 非叶子项要求，沿用 Lab 4 修正，改为检查中间项 U/A/D 均未设置。保留其余映射、引用计数和空闲页守恒检查。

exit_range 在解除用户叶子映射后扫描中间表，只有整张表为空才释放；避免局部 VMA 范围结束时误删仍被其他 VMA 使用的页表。

## 4. 功能模块一：系统调用

### 核心实现

用户库约定 a0 存系统调用号，a1～a5 存参数。exception_handler 识别 CAUSE_USER_ECALL，将 epc 加 4，再调用 syscall。ecall 是 4 字节指令，不能按压缩指令长度加 2。

syscall 检查编号范围和分发表空洞，非法编号返回 -E_INVAL；合法编号交给 sys_*，最后把结果写回当前 Trap frame 的 a0。fork 的父进程获得子 PID，子进程由 copy_thread 将 a0 设为 0。

sys_exit/fork/wait/exec/yield/kill 分别转发进程管理接口；sys_getpid 返回当前 PID；sys_putc 输出一个字符；sys_pgdir 遍历当前 VMA，打印有效用户页映射及权限。

用户指针通过 user_mem_check 检查地址加法溢出、用户区间、VMA 读写权限和真实 PTE 的 V/U/读写位。对栈保护页的访问不会仅因落在栈 VMA 内就被接受。

### spec

- 输入：用户 Trap frame，包含请求号、参数和 ecall 地址。
- 输出：返回值写入 a0，epc 指向 ecall 后一条指令。
- 约束：非法编号不能访问分发表之外；用户异常终止故障进程，内核异常保留诊断；用户指针不得越过地址空间边界。
- 验收：课程 Syscall 注入检查、hello、badarg、pgdir 以及非法访存程序。

### prompt

“按照用户库 a0 编号、a1～a5 参数的 ABI 实现 syscall 和各 sys_*。在用户 ecall 分支推进 epc 四字节。非法请求返回 -E_INVAL。指针参数交由进程层验证，保留内核异常诊断，不把用户程序错误升级成内核崩溃。”

## 5. 用户态与内核态的栈切换

用户态执行时，sscratch 保存可用内核栈顶。SAVE_ALL 首先交换 sp 与 sscratch，从用户栈切到内核栈。内核态执行时 sscratch 为 0，交换后检测到零，就恢复原内核 sp；保存现场后把 sscratch 清零，以支持内核嵌套 Trap。

RESTORE_ALL 先恢复 sstatus、sepc，根据 SPP 判断返回目标。如果返回用户态，在仍能访问 Trap frame 时把内核栈顶放回 sscratch；然后恢复通用寄存器，最后恢复 sp 并执行 sret。返回内核态则保持 sscratch 为零。

不能直接使用 Lab 3 只支持内核态的恢复代码，否则下一次用户 ecall 会错误使用用户栈或破坏内核现场。

## 6. 功能模块二：第一个用户进程与 ELF 加载

### 核心实现

alloc_proc 清零 PCB，设置未初始化状态、无效 PID、默认内核页表，并初始化链表结点。额外的 exit_code、wait_state 和父子指针随清零初始化。

proc_init 把启动执行流登记为 idle，再创建 init。init_main 创建 user_main 并等待所有子进程。user_main 选择通过链接符号嵌入内核的 ELF，再调用 kernel_execve。

kernel_execve 在当前内核栈上准备 Trap frame，调用 do_execve 后通过 forkrets 进入真正的异常返回路径，完成首次进入用户态。仅调用加载函数而继续按普通 C 函数返回，不能启动用户程序。

load_icode 验证 ELF 头、程序头表边界、文件范围、filesz≤memsz、虚拟地址溢出和用户范围；为 PT_LOAD 段建立 VMA，并分配清零页。段文件内容复制到正确页内偏移，剩余 BSS 保持零。按 ELF flags 设置 R/W/X/U，写权限同时保证 R，满足 RISC-V 页表约束。

用户栈 VMA 位于 USTACKTOP 下方，最低一页留作保护页，其余页面清零。入口必须位于可执行 VMA。最后设置用户 sp、ELF entry、清除 SPP/SIE 并设置 SPIE，切换 satp、刷新 TLB 和指令缓存。

do_execve 先保存名称；若 ELF 来自旧用户空间，先复制到内核缓冲区，避免释放旧 mm 后仍引用旧页面。加载失败后按已建立的 VMA 清理页和页表。有效 exec 替换当前进程映像，保持 PID 不变。

### spec

- 输入：名称、ELF 起始地址和长度。
- 输出：独立用户 mm、代码/数据/栈映射，以及可由 sret 恢复的用户现场。
- 约束：检查所有长度与地址边界；失败释放中间资源；用户段具有 U 权限，内核映射不具有 U 权限；栈满足调用约定。
- 验收：hello 正常执行、testbss 验证零初始化、faultreadkernel 验证内核地址保护、结束后物理页恢复。

### prompt

“基于现有 ELF 结构和 Sv39 接口实现 load_icode/do_execve/kernel_execve。逐项校验 ELF 边界，清零 BSS 和栈，保留保护页，构造 SPP=0 的现场并真正进入 forkrets。每个失败出口都应清理已分配 mm、页表和页面，不能释放当前仍在使用的内核栈。”

## 7. 功能模块三：fork 与地址空间复制

### 核心实现

do_fork 分配 PCB 和内核栈，设置父进程，调用 copy_mm/copy_thread，然后在关闭本地中断的临界区内分配 PID、登记哈希与进程树、唤醒子进程。

copy_mm 对内核线程保持 mm=NULL；CLONE_VM 路径共享 mm 并增加引用计数；普通 fork 新建根页表，通过 dup_mmap 复制 VMA，通过 copy_range 为每个有效用户页分配新物理页并复制内容。失败时释放新 mm 的已建映射和页表。

copy_thread 复制父进程 Trap frame 到子内核栈，设置子 a0=0、用户 sp 保持传入值，context.ra=forkret。子进程首次调度后沿 Trap 返回路径，从父 ecall 后的位置继续。

### spec

- 输入：clone 标志、栈指针、父现场。
- 输出：父进程返回新 PID，子进程返回 0。
- 约束：普通 fork 的可写数据页必须独立；子进程可调度前资源全部就绪；失败不发布半初始化 PCB。
- 验收：forktest、多层 forktree、自定义 isolation 的父子数据隔离和重复创建回收。

### prompt

“实现 do_fork→copy_mm→dup_mmap→copy_range。普通 fork 深复制用户物理页，CLONE_VM 维护共享 mm 引用。保持 VMA 地址与权限，设置子返回值为零，登记父子/兄弟关系，所有内存不足路径回滚。不要用共享页冒充普通 fork。”

## 8. 功能模块四：退出、等待、终止与让出

### 核心实现

do_exit 禁止 idle/init 退出。先切换到 boot 页表，再减少 mm 引用；最后一个使用者负责释放用户页面、中间页表、根页表和 mm。随后保存退出码、标记僵尸、通知等待的父进程，把子进程转交 init，并调度出去。

do_wait 支持指定子 PID 或 PID=0 的任意子进程。先检查退出码存放地址；找到僵尸后复制退出码、删除哈希和父子链接、释放其内核栈与 PCB。若子进程未结束，则设置 PROC_SLEEPING/WT_CHILD 后调度；被唤醒后重新扫描。扫描与睡眠状态更新在同一关中断临界区完成，避免丢失唤醒。

do_kill 设置 PF_EXITING；若目标处于可中断等待，唤醒它。用户态 Trap 返回处检查退出标志并进入 do_exit，所以 kill 不是立即释放目标 PCB。do_yield 设置 need_resched，Trap 返回前进行调度。

### spec

- exit 不返回，用户 mm 在最后引用释放时清理；当前内核栈由父进程回收。
- wait 只能回收自己的子进程，一次退出只能成功回收一次；非法存储地址返回错误。
- kill 检查 PID 和保护进程，唤醒可中断等待；yield 请求重新调度。
- 验收：exit、spin、badarg、waitkill、孤儿收养和最终内存守恒。

### prompt

“把 exit/wait/kill/yield 实现为一致状态机。exit 先切回内核页表再清理用户 mm，僵尸保留 PCB/栈等待父回收。wait 原子检查并睡眠，醒后重试；kill 设置退出标志并唤醒可中断等待；保护 idle/init。保证孤儿由 init 接管和空闲页最终恢复。”

## 9. 实际遇到的问题与修复

| 问题 | 定位与修复 |
| --- | --- |
| 继承的 free_area 为 static，与 Lab 5 头文件 extern 冲突 | 对齐声明，保留课程导出的 free_area。 |
| fence.i 汇编报扩展缺失 | 构建参数显式指定 rv64gc_zicsr_zifencei。 |
| Windows CRLF 导致 grade.sh 语法错误 | 源代码及脚本统一 LF。 |
| forktest 正常结束，但空闲页断言失败 | SLOB 小对象释放仅合并块，完整空闲页仍保留在堆内。增加 slob_trim，拆出对齐完整页并归还 PMM；保留前后残块，关中断维护链表。没有放宽内存守恒断言。 |
| kmalloc 大块大小取整向下 | find_order 改为选择能够覆盖请求字节数的最小 2 的幂页数，避免 ELF 临时缓冲区越界。 |
| divzero 输出 0 而非预期 -1 | `1/zero` 属于 C 未定义行为，优化器未保证生成除法。改测试为显式 divw 指令，保留原输出预期。RISC-V 整数除零返回全 1，不会触发除零异常。 |
| 双 GDB 中 next 后 tf 不可见 | 优化代码把执行带入 syscall，局部变量作用域改变。先保存 GDB 便利变量 $saved_tf，再在 __trapret 停下比较返回现场。 |

testbss 编译时的越界警告来自课程故意进行的非法写测试，保留。divzero 原程序后续主动 panic 也保留；它是用户测试行为，不是内核 panic。

## 10. 测试与可复现证据

环境：WSL，riscv64-unknown-elf-gcc，系统 qemu-system-riscv64/OpenSBI；双 GDB 使用本机已有的带调试信息 QEMU 4.1.1 和其匹配固件。

```sh
make grade
python3 tools/check_users.py
make -j4 build-hello
python3 tools/debug_syscall.py
```

课程评分保留测试断言和预期标记，适配运行器为 `-kernel` 引导、等待 SBI 正常关机、45 秒超时；不再依赖旧版 readline 监控断点。测试在临时副本注入，主目录不加入评分 hook。除上文明确说明的 divzero 指令修正外，课程用户测试未更改。

13 项课程用户测试：badsegment、divzero、softint、faultread、faultreadkernel、hello、testbss、pgdir、yield、badarg、exit、spin、forktest。评分结果见 evidence/grade.log：**130/130**。

额外测试：

- isolation：父子初值相同，子写 99 后父值仍为 17；退出码 37；重复 wait 返回错误；64 次创建、退出、回收。
- waitkill：终止处于等待中的父进程，子进程重新收养，继续终止自旋子进程。
- forktree：多层创建、父先退出、孤儿收养，最终页数恢复。字符输出可能交错，因为一次 cprintf 会发起多次字符系统调用。

所有额外测试都要求 QEMU 正常退出、预期成功标记、内存守恒标记，并拒绝 kernel panic/user panic。日志保存在 evidence/。

### 双重 GDB 分支任务

tools/debug_syscall.py 让宿主 GDB 直接启动 QEMU，再由 gdb-multiarch 连接客户机 1235 端口，避免 ptrace 附加权限问题。工具路径对应当前本机，其他机器需要调整 QEMU 调试版路径。

实际捕获：用户 ecall 地址为 0x8000a2，cause=8，a0=30（SYS_putc），a1=72（字符 H）。在异常返回前 epc=0x8000a6，a0=0，说明调用已执行，返回地址推进了 4 字节。

宿主断点位于 riscv_cpu_do_interrupt 和 helper_sret：前者记录 priv=0 的用户 ecall，后者记录从 S 态恢复用户地址 sepc 的路径。对应 evidence/host-gdb.log 与 evidence/guest-gdb.log。SBI 关机后客户机 GDB 提示 Remote connection closed，宿主记录 inferior 正常退出。

用户 ELF 单独链接后作为二进制数据嵌入内核，因此仅加载 bin/kernel 不会自动得到用户程序符号；需要时可另用 `add-symbol-file obj/__user_hello.out`。本次客户机断点使用内核异常入口，并直接检查用户 ecall 指令。

## 11. 实验知识点与 OS 原理对应

| 实验机制 | OS 原理 | 联系及差异 |
| --- | --- | --- |
| U/S 态、ecall/sret | 特权分离与系统调用 | CPU 限制用户权限；软件维护 ABI、参数验证和现场。 |
| proc_struct/context/tf | PCB 与上下文 | PCB 管理资源和关系；context 保存函数切换所需寄存器；tf 记录完整异常现场。 |
| VMA 与 Sv39 页表 | 虚拟地址空间 | VMA 描述合法区间与权限，页表实现物理映射，两者必须一致。 |
| 普通 fork 深复制 | 进程隔离 | 虚拟地址相同但物理页不同；真实系统通常用 COW 延迟复制。 |
| ELF 加载/BSS/栈 | 程序变成进程 | 链接布局转换为运行时映射；本实验没有磁盘文件读取和动态链接。 |
| ZOMBIE、wait、孤儿收养 | 进程生命周期 | 执行终止与 PCB 回收分离，父进程获得退出结果。 |
| 定时器与 need_resched | 抢占式调度 | 在用户态返回边界抢占，调度策略为简单循环选择。 |
| 关中断临界区 | 原子性和同步 | 适用于本实验单核环境；不能替代多核锁与内存序。 |
| SLOB 与 PMM 页数核验 | 分层内存分配 | 对象已释放不代表物理页已归还；需区分缓存和实际占用。 |

## 12. 重要但未覆盖的 OS 内容

尚未实现文件系统加载、文件描述符继承、exec 的完整 argv/envp、动态链接、信号及权限凭据、多核调度、内核抢占、交换和按需分页、资源配额及完备的并发安全用户拷贝。

本实验为单核、预分配用户页面的教学系统。user_mem_check 的检查后直接 memcpy 依赖这些条件；不能据此宣称具备生产内核的异常恢复与多线程映射竞态防护。

## 13. 扩展练习讨论

### 用户程序何时进入内存

用户源代码在宿主机编译成 ELF，构建规则将 ELF 作为二进制对象链接进内核。QEMU 引导时，整个内核镜像及内嵌 ELF 已进入客户机物理内存；load_icode 再把段内容复制到用户页，并建立用户地址空间。

常见操作系统从文件系统按需读取程序，可能使用文件页缓存和缺页加载。本实验尚无文件系统，嵌入方式减少了磁盘、文件权限和缓存的依赖，因此更适合观察进程与 Trap 主线。

### 可选 COW Challenge 的范围

本次基础实现使用物理页深复制，**没有实现可选 COW Challenge**。不能把共享 mm 或普通页复制称为 COW。

若扩展 COW，应把原本可写页标记为只读且带独立 COW 标志，增加引用计数；写缺页时，引用数大于 1 则分配并复制，等于 1 可恢复写权限。原本只读文本页不能因写缺页而获得写权限。父子映射变化后需正确刷新 TLB，退出时按引用释放。

状态可表示为“独占可写 → fork 后共享只读 COW → 某一方写入后独占可写”；真正只读页保持只读。Dirty COW 类问题提示：内核代写用户页也必须遵守 COW，不能通过物理别名绕过只读权限；并发解除映射、页固定与写入需要同步。本次没有构造漏洞复现，不报告该 Challenge 已完成。
