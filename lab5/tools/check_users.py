"""Additional user tests, run from lab5 with python3 tools/check_users.py."""
import pathlib
import subprocess

root = pathlib.Path(__file__).resolve().parents[1]
ev = root / 'evidence'
ev.mkdir(exist_ok=True)
for name, marker in [('isolation', 'isolation/status/repeated reap pass.'),
                     ('waitkill', 'kill child1 ok.'),
                     ('forktree', 'I am')]:
    with (ev / ('build-' + name + '.log')).open('wb') as out:
        subprocess.run(['make', '-j4', 'build-' + name], cwd=root, stdout=out,
                       stderr=subprocess.STDOUT, check=True)
    result = subprocess.run(['qemu-system-riscv64', '-machine', 'virt', '-nographic',
        '-bios', 'default', '-kernel', 'bin/ucore.img'], cwd=root,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30, check=True)
    (ev / (name + '.log')).write_bytes(result.stdout)
    output = result.stdout.decode(errors='replace')
    assert marker in output and 'init check memory pass.' in output, name
    assert 'kernel panic' not in output and 'user panic' not in output, name
    print(name + ': PASS')
