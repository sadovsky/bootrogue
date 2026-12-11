# DESCENT TO RING 0 - a roguelike GRUB module.
#
# Builds rogue.mod out of tree against a GRUB 2.12 build tree for i386-pc
# (BIOS), then packs a bootable ISO with a demo kernel behind the dungeon.
# Tooling lives in .tools/ (see README.md).

T        := $(CURDIR)/.tools
GRUB_SRC := $(T)/src/grub-2.12
GRUB_BLD := $(T)/src/build-pc
GRUB_LIB := $(T)/grub/lib/grub/i386-pc
B        := build
MODDIR   := $(B)/i386-pc

export PATH := $(T)/grub/bin:$(T)/root/usr/bin:$(PATH)
export QEMU_MODULE_DIR := $(T)/root/usr/lib/x86_64-linux-gnu/qemu
export LD_LIBRARY_PATH := $(T)/root/usr/lib/x86_64-linux-gnu:$(T)/root/lib/x86_64-linux-gnu

# Code generation must match the GRUB kernel the module is loaded into
# (regparm=3, rtd, no SSE). Copied from GRUB's own module build.
CPPFLAGS := -DHAVE_CONFIG_H -DGRUB_MACHINE_PCBIOS=1 -DGRUB_MACHINE=I386_PC \
  -DGRUB_FILE=\"rogue.c\" -DGRUB_HAS_PCI -nostdinc \
  -isystem $(shell gcc -m32 -print-file-name=include) \
  -I$(GRUB_BLD) -I$(GRUB_BLD)/include -I$(GRUB_SRC)/include \
  -I$(GRUB_BLD)/grub-core -I$(GRUB_SRC)/grub-core
CFLAGS := -std=gnu99 -Os -m32 -g -fno-common -ffreestanding \
  -march=i386 -mrtd -mregparm=3 -falign-functions=1 -falign-loops=1 \
  -falign-jumps=1 -freg-struct-return -mno-mmx -mno-sse -mno-sse2 -mno-sse3 \
  -mno-3dnow -msoft-float -Wa,-mx86-used-note=no -fno-omit-frame-pointer \
  -fno-dwarf2-cfi-asm -mno-stack-arg-probe -fno-asynchronous-unwind-tables \
  -fno-unwind-tables -fno-ident -fno-PIE -fno-pie -fno-stack-protector \
  -Wall -Wextra -Wshadow -Wpointer-arith -Wundef -Wwrite-strings \
  -Wstrict-prototypes -Wmissing-prototypes -Wformat=2 -Werror
LDFLAGS := -m32 -Wl,-melf_i386 -no-pie -Wl,--build-id=none -nostdlib -Wl,-N -Wl,-r

KERNEL ?= boot/vmlinuz
ISO    := $(B)/ring0.iso

all: $(ISO)

$(B)/rogue.o: src/rogue.c | $(B)
	gcc $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(B)/rogue.module: $(B)/rogue.o
	gcc $(CFLAGS) $(LDFLAGS) -o $@ $<

# Recompute module dependencies with ours included, the way GRUB does.
$(B)/moddep.lst: $(B)/rogue.module
	( cat $(GRUB_BLD)/grub-core/syminfo.lst; \
	  cd $(B) && sh $(GRUB_BLD)/grub-core/gensyminfo.sh rogue.module ) \
	  | sort > $(B)/syminfo.lst
	# genmoddep.awk reads video.lst from its working directory.
	cd $(GRUB_BLD)/grub-core && gawk -f $(GRUB_SRC)/grub-core/genmoddep.awk \
	  < $(CURDIR)/$(B)/syminfo.lst > $(CURDIR)/$@

$(B)/rogue.mod: $(B)/rogue.module $(B)/moddep.lst
	# genmod.sh wants bare names and runs the verifier as ./name.
	ln -sf $(GRUB_BLD)/grub-core/build-grub-module-verifier $(B)/
	cd $(B) && TARGET_OBJ2ELF= sh $(GRUB_BLD)/grub-core/genmod.sh moddep.lst \
	  rogue.module build-grub-module-verifier rogue.mod

