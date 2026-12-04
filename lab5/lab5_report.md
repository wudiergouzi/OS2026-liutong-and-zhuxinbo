# Lab 5：用户进程与系统调用实验报告

小组成员：刘通（2411526）、朱信博（2411339）。实验日期：2026-12-01。

本报告依据课程提供的 Lab 5 初始代码和实验指导编写。我们使用 AI 辅助补全代码，再通过编译、课程测试和 GDB 调试检查结果。文中的 spec 和 prompt 整理了实现时采用的约束与提问思路，并非历史对话的逐字记录。2026 年 12 月 4 日又按演示视频在本机复现了一次系统调用及返回过程，截图见第 10 节。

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

用户指针通过 user_mem_check 检查地址加法溢出、用户区间、VMA 读写权限和真实 PTE 的 V/U/读写或 COW 位。逻辑可写检查不直接修改 PTE；copy_to_user 在实际写入前分离 COW 页。对栈保护页的访问不会仅因落在栈 VMA 内就被接受。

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

copy_mm 对内核线程保持 mm=NULL；CLONE_VM 路径共享 mm 并增加引用计数；普通 fork 新建根页表，通过 dup_mmap 复制 VMA，通过 copy_range 共享用户物理页。原本可写的页清除父子 PTE_W 并设置 PTE_COW，真正只读页不设置 COW。写缺页时再复制。失败时释放新 mm 的已建映射和页表；父页可能保留引用数为 1 的 COW 标记，后续写入可无分配恢复写权限。

copy_thread 复制父进程 Trap frame 到子内核栈，设置子 a0=0、用户 sp 保持传入值，context.ra=forkret。子进程首次调度后沿 Trap 返回路径，从父 ecall 后的位置继续。

### spec

- 输入：clone 标志、栈指针、父现场。
- 输出：父进程返回新 PID，子进程返回 0。
- 约束：普通 fork 的写入结果必须隔离，首次写入前允许共享只读 COW 页；子进程可调度前资源全部就绪；失败不发布半初始化 PCB。
- 验收：forktest、多层 forktree、自定义 isolation 的父子数据隔离和重复创建回收。

### prompt

“实现 do_fork→copy_mm→dup_mmap→copy_range。普通 fork 使用带软件标志的 COW 共享页，写缺页后按引用数分离；CLONE_VM 共享 mm。保持 VMA 的原始权限，真正只读页不得变为可写，设置子返回值为零，登记父子/兄弟关系，所有内存不足路径保持有效状态。”

## 8. 功能模块四：退出、等待、终止与让出

### 核心实现

do_exit 禁止 idle/init 退出。先切换到 boot 页表，再减少 mm 引用；最后一个使用者负责释放用户页面、中间页表、根页表和 mm。随后保存退出码、标记僵尸、通知等待的父进程，把子进程转交 init，并调度出去。

do_wait 支持指定子 PID 或 PID=0 的任意子进程。先检查退出码存放地址；找到僵尸后通过支持 COW 的 copy_to_user 复制退出码、删除哈希和父子链接、释放其内核栈与 PCB。若子进程未结束，则设置 PROC_SLEEPING/WT_CHILD 后调度；被唤醒后重新扫描。扫描与睡眠状态更新在同一关中断临界区完成，避免丢失唤醒。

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
| 双 GDB 中 `next` 后无法读取 `tf` | 编译优化和函数调用改变了当前 GDB 栈帧。调试时先记下 Trap frame 地址，停在 `__trapret` 后通过该地址查看 `epc` 和 `a0`。 |

testbss 编译时的越界警告来自课程故意进行的非法写测试，保留。divzero 原程序后续主动 panic 也保留；它是用户测试行为，不是内核 panic。

## 10. 测试与复现记录

这里分开记录课程测试和双 GDB 调试。前一组结果来自仓库已有日志；后一组是 2026 年 12 月 4 日参照演示视频，在这台电脑的 WSL 中重新操作并截取的终端画面。两组证据使用的 QEMU 版本不同，不能混作同一次运行。

### 课程测试与额外测试

此前在 WSL 的 RISC-V 工具链和 QEMU/OpenSBI 环境中执行了：

```sh
make grade
python3 tools/check_users.py
python3 tools/check_cow.py
```

