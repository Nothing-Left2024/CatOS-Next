#!/usr/bin/env python3
"""Patch the grub.cfg inside catos.iso so the kernel gets catos_mode=.

The ISO comes from build/catos_work.iso, whose menu has no kernel arguments.
We replace the cfg text IN PLACE with a same-length version: ISO9660 stores a
file size in its directory record, so the replacement must not grow.  Padding
uses '#' comment lines, which GRUB ignores.

Running with `dev` turns the same byte range into `catos_mode=live`, giving a
second ISO that boots straight to the shell for the regression tests.
"""
import sys


OLD = (b'set timeout=5\n'
       b'set default=0\n'
       b'\n'
       b'menuentry "CatOS (i386)" {\n'
       b'    multiboot /kernel.bin\n'
       b'    boot\n'
       b'}\n')

NEW_RELEASE = (b'set timeout=5\n'
               b'set default=0\n'
               b'menuentry "CatOS" {\n'
               b'multiboot /kernel.bin catos_mode=auto\n'
               b'boot\n'
               b'}\n')


def fit(new, size):
    """Pad with a GRUB comment so the byte count matches exactly."""
    assert len(new) <= size, 'new cfg %d > old cfg %d' % (len(new), size)
    if len(new) == size:
        return new
    pad = size - len(new)
    comment = b'#' + b' ' * (pad - 2) + b'\n'
    assert len(comment) == pad
    return new + comment


def patch(path, mode):
    with open(path, 'rb') as f:
        data = f.read()

    # Do NOT look for the bare string "catos_mode=" anywhere in the ISO:
    # kernel.bin itself contains that literal (bootmode.c parses it), so the
    # check would always claim the cfg was already patched.  Anchor on the
    # complete grub.cfg template instead.
    if data.count(OLD) == 1:
        data = data.replace(OLD, fit(NEW_RELEASE, len(OLD)))
        with open(path, 'wb') as f:
            f.write(data)
        print('release ISO: catos_mode=auto')

    if mode == 'dev':
        assert data.count(b'catos_mode=auto') == 1, 'auto marker not unique'
        data = data.replace(b'catos_mode=auto', b'catos_mode=live')
        with open(path, 'wb') as f:
            f.write(data)
        print('dev ISO: catos_mode=auto -> live')


if __name__ == '__main__':
    patch(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else 'release')
