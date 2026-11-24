import struct, sys

path = r"I:\Files\CatVM-grub\disk.vhd"
data = open(path, "rb").read()
# VHD footer is last 512 bytes
body = data[:-512]
print("body bytes:", len(body))

# Read BPB at sector 0
b = body[0:512]
bps = struct.unpack_from("<H", b, 11)[0]
spc = b[13]
rsvd = struct.unpack_from("<H", b, 14)[0]
nfats = b[16]
rsvd_ent = struct.unpack_from("<H", b, 17)[0]
sects16 = struct.unpack_from("<H", b, 19)[0]
media = b[21]
fsz16 = struct.unpack_from("<H", b, 22)[0]
spt = struct.unpack_from("<H", b, 24)[0]
nhd = struct.unpack_from("<H", b, 26)[0]
sects32 = struct.unpack_from("<I", b, 32)[0]
fsz32 = struct.unpack_from("<I", b, 36)[0]
root_cluster = struct.unpack_from("<I", b, 44)[0]
print(f"bps={bps} spc={spc} rsvd={rsvd} nfats={nfats} fsz={fsz32} root_cl={root_cluster}")

# Detect partition: check MBR at sector 0
# If sector 0 has 0x55AA and partition table, part_lba=1
magic = struct.unpack_from("<H", b, 510)[0]
print("sector0 magic=0x%04x" % magic)
# Assume no partition (superfloppy): part_lba=0
part_lba = 0
# But check for MBR
if magic == 0xAA55:
    # parse first partition entry at offset 446
    ptype = b[446+4]
    if ptype != 0:
        part_lba = struct.unpack_from("<I", b, 446+8)[0]
        print("MBR partition found, part_lba=", part_lba)
    else:
        print("No partition entry, superfloppy")

fat_start = part_lba + rsvd
data_start = part_lba + rsvd + nfats * fsz32
print(f"fat_start_sector={fat_start} data_start_sector={data_start}")

def cluster_to_sector(c):
    return data_start + (c - 2) * spc

def read_cluster_chain(start_cl):
    out = b""
    c = start_cl
    seen = set()
    while c >= 2 and c < 0x0FFFFFF8 and c not in seen:
        seen.add(c)
        out += body[cluster_to_sector(c)*bps : cluster_to_sector(c)*bps + spc*bps]
        # read FAT entry
        fat_off = fat_start*bps + c*4
        nxt = struct.unpack_from("<I", body, fat_off)[0] & 0x0FFFFFFF
        c = nxt
    return out

def list_dir(cl):
    d = read_cluster_chain(cl)
    entries = []
    i = 0
    while i + 32 <= len(d):
        e = d[i:i+32]
        if e[0] == 0x00: break
        if e[0] == 0xE5: i += 32; continue
        attr = e[11]
        if attr & 0x10:  # subdir
            name = e[0:11].decode("ascii", "replace")
            entries.append(("DIR", name, e[26]<<16 | struct.unpack_from("<H",e,20)[0]))
        elif attr & 0x0F == 0x0F:  # LFN
            i += 32; continue
        else:
            name = e[0:8].decode("ascii","replace").strip() + "." + e[8:11].decode("ascii","replace").strip()
            size = struct.unpack_from("<I", e, 28)[0]
            cl = (struct.unpack_from("<H", e, 20)[0]) << 16 | struct.unpack_from("<H", e, 26)[0]
            entries.append(("FILE", name, size, cl))
        i += 32
    return entries

print("\n=== Root directory ===")
for ent in list_dir(root_cluster):
    print(ent)