课程评分保留原有断言和预期标记，运行器改用 `-kernel` 引导并等待 SBI 正常关机，超时设为 45 秒。注入测试在临时副本中运行，仓库代码不加入评分 hook。除第 9 节说明的 divzero 测试修正外，课程用户测试未改动。

`evidence/grade.log` 记录了 13 项课程用户测试（badsegment、divzero、softint、faultread、faultreadkernel、hello、testbss、pgdir、yield、badarg、exit、spin、forktest），总分 **130/130**。额外的 isolation 检查父子写时复制与重复 wait；waitkill 检查等待进程被终止后的唤醒和孤儿收养；forktree 检查多层 fork、收养及物理页回收。相关日志均在 `evidence/`。这些是已有测试记录，本次截图复现没有重新运行整套评分。

### 按视频顺序复现系统调用与返回

本次使用 WSL 中的 QEMU 10.2.1、GDB 17.1 和 gdb-multiarch 17.1。QEMU 可执行文件已去掉源码调试信息，所以宿主 GDB 可以在 `riscv_cpu_do_interrupt` 和 `helper_sret` 的函数符号停下，但调用栈中会出现 `??`，不能据此声称本次单步看到了 QEMU 的 C 源码行。仓库已有的 `host-gdb.log`、`guest-gdb.log` 和 `tools/debug_syscall.py` 对应此前带调试信息的 QEMU 4.1.1；脚本里的 QEMU 绝对路径在当前 WSL 不存在，因此这次采用手动双 GDB 调试。

先在 Lab 5 目录执行 `make -j4 build-hello`。终端 A 用宿主 GDB 启动 QEMU，`-S` 让模拟器等待客户机 GDB：

```sh
gdb -q --args /usr/bin/qemu-system-riscv64 \
  -machine virt -nographic -bios default \
  -kernel bin/ucore.img -S -gdb tcp::1235
# 进入宿主 GDB 后执行：run
```

终端 B 进入同一 Lab 5 目录后启动客户机 GDB：

```sh
gdb-multiarch -q bin/kernel
# 以下命令在客户机 GDB 中逐条执行
set confirm off
set architecture riscv:rv64
target remote localhost:1235
add-symbol-file obj/__user_hello.out
break user/libs/syscall.c:19
continue
```

用户程序 ELF 被嵌入内核镜像，但用户符号不包含在 `bin/kernel` 的符号表里，所以需要 `add-symbol-file`。在 `syscall` 停下后，用 `disassemble syscall` 找到 `ecall` 的地址，设置 `tbreak *<ecall 地址>` 并继续。本次构建的地址是 `0x8000a2`；地址会随编译变化，复现时应以反汇编结果为准。停在该指令时，`a0=30`（`SYS_putc`），`a1=72`（字符 H）。

![客户机停在用户态 ecall，查看 pc、a0 和 a1](evidence/debug-live-01-ecall.png)

客户机停在 `ecall` 时，从第三个 WSL 终端用 `pgrep -af '^/usr/bin/qemu-system-riscv64'` 找到正在运行的 QEMU PID，再执行 `kill -STOP <QEMU_PID>`，使宿主 GDB 返回提示符；在宿主 GDB 执行 `tbreak riscv_cpu_do_interrupt`、`signal 0`。其中 `signal 0` 表示继续 QEMU 而不把 SIGSTOP 交给它。再在客户机 GDB 设置 `tbreak __alltraps` 并 `continue`。宿主先命中 QEMU 异常处理函数；执行 `bt 5` 记录调用栈后继续，客户机便停在 `__alltraps`。

![宿主 GDB 命中 QEMU 的 riscv_cpu_do_interrupt](evidence/debug-live-02-host-exception.png)

客户机接着在 `exception_handler` 设置临时断点，查看 `tf->cause`、`tf->epc`、`tf->gpr.a0`、`tf->gpr.a1`。实际值依次为 8、`0x8000a2`、30、72：这是用户态 ecall，内核收到的编号和参数与调用前一致。

![客户机异常处理函数读取 Trap frame](evidence/debug-live-03-trapframe.png)

在 `__trapret` 停下时，读取本次 Trap frame，得到 `epc=0x8000a6`、`a0=0`。这说明 `ecall` 的返回地址向前移动了 4 字节，`SYS_putc` 返回成功。

![__trapret 中的返回地址和返回值](evidence/debug-live-04-dispatch.png)

