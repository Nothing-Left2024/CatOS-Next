#!/usr/bin/env python3
"""run_tests.py - CatOS smoke suite (Phase 0 test底座).

Boots the REAL catos.iso via El Torito (not -kernel) and runs five
independent scenarios.  Each scenario starts a fresh QEMU, so a fault in
one cannot contaminate the next.

Scenarios:
    boot   - ISO boots to shell prompt, COM1 clean
    shell  - echo / exitcode / crash isolation (user fault kills only CE)
    fat    - write / read / copy / move / remove on the FAT32 volume
    net    - NIC probe + IP configuration
    gui    - CDE launches into graphics mode and returns to text shell
    elf    - static i386 ELF32 via the Linux ABI int 0x80
    sata   - AHCI/SATA disk: detect, format, 8 KiB write, reboot persistence
    longmode - CPUID.LM + 32->64->32 round-trip + 64-bit ring-3 syscall
               + static ELF64 loader (needs qemu-system-x86_64)

Usage:
    python build/run_tests.py                # all scenarios
    python build/run_tests.py boot shell     # selected
    python build/run_tests.py --list
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

os.environ['QRUN_ISO'] = '1'  # force the El Torito path, like a real machine

import qrun                                        # noqa: E402
from testlib import Results, fail_fast              # noqa: E402

ALL = ('boot', 'shell', 'fat', 'net', 'gui', 'elf', 'sata', 'longmode')
QEMU64 = r'F:\Tools\qemu\qemu-system-x86_64.exe'


# ---------------------------------------------------------------- helpers
def serial_text():
    try:
        with open(qrun.SERIAL, 'r', errors='replace') as fh:
            return fh.read()
    except OSError:
        return ''


def faults(log):
    return [ln for ln in log.splitlines()
            if '[exc]' in ln or '[kill]' in ln or 'triple fault' in ln.lower()]


def is_prompt(screen):
    """The prompt is '<volume>:<cwd>$ ' - the volume name is configurable,
    so match on the '$ ' terminator rather than a literal 'catos:'."""
    s = screen or ''
    return '$ ' in s or s.rstrip().endswith('$')


def dir_entries(screen):
    """Parse file names from the LAST `Directory of ...` listing only.
    Matching raw screen text is wrong: the typed command line itself
    (`rm /p0dir/a.txt`) and older scrolled-off rows still contain the name.
    """
    lines = (screen or '').splitlines()
    start = -1
    for i, line in enumerate(lines):
        if line.startswith('Directory of'):
            start = i
    if start < 0:
        return []
    entries = []
    for line in lines[start + 1:]:
        s = line.strip()
        if s.startswith('- '):
            parts = s[2:].split()
            if parts:
                entries.append(parts[0])
    return entries


def cmd(q, line, wait=1.0):
    q.type_cmd(line)
    time.sleep(wait)
    return q.read_screen()


def fresh_boot(timeout=75):
    qrun.stop()
    try:
        with open(qrun.SERIAL, 'wb'):   # truncate in place (avoids delete guard)
            pass
    except OSError:
        pass
    qrun.start()
    return qrun.wait_prompt(timeout)


# ---------------------------------------------------------------- scenarios
def s_boot(q, r):
    ok = fresh_boot()
    r.check('iso boots to shell prompt', ok)
    if not ok:
        return
    scr = q.read_screen()
    r.check('shell prompt on VGA', is_prompt(scr), scr[:120])
    r.check('COM1 clean at boot', not faults(serial_text()),
            str(faults(serial_text())[:3]))
    scr = cmd(q, 'uname', 1.2)
    r.check('uname responds', 'i386' in scr.lower() or 'catos' in scr.lower(),
            scr[:160])


def s_shell(q, r):
    if not fresh_boot():
        r.check('shell scenario boot', False)
        return
    scr = cmd(q, 'echo phase0echo', 1.0)
    r.contains(scr, 'phase0echo', 'echo prints its argument')
    scr = cmd(q, 'exitcode 42', 1.6)
    r.contains(scr, '[exit code: 42]', 'CE exit code propagated')
    scr = cmd(q, 'run /bin/crashtest.ce', 2.5)
    r.check('user fault isolated on COM1', '[kill]' in serial_text(),
            'expected [kill] from crashtest')
    r.check('shell survives user fault', is_prompt(scr), scr[:120])
    # T4: socketcall(102) subcall 20 gateway is wired through ce_syscall
    scr = cmd(q, 'run /bin/syscall_probe.ce', 3.0)
    r.contains(scr, 'socketcall20=22-', 'HTTPS gateway wired (not -ENOSYS)')
    r.contains(scr, 'unknown=38-', 'unknown syscall still -ENOSYS')


def s_fat(q, r):
    if not fresh_boot():
        r.check('fat scenario boot', False)
        return
    # The text shell has no `>` redirection (that lives in the GUI terminal
    # via sh.ce).  Exercise the FAT directory lifecycle with touch/cp/mv/rm
    # and verify with `ls`, then use bigwrite.ce for real data round-trip.
    cmd(q, 'mkdir /p0dir', 1.0)
    cmd(q, 'touch /p0dir/a.txt', 1.2)
    scr = cmd(q, 'ls /p0dir', 1.2)
    r.contains(scr, 'a.txt', 'touch creates the directory entry')
    cmd(q, 'cp /p0dir/a.txt /p0dir/b.txt', 1.5)
    scr = cmd(q, 'ls /p0dir', 1.2)
    r.contains(scr, 'b.txt', 'cp creates a second entry')
    cmd(q, 'mv /p0dir/b.txt /p0dir/c.txt', 1.5)
    scr = cmd(q, 'ls /p0dir', 1.2)
    ents = dir_entries(scr)
    r.check('mv renames the entry',
            'c.txt' in ents and 'b.txt' not in ents, str(ents))
    cmd(q, 'rm /p0dir/a.txt', 1.2)
    scr = cmd(q, 'ls /p0dir', 1.2)
    ents = dir_entries(scr)
    r.check('rm removes the entry', 'a.txt' not in ents, str(ents))
    cmd(q, 'rm /p0dir/c.txt', 1.0)
    cmd(q, 'rmdir /p0dir', 1.0)
    # Real 8 KiB write/read-back through the CE save() API.
    scr = cmd(q, 'run /bin/bigwrite.ce', 2.5)
    r.contains(scr, 'bigwrite: wrote 8192', 'bigwrite data round-trip')
    r.contains(scr, 'OK', 'bigwrite size verified')


def s_net(q, r):
    if not fresh_boot():
        r.check('net scenario boot', False)
        return
    # netdiag writes to VGA, not COM1.  The probe result lives in its
    # "adapter :" / "probe   :" lines on screen.
    scr = cmd(q, 'netdiag', 2.5)
    r.contains(scr, 'adapter', 'netdiag reports the adapter')
    r.contains(scr, 'ip/gw/dns', 'netdiag reports IP configuration')
    r.check('netdiag runs without fault', not faults(serial_text()),
            str(faults(serial_text())[:2]))
    scr = cmd(q, 'ifconfig', 1.5)
    r.check('ifconfig shows an IPv4 address',
            any(ch.isdigit() for ch in scr) and '.' in scr, scr[:160])


def s_gui(q, r):
    if not fresh_boot():
        r.check('gui scenario boot', False)
        return
    q.type_cmd('desktop')
    time.sleep(4.0)
    ppm = os.path.join(HERE, 'test_desktop.ppm')
    qrun.mon(['screendump ' + ppm.replace('\\', '/')], 1.2)
    try:
        size = os.path.getsize(ppm)
    except OSError:
        size = 0
    r.check('desktop enters graphics mode', size > 1000, 'ppm bytes=%d' % size)
    qrun.mon(['sendkey esc'], 0.6)
    time.sleep(2.0)
    scr = q.read_screen()
    r.check('desktop exits back to text shell', is_prompt(scr), scr[:120])
    r.check('GUI left no faults', not faults(serial_text()),
            str(faults(serial_text())[:3]))


def s_elf(q, r):
    # L1/L2: boot the live RAM disk (fresh builtins incl. lxhello.elf) and
    # run a static i386 ELF32 binary through the Linux ABI int 0x80.
    old = os.environ.get('QRUN_NO_DISK')
    os.environ['QRUN_NO_DISK'] = '1'
    try:
        if not fresh_boot():
            r.check('elf scenario boot', False)
            return
        cmd(q, 'echo WARM', 1.5)
        scr = cmd(q, 'run /bin/lxhello.elf', 4.0)
        r.contains(scr, 'HELLO_LINUX_ABI_ELF', 'ELF32 Linux ABI program ran')
        scr2 = cmd(q, 'run /bin/lxtest_file.elf', 5.0)
        r.contains(scr2, 'L3_STAT_OK', 'L3 stat() syscall works')
        r.contains(scr2, 'L3_DENTS_OK', 'L3 getdents64() syscall works')
        r.contains(scr2, 'L3_DUP_OK', 'L3 dup/dup2/clock_gettime/times/mkdir/rename/unlink work')
        r.contains(scr2, 'L3_FILE_OK', 'L3 file/memory/path syscalls work')
    finally:
        if old is None:
            os.environ.pop('QRUN_NO_DISK', None)
        else:
            os.environ['QRUN_NO_DISK'] = old


def s_sata(q, r):
    # AHCI/SATA controller + disk: the only mass-storage path QEMU's default
    # machine does not exercise (VMware attaches its virtual disk via AHCI).
    # Give QEMU an ich9-ahci controller with a fresh blank raw disk, then
    # verify detection, FAT32 format, an 8 KiB DMA write/read-back, and that
    # the data survives a cold reboot (i.e. real writes, not cached in RAM).
    saved = {k: os.environ.get(k) for k in ('QRUN_DRIVE', 'QRUN_EXTRA', 'QRUN_NO_DISK')}
    img = os.path.join(HERE, 'sata_test.img')
    disk_path = img.replace('\\', '/')
    try:
        with open(img, 'wb') as fh:
            fh.truncate(64 * 1024 * 1024)
        os.environ['QRUN_DRIVE'] = (
            '-drive id=hd0,file=%s,format=raw,if=none '
            '-device ide-hd,drive=hd0,bus=ahci.0' % disk_path)
        os.environ['QRUN_EXTRA'] = '-device ich9-ahci,id=ahci'
        os.environ.pop('QRUN_NO_DISK', None)

        if not fresh_boot():
            r.check('sata scenario boot', False)
            return
        ser = serial_text()
        r.check('AHCI controller brought up', 'progif=' in ser and '[ahci]' in ser,
                str([l for l in ser.splitlines() if '[ahci]' in l][:3]))
        r.check('SATA disk identified via AHCI',
                'QEMU HARDDISK' in ser and '[blk] ahci' in ser,
                str([l for l in ser.splitlines() if '[ahci]' in l or '[blk]' in l][:3]))
        scr = cmd(q, 'disk', 2.0)
        r.contains(scr, 'ahci', 'disk lists the AHCI backend')
        r.contains(scr, 'QEMU HARDDISK', 'disk lists the SATA model')

        # format asks "Proceed? (y/n)" even with --no-resource; answer it.
        cmd(q, 'format hd0 --no-resource', 7.0)
        scr = cmd(q, 'y', 12.0)
        r.contains(scr, 'FAT32 volume formatted', 'SATA disk formatted to FAT32')
        scr = cmd(q, 'disk 0', 2.0)
        r.contains(scr, 'mounted volume', 'SATA FAT32 volume mounted')

        scr = cmd(q, 'run /bin/bigwrite.ce', 3.0)
        r.contains(scr, 'bigwrite: wrote 8192', '8 KiB DMA write on SATA')
        r.contains(scr, 'OK', '8 KiB read-back verified on SATA')
        cmd(q, 'touch /sataok.txt', 1.5)
        scr = cmd(q, 'ls', 2.0)
        ents = dir_entries(scr)
        r.check('file created on SATA disk',
                'sataok.txt' in ents and 'bigfile.dat' in ents, str(ents))
        r.check('SATA I/O left no faults', not faults(serial_text()),
                str(faults(serial_text())[:3]))

        # Cold reboot: the mounted volume and its files must still be there.
        if not fresh_boot():
            r.check('sata reboot after format', False)
            return
        cmd(q, 'disk 0', 2.0)
        scr = cmd(q, 'ls', 2.0)
        ents = dir_entries(scr)
        r.check('SATA data survives reboot',
                'sataok.txt' in ents and 'bigfile.dat' in ents, str(ents))
        r.check('SATA reboot clean', not faults(serial_text()),
                str(faults(serial_text())[:3]))
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
        # Leave the (gitignored) blank image in place; the next run truncates
        # it back to zeros, so no delete is needed.


def s_longmode(q, r):
    # qemu-system-i386's TCG masks CPUID.80000001.EDX.LM, so long mode can
    # only be exercised with qemu-system-x86_64 (still a 32-bit guest).
    old = {
        k: os.environ.get(k)
        for k in ('QRUN_QEMU', 'QRUN_NO_DISK', 'QRUN_DRIVE', 'QRUN_EXTRA')
    }
    try:
        if not os.path.isfile(QEMU64):
            r.check('qemu-system-x86_64 present', False, QEMU64)
            return
        os.environ['QRUN_QEMU'] = QEMU64
        os.environ.pop('QRUN_DRIVE', None)
        os.environ.pop('QRUN_EXTRA', None)
        os.environ['QRUN_NO_DISK'] = '1'
        if not fresh_boot():
            r.check('longmode scenario boot', False)
            return
        scr = cmd(q, 'lmtest', 3.0)
        r.contains(scr, 'long mode supported', 'CPUID reports LM support')
        r.contains(scr, 'LM64_OK', '32->64->32 round-trip succeeded')
        r.check('64-bit stub reached COM1', 'LM64_OK' in serial_text(),
                str(serial_text()[-120:]))
        scr = cmd(q, 'lm64test', 3.0)
        r.contains(scr, 'LM64_USER_OK (64-bit user syscall round-trip)',
                   '64-bit ring-3 syscall write/exit + return to 32-bit kernel')
        r.check('64-bit user message reached COM1', 'LM64_USER_OK' in serial_text(),
                str(serial_text()[-120:]))
        scr = cmd(q, 'run64 /bin/lxhello64.elf', 3.0)
        r.contains(scr, 'HELLO_ELF64_SYSCALL', 'static ELF64 ran in 64-bit ring-3')
        r.contains(scr, 'run64: done (exit 0)', 'ELF64 exited cleanly')
        r.check('ELF64 output reached COM1', 'HELLO_ELF64_SYSCALL' in serial_text(),
                str(serial_text()[-120:]))
        scr = cmd(q, 'run64 /bin/lxgcc64.elf', 3.0)
        r.contains(scr, 'GCC_X64_ELF64_OK', 'gcc-compiled ELF64 ran in 64-bit ring-3')
        r.contains(scr, 'X64_SYSCALL_CHAIN',
                   'getpid syscall returned correct value to gcc code')
        r.contains(scr, 'X64_HEAP_MMAP_OK',
                   '64-bit brk/mmap heap 64-bit load/store round-trip')
        r.contains(scr, 'X64_STAT_TIME_OK',
                   '64-bit fstat/clock_gettime/getrandom ABI')
        r.contains(scr, 'X64_GLIBC_ABI_OK',
                   'glibc startup ABI: sigaction/sigprocmask/openat/writev/auxv')
        r.check('gcc ELF64 output reached COM1', 'GCC_X64_ELF64_OK' in serial_text(),
                str(serial_text()[-120:]))
        scr = cmd(q, 'run64 /bin/lxpie64.elf', 3.0)
        r.contains(scr, 'PIE64_RELOC_OK',
                   'ET_DYN PIE + R_X86_64_RELATIVE dynamic relocation')
        r.contains(scr, 'run64: done (exit 0)', 'PIE exited cleanly')
        scr = cmd(q, 'run64 /bin/lxgccpie64.elf', 3.0)
        r.contains(scr, 'GCC_PIE_RELOC_OK',
                   'gcc-compiled PIE absolute pointer R_X86_64_RELATIVE')
        scr = cmd(q, 'run64 /bin/lxfile64.elf', 3.0)
        r.contains(scr, 'X64_FILE_IO_OK',
                   '64-bit openat/write/lseek/read/close/unlink FAT32 round-trip')
        r.check('long mode left no faults', not faults(serial_text()),
                str(faults(serial_text())[:3]))
        r.check('shell survived round-trip', is_prompt(scr), scr[-160:])
    finally:
        for k, v in old.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


SCENARIOS = {
    'boot': s_boot,
    'shell': s_shell,
    'fat': s_fat,
    'net': s_net,
    'gui': s_gui,
    'elf': s_elf,
    'sata': s_sata,
    'longmode': s_longmode,
}


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if '--list' in sys.argv:
        print('\n'.join(ALL))
        return 0
    if not os.path.isfile(os.path.join(ROOT, 'catos.iso')):
        fail_fast('catos.iso missing - run `sh build.sh iso` first')
    if not os.path.isfile(qrun.QEMU):
        fail_fast('QEMU not found at ' + qrun.QEMU)
    chosen = args or list(ALL)
    bad = [s for s in chosen if s not in SCENARIOS]
    if bad:
        fail_fast('unknown scenario(s): ' + ', '.join(bad))

    exit_code = 0
    for name in chosen:
        print('\n=== scenario: %s ===' % name, flush=True)
        r = Results(name)
        try:
            SCENARIOS[name](qrun, r)
        except Exception as exc:  # one broken scenario must not hide the rest
            r.check('scenario crashed', False, '%s: %s' % (type(exc).__name__, exc))
        finally:
            qrun.stop()
        r.report()
        exit_code |= r.exit_code()
    return exit_code


if __name__ == '__main__':
    sys.exit(main())