# A complete GRUB module directory with the dungeon in it. Listing the
# command in command.lst lets GRUB autoload the module on first use.
$(MODDIR)/rogue.mod: $(B)/rogue.mod
	rm -rf $(MODDIR) && mkdir -p $(MODDIR)
	cp $(GRUB_LIB)/* $(MODDIR)/
	cp $(B)/rogue.mod $(MODDIR)/rogue.mod
	cp $(B)/moddep.lst $(MODDIR)/moddep.lst
	echo "rogue: rogue" >> $(MODDIR)/command.lst

$(B)/initrd.img: boot/init | $(B)
	rm -rf $(B)/initrd && mkdir -p $(B)/initrd/bin $(B)/initrd/proc $(B)/initrd/dev
	cp $(T)/root/bin/busybox $(B)/initrd/bin/busybox
	cp boot/init $(B)/initrd/init && chmod +x $(B)/initrd/init
	cd $(B)/initrd && find . | cpio -o -H newc --quiet | gzip -9 > ../initrd.img

GRUB_CFG ?= boot/grub.cfg

$(ISO): $(MODDIR)/rogue.mod $(GRUB_CFG) $(B)/initrd.img $(KERNEL)
	rm -rf $(B)/iso && mkdir -p $(B)/iso/boot/grub
	cp $(GRUB_CFG) $(B)/iso/boot/grub/grub.cfg
	cp $(KERNEL) $(B)/iso/boot/vmlinuz
	cp $(B)/initrd.img $(B)/iso/boot/initrd.img
	grub-mkrescue -d $(MODDIR) -o $@ $(B)/iso 2>$(B)/mkrescue.log || (cat $(B)/mkrescue.log; exit 1)

# ---- Browser build ------------------------------------------------------
# The same GRUB and module, booted in the v86 emulator (https://copy.sh/v86).
# v86 emulates a 32-bit PC, so the kernel behind the stairs is a 32-bit one
# (Alpine's linux-virt). web/ is a complete static site; it is checked in so
# that it can be hosted without the toolchain.
W32 := $(T)/web32

$(B)/initrd32.img: boot/init | $(B)
	rm -rf $(B)/initrd32 && mkdir -p $(B)/initrd32/bin $(B)/initrd32/proc $(B)/initrd32/dev
	cp $(W32)/b/bin/busybox.static $(B)/initrd32/bin/busybox
	cp boot/init $(B)/initrd32/init && chmod +x $(B)/initrd32/init
	cd $(B)/initrd32 && find . | cpio -o -H newc --quiet | gzip -9 > ../initrd32.img

$(B)/ring0-web.iso: $(MODDIR)/rogue.mod $(GRUB_CFG) $(B)/initrd32.img
	rm -rf $(B)/iso32 && mkdir -p $(B)/iso32/boot/grub
	cp $(GRUB_CFG) $(B)/iso32/boot/grub/grub.cfg
	cp $(W32)/k/boot/vmlinuz-virt $(B)/iso32/boot/vmlinuz
	cp $(B)/initrd32.img $(B)/iso32/boot/initrd.img
	grub-mkrescue -d $(MODDIR) -o $@ $(B)/iso32 2>$(B)/mkrescue32.log || (cat $(B)/mkrescue32.log; exit 1)

web: $(B)/ring0-web.iso
	cp $(B)/ring0-web.iso web/ring0.iso
	cp $(W32)/v86/package/build/libv86.js $(W32)/v86/package/build/v86.wasm \
	  $(W32)/v86/seabios.bin $(W32)/v86/vgabios.bin web/

QEMU := qemu-system-x86_64 -L $(T)/root/usr/share/qemu -L $(T)/root/usr/share/seabios -m 512 -nic none -cdrom $(ISO)

# Play in this terminal, over the emulated serial port (Ctrl-A X quits QEMU).
run: $(ISO)
	$(QEMU) -display none -serial mon:stdio

# Play in a QEMU window (needs a display).
run-gui: $(ISO)
	$(QEMU)

$(B):
	mkdir -p $(B)

clean:
	rm -rf $(B)

.PHONY: all web run run-gui clean
