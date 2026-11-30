"""Build kernel-only fault injection in a temporary copy; never ship hooks."""
import pathlib
import shutil
import subprocess
import tempfile

root=pathlib.Path(__file__).resolve().parents[1]
evidence=root/'evidence'
with tempfile.TemporaryDirectory(prefix='lab5-cow-') as temp:
    work=pathlib.Path(temp)/'lab5'
    shutil.copytree(root,work,ignore=shutil.ignore_patterns('bin','obj','.git','evidence'))
    (work/'kern/test').mkdir(exist_ok=True)
    shutil.copy(root/'tools/test_cow.c',work/'kern/test/test_cow.c')
    # The course's injection utility knows how to add kern/test to this Makefile.
    subprocess.run(['python3','tools/inject.py',str(work)],cwd=work,check=True)
    proc=work/'kern/process/proc.c'
    text=proc.read_text()
    signature='static int init_main(void *arg) {'
    assert signature in text
    text=text.replace(signature,signature+'\n    extern void test_cow(void); test_cow();',1)
    proc.write_text(text)
    with (evidence/'cow-build.log').open('wb') as out:
        subprocess.run(['make','-j4','build-cowtest'],cwd=work,stdout=out,stderr=subprocess.STDOUT,check=True)
    result=subprocess.run(['qemu-system-riscv64','-machine','virt','-nographic','-bios','default',
        '-kernel','bin/ucore.img'],cwd=work,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=45,check=True)
    (evidence/'cow.log').write_bytes(result.stdout)
    output=result.stdout.decode(errors='replace')
    for marker in ['shared PFN','REPRODUCED','stale pinned alias','checked kernel write','last owner','true readonly',
                   'OOM leaves','all references','nested fork isolation pass.',
                   'cross-page kernel copyout pass.','readonly text protection pass.',
                   'init check memory pass.']:
        assert marker in output,marker
    assert 'kernel panic' not in output and 'user panic' not in output
    print('COW, OOM and Dirty COW model checks: PASS')
