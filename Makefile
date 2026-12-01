# NOTE: `build.sh` is the authoritative build (PE/COFF via pe.ld + flat
# binary + El Torito ISO).  This Makefile is the older ELF/linker.ld route
# and has NOT been re-validated since the kernel grew net/ce/gfx/ata.
# Prefer `sh build.sh` on Windows/MinGW.  Source list kept in sync with
# build.sh so the two do not drift again.
CC      := gcc
LD      := ld
PY      ?= python
CFLAGS  := -m32 -ffreestanding -fno-pic -fno-stack-protector -mno-red-zone -Wall -O2 -std=c99 -Iinclude
LDFLAGS := -m elf_i386 -T linker.ld

BUILD := build
ISO   := catos.iso

SRCS_C := src/kernel.c src/vga.c src/keyboard.c src/rtc.c src/shell.c src/fs.c \
          src/ata.c src/atapi.c src/fat.c src/iso.c src/vfs.c \
          src/ce.c src/net.c src/builtin_apps.c \
          src/idt.c src/gdt.c src/paging.c src/proc.c src/sync.c src/ipc.c src/auth.c src/klog.c src/fsck.c src/recovery.c src/sysmode.c src/journal.c src/bootsplash.c src/bootselect.c src/bootmode.c src/driver.c src/perm.c src/syscall.c \
          src/gfx.c src/gfx_font.c src/mouse.c src/cde.c src/mm.c src/ksym.c \
          src/usb.c src/vol.c src/install.c
OBJS   := $(patsubst src/%.c,$(BUILD)/%.o,$(SRCS_C))
BOOT   := $(BUILD)/boot.o

.PHONY: all iso clean run run-graphic test test-boot test-shell test-fat test-net test-gui

all: $(ISO)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/boot.o: boot/boot.s | $(BUILD)
	$(CC) -m32 -c $< -o $@

$(BUILD)/%.o: src/%.c include/*.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/kernel.bin: $(BOOT) $(OBJS) linker.ld
	$(LD) $(LDFLAGS) -o $@ $(BOOT) $(OBJS)

$(ISO): $(BUILD)/kernel.bin isofiles/boot/grub/grub.cfg
	mkdir -p isofiles/boot/grub
	cp $(BUILD)/kernel.bin isofiles/boot/kernel.bin
	grub-mkrescue -o $@ isofiles 2>/dev/null

run: $(ISO)
	qemu-system-i386 -cdrom $(ISO) -m 256 -serial stdio

run-graphic: $(ISO)
	qemu-system-i386 -cdrom $(ISO) -m 256

clean:
	rm -rf $(BUILD) $(ISO) isofiles/boot/kernel.bin

# Phase 0 regression entry: boots the real ISO and runs the smoke suite.
# The authoritative image build is `sh build.sh iso`; `test` never rebuilds.
test:
	$(PY) build/run_tests.py

test-boot test-shell test-fat test-net test-gui:
	$(PY) build/run_tests.py $(subst test-,,$@)
