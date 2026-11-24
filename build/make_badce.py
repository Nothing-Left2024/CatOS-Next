# make_badce.py - build a minimal CE image whose entry executes UD2 (0F 0B),
# deliberately raising exception vector 6 (#UD) to verify the kernel IDT
# handler catches it instead of a triple-fault CPU stop.
import struct, sys, os

OUT = r"I:\Files\CatOS-grub\build\host\bad.ce"

# image after the 20-byte header (loaded at CE_LOAD_BASE, entry = offset 0)
# offset 0..1 : code = UD2  (0F 0B)
# offset 2..5 : 4-byte API pointer slot (api_offset = 2)
code = bytes([0x0F, 0x0B])
api_slot = bytes([0, 0, 0, 0])
image = code + api_slot
img = len(image)
api_off = 2
assert api_off < img and api_off + 4 <= img

hdr = b"CE01"
hdr += struct.pack("<I", 0)        # entry offset = 0
hdr += struct.pack("<I", 0)        # bss size
hdr += struct.pack("<I", api_off)  # api offset
hdr += struct.pack("<I", img)      # image size

data = hdr + image
os.makedirs(os.path.dirname(OUT), exist_ok=True)
open(OUT, "wb").write(data)
print("wrote", OUT, "file=", len(data), "image=", img)