随后在反汇编得到的 `sret` 地址设断点；本次为 `0xffffffffc0200d9e`。客户机停在 `sret` 后，按前述方法让宿主 GDB 暂停 QEMU，在宿主设置 `tbreak helper_sret` 并 `signal 0`。客户机再对 `0x8000a6` 设临时断点并继续，宿主确实命中 `helper_sret`。

![客户机停在 sret，同时宿主命中 helper_sret](evidence/debug-live-05-sret.png)

宿主继续后，客户机停在用户态 `0x8000a6`，`a0=0`，而 `a1` 仍为 72。这里同时验证了返回目标地址和系统调用返回值，单看 `__trapret` 尚不能证明处理器已经回到用户程序。

![客户机返回用户程序，核对 pc 和 a0](evidence/debug-live-06-user-return.png)

删除持续生效的用户库断点并继续，程序打印 `hello pass.`、`init check memory pass.`，宿主 GDB 显示 QEMU 正常退出。以下截图与前面的截图一样，均为本机 Windows Terminal 的实际屏幕画面。

![hello 运行完成，QEMU 正常退出](evidence/debug-live-07-finish.png)

## 11. 实验知识点与 OS 原理对应

| 实验机制 | OS 原理 | 联系及差异 |
| --- | --- | --- |
| U/S 态、ecall/sret | 特权分离与系统调用 | CPU 限制用户权限；软件维护 ABI、参数验证和现场。 |
| proc_struct/context/tf | PCB 与上下文 | PCB 管理资源和关系；context 保存函数切换所需寄存器；tf 记录完整异常现场。 |
| VMA 与 Sv39 页表 | 虚拟地址空间 | VMA 描述合法区间与权限，页表实现物理映射，两者必须一致。 |
| fork 与 COW | 进程隔离及延迟复制 | fork 先共享只读页，首次写入才分配副本；隔离语义不要求从创建时就物理独立。 |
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

### COW Challenge：实现与接口

新增 kern/mm/cow.c，在 Sv39 软件保留位中定义 PTE_COW=0x100。fork 复制 VMA 和页表，增加共享物理页引用；原本带 W 的页在父子两边清除 W 并设置 COW。已经是 COW 的页在嵌套 fork 时继续共享。真正只读页面共享但不带 COW。

copy_range 先获取子页表项，再安装共享页，最后降级父映射并刷新 TLB。若中途内存不足，子地址空间通过既有清理路径释放。已经降级的父页保持合法；当引用归一时，下一次写入无需复制。

用户写触发 CAUSE_STORE_PAGE_FAULT 后，cow_resolve 检查 VMA 原本允许写、PTE 有 V/U/COW：

1. 引用数大于 1：分配页、复制 4 KiB 内容、安装带 W 且无 COW 的私有映射，减少旧页引用并刷新 TLB。
2. 引用数为 1：清除 COW、恢复 W、刷新 TLB，不分配新页。
3. 分配失败：返回 -E_NO_MEM，原 PTE、引用数和内容保持不变。
4. 真正只读、非法或缺失映射：返回错误，不增加写权限。

成功处理后不修改 epc，让 CPU 重试原存储指令。共享只读文本页发生写入时终止故障进程。

### COW 状态转换

```mermaid
stateDiagram-v2
    state "独占可写：W=1，COW=0" as Writable
    state "共享COW：W=0，COW=1，ref>1" as Shared
    state "独占COW：W=0，COW=1，ref=1" as Last
    state "真正只读：W=0，COW=0" as Readonly
    state "解除映射" as Unmapped
    Writable --> Shared: fork，增加引用并撤销W
    Shared --> Shared: 嵌套fork或分配失败
    Shared --> Writable: 本进程写入，复制并重映射
    Shared --> Last: 其他映射退出或写入分离
    Last --> Writable: 写入时原地恢复W
    Last --> Shared: 再次fork
    Readonly --> Readonly: fork共享，写入被拒绝
    Writable --> Unmapped: exit/exec
    Shared --> Unmapped: exit/exec，减少引用
    Last --> Unmapped: exit/exec，最后引用释放
    Readonly --> Unmapped: exit/exec，按引用释放
```

图中表示单个映射的状态；一个进程从 Shared 变为 Writable 时，其他映射仍引用原页，可能成为 Last。临时的测试 pin 也计入引用；只有最后一个引用消失才能归还物理页。

