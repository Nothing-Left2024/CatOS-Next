import pycdlib, shutil, os, struct

SGD = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
WORK = r'K:\Files\CatOS-grub\build\catos_work.iso'
KERNEL = r'K:\Files\CatOS-grub\build\kernel.bin'
OUT = r'K:\Files\CatOS-grub\catos.iso'

cfg = """set timeout=5
set default=0

menuentry "CatOS (i386)" {
    multiboot /kernel.bin
    boot
}
"""

# 1. copy SGD as working base
shutil.copyfile(SGD, WORK)
print('work base:', os.path.getsize(WORK))

# 2. replace grub.cfg in place
with pycdlib.InPlaceEditor(WORK) as ed:
    import io
    ed.modify_file(io.BytesIO(cfg.encode('ascii')), len(cfg), rr_path='/boot/grub/grub.cfg')
print('grub.cfg replaced')

# 3. add kernel.bin at root and write out
iso = pycdlib.PyCdlib()
iso.open(WORK)
iso.add_file(KERNEL, iso_path='/KERNEL.BIN;1', rr_name='kernel.bin')
print('kernel.bin added')
iso.write(OUT)
iso.close()
print('written catos.iso:', os.path.getsize(OUT))
