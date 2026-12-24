#!/usr/bin/env python3
"""Every test of the mod that needs no game, built and run side by side (Windows; .github/workflows/tests.yml runs it on each push and pull request).

  python -I tools/run_tests.py            all of them (about half a minute); exit code 1 when one fails
  python -I tools/run_tests.py nat menu   those whose name has one of the words
  python -I tools/run_tests.py --list     the names

Checks    tools/pr_checks.py, and that the generated files belong to their sources (--check of the generators)
Programs  the tools/*_test.c of the renderer (src/dx) with tools/test_stubs.c in place of the game: a real Direct3D 11 / 12 device, pixels read back. On a machine without a graphics
          card Windows' software device is used
Scripts   tools/test_*.sh and tools/updcore_test.sh, which build and run their own

NOT here: the game itself (tools/run_test.ps1 and the qa scripts), whether the patches fit the game's scripts (tools/check_patches.py), tools/test_linux_install.sh and
tools/wine_test.sh (.github/workflows/linux.yml).
"""
import concurrent.futures
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'build', 'unit')
LLVM = os.environ.get('LLVM_MINGW') or os.path.join(ROOT, '..', 'tools', 'llvm-mingw', 'llvm-mingw-20261006-ucrt-x86_64')
LIMIT = 300  # seconds for one step of a test

PY = [sys.executable, '-I']
LIBS = '-ld3d11 -ld3d12 -ldxgi -ld3dcompiler_47 -ldxguid -luuid -lgdi32 -luser32 -lole32 -lshell32'.split()
D11 = 'tools/test_stubs.c src/dx/nat11.c src/dx/natdraw11.c src/dx/natgfx.c src/dx/state11.c src/dx/sm3.c'
D12 = ('-DNAT_BACKEND_12 -Ithird_party/fidelityfx/api/include -Ithird_party/fidelityfx/upscalers/include tools/test_stubs.c src/dx/nat12.c src/dx/nat12q.c src/dx/natdraw12.c '
       'src/dx/natfsr3.c src/dx/natgfx.c src/dx/state11.c src/dx/sm3.c')

# name: the test program's source and what it is linked with
PROGRAMS = {
    'state11': ('state11_test.c', 'src/dx/state11.c'),
    'natgfx': ('natgfx_test.c', 'src/dx/natgfx.c src/dx/state11.c'),
    'natstart': ('natstart_test.c', 'src/dx/natstart.c'),
    'fontgrid': ('test_fontgrid.c', ''),
    'dx11-device': ('nat11_test.c', D11),
    'dx11-draw': ('natdraw_test.c', D11),
    'dx11-draw-generic': ('natdraw_generic_test.c', D11),
    'dx11-drawfn': ('natdrawfn_test.c', 'src/dx/natdrawfn.c ' + D11),
    'dx11-frame': ('natframe_test.c', 'src/dx/natframe.c ' + D11),
    'dx11-images': ('natres_test.c', 'src/dx/natres.c ' + D11),
    'dx11-shaders': ('natres2_test.c', 'src/dx/natres2.c src/dx/natres.c ' + D11),
    'dx11-lighting': ('natres3_test.c', 'src/dx/natres3.c src/dx/natres.c ' + D11),
    'dx12-draw-generic': ('natdraw_generic_test.c', D12),
    'dx11-ssao': ('natssao_test.c', D11),
    'dx12-ssao': ('natssao_test.c', D12),
}
# name: the command, from the repository's root
COMMANDS = {
    'static-checks': PY + ['tools/pr_checks.py'],
    'generated-menus': PY + ['tools/gen_menus.py', '--check'],
    'generated-settings': PY + ['tools/gen_settings_template.py', '--check'],
    'generated-reference': PY + ['tools/gen_settings_reference.py', '--check'],
    'ctexts': ['sh', 'tools/test_ctexts_fmt.sh'],
    'settings-merge': ['sh', 'tools/test_inimerge.sh'],
    'menu-reader': ['sh', 'tools/test_menutable.sh'],
    'packet-guard': ['sh', 'tools/test_netguard.sh'],
    'updater': ['sh', 'tools/updcore_test.sh'],
}


def step(cmd, cwd, env):
    try:
        p = subprocess.run(cmd, cwd=cwd, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=LIMIT)
    except subprocess.TimeoutExpired as e:
        return 'not done after %d s' % LIMIT, (e.stdout or b'').decode('utf-8', 'replace')
    except OSError as e:
        return 'could not be started: %s' % e, ''
    text = p.stdout.decode('utf-8', 'replace').replace('\r', '')
    return (None if p.returncode == 0 else 'exit code %d' % p.returncode if 0 <= p.returncode < 256 else 'crashed (0x%08x)' % (p.returncode & 0xffffffff)), text


def run(name, env):
    """(what went wrong or None, the output, seconds)"""
    start = time.time()
    if name in COMMANDS:
        cmd = COMMANDS[name]
        why, text = step([shutil.which(cmd[0]) or cmd[0]] + cmd[1:], ROOT, env)
        return why, text, time.time() - start
    source, rest = PROGRAMS[name]
    folder = os.path.join(OUT, name)  # (its own: the renderer keeps a shader cache next to the program)
    shutil.rmtree(folder, ignore_errors=True)
    os.makedirs(folder)
    exe = os.path.join(folder, name + '.exe')
    cc = os.path.join(LLVM, 'bin', 'x86_64-w64-mingw32-clang')
    why, text = step([shutil.which(cc) or cc, '-O2', '-g', '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Isrc', '-o', exe, 'tools/' + source] + rest.split() + LIBS, ROOT, env)
    if why:
        return 'not built: ' + why, text, time.time() - start
    why, out = step([exe], folder, env)
    return why, out, time.time() - start


def main():
    names = list(COMMANDS) + list(PROGRAMS)
    words = [a for a in sys.argv[1:] if not a.startswith('-')]
    if words:
        names = [n for n in names if any(w in n for w in words)]
    if '--list' in sys.argv:
        print('\n'.join(names))
        return 0
    if not names:
        print('no test has a name with: ' + ' '.join(words))
        return 1
    env = dict(os.environ, LLVM_MINGW=LLVM.replace('\\', '/'), MW2COOP_NAT_WARP='1')  # (the software device where there is no other)
    failed = []
    start = time.time()
    with concurrent.futures.ThreadPoolExecutor(max(2, os.cpu_count() or 2)) as pool:
        jobs = {pool.submit(run, n, env): n for n in names}
        for job in concurrent.futures.as_completed(jobs):
            name = jobs[job]
            why, text, seconds = job.result()
            print('%-4s %-20s %5.1f s%s' % ('FAIL' if why else 'ok', name, seconds, '  ' + why if why else ''), flush=True)
            if why:
                failed.append(name)
                print('\n'.join('     | ' + line for line in text.rstrip().split('\n')[-60:]), flush=True)
                if os.environ.get('GITHUB_ACTIONS'):
                    print('::error::test %s: %s' % (name, why), flush=True)
    print('%d of %d passed in %.0f s%s' % (len(names) - len(failed), len(names), time.time() - start, ': FAILED ' + ' '.join(sorted(failed)) if failed else ''))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