### 内核写入与 Dirty COW 类问题

[Dirty COW 项目说明](https://dirtycow.ninja/) 将 CVE-2016-5195 描述为私有只读映射的 COW 处理竞态。本实验没有文件页缓存、madvise 和 Linux 的 get_user_pages，无法声称完整复刻该 CVE。这里实现的是可重复的机制模型：内核若持有共享页的物理别名，并在映射已变化后继续向旧页写入，就可能绕过应有的 COW 隔离。

测试位于 tools/test_cow.c，仅由 tools/check_cow.py 注入临时副本，无用户可调用的漏洞接口：

- 创建两个独立 mm，令同一虚拟地址共享 PFN，验证 ref=2、W=0、COW=1。
- 故意直接写共享页内核别名，证明另一映射也读到 99，输出 REPRODUCED。
- 固定旧页引用，先让目标 mm 分离 COW，再用此前保存的旧别名写入。另一映射被修改，但目标的新私有页未变，复现“引用仍有效，但不再是应写目标”的确定性交错。
- 恢复测试初值，使用修复后的 copy_to_user 写入目标 mm，验证另一映射维持 17、目标为 23。
- 对 VM_READ 页面尝试 copy_to_user 和 cow_resolve，均被拒绝，内容不变。

修复策略是让内核写入口重新检查当前 VMA/PTE，先分离所有需要写入的 COW 页，再针对当前 PTE 执行逐页拷贝。检查、解析 COW、重新取 PTE 和写入在同一关中断临界区完成；没有缓存一个未经重新验证的旧物理页指针。do_wait 的退出码输出也统一使用此接口，避免仅修复用户写缺页、遗漏内核代写。

这在单核、内核不抢占的实验模型下关闭了测试中的交错窗口。它不声称能阻止任意内核代码主动写物理别名；生产多核系统需要页表锁、页固定生命周期和映射失效协议。

### COW 测试结果

运行 `python3 tools/check_cow.py`，会在临时副本内注入内核测试，再启动 cowtest 用户程序，拒绝 kernel/user panic 并检查全部标记。完整记录为 evidence/cow.log、cow-build.log、cow-check.log。

| 检查 | 结果 |
| --- | --- |
| 父子 PFN 相同、引用与 COW 权限正确 | PASS |
| 不安全物理别名写入造成跨映射修改 | REPRODUCED |
| 固定旧页后映射分离，再写旧别名 | REPRODUCED |
| 受检查的内核写入保持隔离 | PASS |
| 耗尽所有空闲页时解析和 copyout 不破坏原页 | PASS |
| 最后引用原地恢复 W，空闲页数不变 | PASS |
| 真正只读页不可提权为可写 | PASS |
| 所有页引用、用户页表及 mm 回收后页数恢复 | PASS |
| 用户写入、嵌套 fork 隔离 | PASS |
| wait 退出码跨两个 COW 页写入，其他子进程不受影响 | PASS |
| 用户写只读代码页被终止，父进程可继续执行 | PASS |

新增 COW spec：保持 fork 的父子隔离语义；共享阶段不复制物理页；只处理具备原始写权限的 COW 页；OOM 原映射不变；内核写入与用户写入使用同样隔离规则；退出释放与引用数一致。

新增 COW prompt：“使用 Sv39 RSW 位区分 COW 和真正只读页，实现 fork 共享、用户写缺页分离、ref=1 原地恢复和 TLB 刷新；审计所有内核用户拷贝路径，加入跨页 copyout、嵌套 fork、耗尽物理页及旧物理别名故障注入测试。保持单核关中断事务，不把内存分配失败或只读文本错误处理为可写。”

## 14. 双重 GDB：QEMU 源码与 TCG

仓库此前使用带调试信息的 QEMU 4.1.1 做过源码级调试，记录在 `evidence/host-gdb.log` 和 `evidence/guest-gdb.log`。结合该版源码，可以把客户机的一次 `ecall` 分成“翻译指令”和“执行指令”两段来理解。

在 `target/riscv/insn_trans/trans_privileged.inc.c` 中，`trans_ecall` 生成触发异常的 TCG 操作并结束当前翻译块；`trans_sret` 生成 `gen_helper_sret`，随后更新模拟 CPU 的 PC。这些 `trans_*` 函数只在翻译时运行。已经翻译过的代码再次执行时，不一定再次进入它们。

执行到 `ecall` 时，QEMU 进入 `target/riscv/cpu_helper.c` 的 `riscv_cpu_do_interrupt`。它根据当前权限和异常原因号处理委派：如果异常交给 S 态，就保存 `sepc`、`scause` 以及返回所需的状态，更新中断使能位，并跳到 `stvec`。这一步对应客户机 GDB 随后看到的 `__alltraps`。

返回时，`target/riscv/op_helper.c` 的 `helper_sret` 根据 `SPP` 确定返回权限，按 `SPIE` 恢复中断状态，取出 `sepc` 作为目标地址。客户机的 `__trapret` 负责恢复软件保存的寄存器，QEMU 的 `helper_sret` 则模拟处理器执行 `sret`。本次在 QEMU 10.2.1 的函数符号处停下，并在客户机的下一条用户指令再次停下，验证了这两层之间的衔接。

TCG 先把 RISC-V 指令翻译为中间操作，再生成宿主机可执行代码；翻译块可以缓存。因此，宿主 GDB 停在 `trans_*` 看到的是翻译时刻，停在异常处理函数或 helper 看到的是执行时刻。不能因为某次运行没有重新进入 `trans_ecall`，就断定客户机没有执行 `ecall`。

Lab 2 双重 GDB 地址翻译实验同样处于这个体系：已翻译代码发起访存，软件 TLB 命中时走快路径，未命中才进入 riscv_cpu_tlb_fill/get_physical_address。TB 缓存的是代码翻译，TLB 缓存的是地址映射，二者用途不同；修改页表后 sfence.vma 主要维护地址翻译的一致性。

此前的 `tools/debug_syscall.py` 批处理脚本记录了客户机 `ecall` 前、`__alltraps`、系统调用处理后、`sret` 前与返回用户态的状态，也记录了宿主 `trans_ecall`、`trans_sret` 和执行期 helper 的断点。脚本通过反汇编查找指令地址，以免把某次编译的地址写死。本次手动复现的截图见第 10 节；因为当前 QEMU 已去掉源码调试信息，截图只证明函数级断点与客户机执行路径，不证明源码级单步。

调试中发现 QEMU 4.1.1 的远程 GDB 不能读取新版 gdb-multiarch 请求的 sstatus 寄存器，返回错误 14；改为从内核 Trap frame 与宿主 env->mstatus 观察 CSR 状态。另一个现象是对 ecall 执行 si 会直接停在用户返回地址，跳过预期的异常入口；对 sret 单步也未获得预期停点。最终在异常入口和用户返回地址设置临时断点，配合宿主 helper 断点观察边界，避免依赖旧版单步实现。

AI 协助排查过程：先根据报错判断是远程寄存器协议兼容问题，使用通用寄存器与软件保存现场替代；再根据 pc 已从 ecall 前移到返回地址、而宿主确实进入异常处理的证据，判断不能把一次 si 等同于只观察到一条客户机指令的全部中间状态；最后用跨边界临时断点验证。以上是实际交互思路的整理。

## 15. 实验要求核对

| 手册要求 | 实现或证据 |
| --- | --- |
| 继承 Lab 2/3/4 并扩展用户态 Trap 恢复 | PMM、调度、switch_to、SAVE_ALL/RESTORE_ALL |
| 模块一：系统调用 | syscall.c、trap.c；课程注入测试 |
| 模块二：首个用户进程、exec、ELF 加载、wait | proc.c；hello/testbss/badarg |
| 模块三：fork、copy_mm、dup_mmap、copy_range | proc.c/vmm.c/pmm.c；forktest/isolation/cowtest |
| 模块四：exit/yield/kill | proc.c；exit/yield/spin/waitkill |
| Challenge 1：COW 代码、测试、状态转换、Dirty COW 类问题 | cow.c、test_cow.c、cowtest.c；本报告第 13 节 |
| Challenge 2：预加载时机与常见 OS 区别 | 本报告第 13 节前半部分 |
| GDB 分支：执行流程、源码、TCG、有趣细节、AI 排查 | debug_syscall.py、双 GDB 日志、本机复现截图；第 10、14 节 |
| Markdown 报告七项要求与分工 | 第 1～12 节及 COW 补充说明 |
