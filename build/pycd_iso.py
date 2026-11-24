# Build catos.iso with pycdlib: Rock Ridge ISO9660 + El Torito + GRUB boot info table.
# GRUB modules (i386-pc/*.mod) and fonts are extracted from the working SGD ISO
# (build/catos_work.iso) so that the GRUB core can load normal.mod etc.
import sys, os, io
import pycdlib

ROOT = r'K:\Files\CatOS-grub'
KERNEL = os.path.join(ROOT, 'build', 'kernel.bin')
GRUBCFG = os.path.join(ROOT, 'isofiles', 'boot', 'grub', 'grub.cfg')
ELT = os.path.join(ROOT, 'build', 'sgd_eltorito.img')
SGD = os.path.join(ROOT, 'build', 'catos_work.iso')
OUT = os.path.join(ROOT, 'catos.iso')

def main():
    src = pycdlib.PyCdlib()
    src.open(SGD)

    # collect modules: map RR name -> content
    mods = {}
    for dr in src.list_children(iso_path='/boot/grub/i386-pc'):
        iso_name = dr.file_identifier().decode('ascii')
        if iso_name in ('.', '..'):
            continue
        rr = dr.rock_ridge.name().decode('ascii')
        out = io.BytesIO()
        try:
            src.get_file_from_iso_fp(out, rr_path='/boot/grub/i386-pc/' + rr)
            mods[rr] = out.getvalue()
        except Exception as e:
            print('skip', iso_name, e)
    # fonts
    fonts = {}
    for dr in src.list_children(iso_path='/boot/grub/fonts'):
        iso_name = dr.file_identifier().decode('ascii')
        if iso_name in ('.', '..'):
            continue
        rr = dr.rock_ridge.name().decode('ascii')
        out = io.BytesIO()
        src.get_file_from_iso_fp(out, rr_path='/boot/grub/fonts/' + rr)
        fonts[rr] = out.getvalue()
    src.close()
    print('mods', len(mods), 'fonts', len(fonts))

    iso = pycdlib.PyCdlib()
    iso.new(interchange_level=3, rock_ridge='1.09')
    iso.add_directory('/BOOT', rr_name='boot')
    iso.add_directory('/BOOT/GRUB', rr_name='grub')
    iso.add_directory('/BOOT/GRUB/I386PC', rr_name='i386-pc')
    iso.add_directory('/BOOT/GRUB/FONTS', rr_name='fonts')

    fps = []
    def add_bytes(iso_path, rr_name, content):
        fp = io.BytesIO(content)
        fps.append(fp)
        iso.add_fp(fp, len(content), iso_path=iso_path, rr_name=rr_name)

    for rr, content in sorted(mods.items()):
        base, ext = rr.rsplit('.', 1)
        nm83 = base[:8].upper() + '.' + ext[:3].upper()
        add_bytes('/BOOT/GRUB/I386PC/%s;1' % nm83, rr, content)
    for rr, content in sorted(fonts.items()):
        base, ext = rr.rsplit('.', 1)
        nm83 = base[:8].upper() + '.' + ext[:3].upper()
        add_bytes('/BOOT/GRUB/FONTS/%s;1' % nm83, rr, content)

    elt_content = open(ELT, 'rb').read()
    add_bytes('/BOOT/ELTORITO.IMG;1', 'eltorito.img', elt_content)
    kern_content = open(KERNEL, 'rb').read()
    add_bytes('/BOOT/KERNEL.BIN;1', 'kernel.bin', kern_content)
    cfg_content = open(GRUBCFG, 'rb').read()
    add_bytes('/BOOT/GRUB/GRUB.CFG;1', 'grub.cfg', cfg_content)

    iso.add_eltorito('/BOOT/ELTORITO.IMG;1', bootcatfile='/BOOT/BOOT.CAT;1',
                     boot_load_size=15, boot_info_table=True, media_name='noemul')
    iso.write(OUT)
    iso.close()
    for fp in fps:
        fp.close()
    print('OK ->', OUT, os.path.getsize(OUT), 'bytes')

if __name__ == '__main__':
    main()
