CC ?= gcc
NASM ?= nasm
LD ?= ld
PYTHON ?= python3
QEMU_IMG ?= $(TOOLS)/qemu.sh qemu-img
QEMU_SYSTEM ?= qemu-system-i386

BUILD := build
SRC := src
TOOLS := tools

CFLAGS := -m32 -ffreestanding -nostdlib -nostdinc -fno-pic -fno-pie \
          -fno-stack-protector -fno-builtin -fno-asynchronous-unwind-tables \
          -fno-exceptions -Wall -Wextra -Os \
          -MMD -MP -Isrc -Isrc/compat
ASFLAGS := -f elf32
LDFLAGS := -m elf_i386 -T $(SRC)/kernel.ld

# UEFI x86_64 loader (built with the host gcc/ld, PE32+ EFI application).
UEFI_CFLAGS := -m64 -mabi=ms -ffreestanding -nostdlib -nostdinc \
               -fno-stack-protector -fno-stack-check -mno-red-zone \
               -fpie -mno-stack-arg-probe -fno-builtin \
               -mno-sse -mno-mmx -mno-sse2 -fshort-wchar \
               -fno-asynchronous-unwind-tables -fno-unwind-tables \
               -fno-ident -fcf-protection=none -Wall -Wextra -Os \
               -Isrc/uefi
UEFI_LDFLAGS := -m i386pep --subsystem 10 --entry efi_main \
                --image-base 0x10000000 \
                --disable-high-entropy-va --disable-dynamicbase --disable-nxcompat
UEFI_BOOTAPP_LDFLAGS := -m i386pep --subsystem 16 --entry bootapp_entry \
                --image-base 0x10000000 \
                --disable-high-entropy-va --disable-dynamicbase --disable-nxcompat

KERNEL_OBJECTS := \
    $(BUILD)/kernel_entry.o \
    $(BUILD)/idt_asm.o \
    $(BUILD)/app_asm.o \
    $(BUILD)/biosdisk_asm.o \
    $(BUILD)/biosdisk.o \
    $(BUILD)/diskio.o \
    $(BUILD)/desktop.o \
    $(BUILD)/idt_c.o \
    $(BUILD)/kernel.o \
    $(BUILD)/lang.o \
    $(BUILD)/ime.o \
    $(BUILD)/vga.o \
    $(BUILD)/keyboard.o \
    $(BUILD)/ata.o \
    $(BUILD)/ahci.o \
    $(BUILD)/fat12.o \
    $(BUILD)/shell.o \
    $(BUILD)/editor.o \
    $(BUILD)/mouse.o \
    $(BUILD)/serial.o \
    $(BUILD)/pci.o \
    $(BUILD)/nic.o \
    $(BUILD)/tulip.o \
    $(BUILD)/net.o \
    $(BUILD)/sha256.o \
    $(BUILD)/aes.o \
    $(BUILD)/p256.o \
    $(BUILD)/tls.o \
    $(BUILD)/rsa.o \
    $(BUILD)/dns.o \
    $(BUILD)/tcp.o \
    $(BUILD)/http.o \
    $(BUILD)/doubao.o \
    $(BUILD)/update.o \
    $(BUILD)/dl.o \
    $(BUILD)/gfx.o \
    $(BUILD)/acpi.o \
    $(BUILD)/system.o \
    $(BUILD)/string.o \
    $(BUILD)/app.o \
    $(BUILD)/chat.o \
    $(BUILD)/diskmgr.o \
    $(BUILD)/cc.o

.PHONY: all clean run qemu-test apps capp pymod part-image

all: $(BUILD)/mini-os.vhdx $(BUILD)/mini-os-part.img

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/mbr.bin: $(SRC)/mbr.asm | $(BUILD)
	$(NASM) -f bin -o $@ $<

$(BUILD)/vbr.bin: $(SRC)/vbr.asm | $(BUILD)
	$(NASM) -f bin -o $@ $<

$(BUILD)/kernel_entry.o: $(SRC)/kernel_entry.asm | $(BUILD)
	$(NASM) $(ASFLAGS) -o $@ $<

	$(NASM) $(ASFLAGS) -o $@ $<

$(BUILD)/idt_asm.o: $(SRC)/idt.asm | $(BUILD)
	$(NASM) $(ASFLAGS) -o $@ $<

$(BUILD)/app_asm.o: $(SRC)/app.asm | $(BUILD)
	$(NASM) $(ASFLAGS) -o $@ $<

$(BUILD)/biosdisk_asm.o: $(SRC)/biosdisk.asm | $(BUILD)
	$(NASM) $(ASFLAGS) -o $@ $<

$(BUILD)/idt_c.o: $(SRC)/idt.c | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/%.o: $(SRC)/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

src/lang_glyphs.h: tools/gen_glyphs.py
	$(PYTHON) tools/gen_glyphs.py

$(BUILD)/lang.o: $(SRC)/lang.c src/lang_glyphs.h | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/kernel.elf: $(KERNEL_OBJECTS) $(SRC)/kernel.ld
	$(LD) $(LDFLAGS) -o $@ $(KERNEL_OBJECTS)

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf tools/check_layout.py
	python3 tools/check_layout.py
	objcopy -O binary $< $@

IME_DATA = $(TOOLS)/data/HZK16 $(TOOLS)/data/U2G.BIN $(TOOLS)/data/PINYIN.DAT

# Example external applications (see src/app.h for the ABI).  The sources are
# lower case on disk, the images keep the 8.3 upper case names the OS uses.
APP_BINS := $(BUILD)/apps/HELLO.BIN $(BUILD)/apps/INFO.BIN \
            $(BUILD)/apps/GFX.BIN $(BUILD)/apps/SOUND.BIN \
            $(BUILD)/apps/CONV.BIN $(BUILD)/apps/STAR.TON \
            $(BUILD)/apps/ODE.TON $(BUILD)/apps/PY.BIN

$(BUILD)/apps/HELLO.BIN: $(TOOLS)/apps/hello.asm
	mkdir -p $(BUILD)/apps
	$(NASM) -f bin -o $@ $<

$(BUILD)/apps/INFO.BIN: $(TOOLS)/apps/info.asm
	mkdir -p $(BUILD)/apps
	$(NASM) -f bin -o $@ $<

$(BUILD)/apps/GFX.BIN: $(TOOLS)/apps/gfx.asm
	mkdir -p $(BUILD)/apps
	$(NASM) -f bin -o $@ $<

# C applications: PC speaker music player and the file converter.
$(BUILD)/apps/SOUND.BIN: $(TOOLS)/apps/sound.c $(TOOLS)/apps/apps.ld
	mkdir -p $(BUILD)/apps
	$(CAPP_CC) $(CAPP_CFLAGS) -Wno-unused-variable \
		-Wl,--build-id=none -T $(TOOLS)/apps/apps.ld \
		-o $(BUILD)/sound.elf $<
	objcopy -O binary $(BUILD)/sound.elf $@
	@echo built $@

$(BUILD)/apps/CONV.BIN: $(TOOLS)/apps/conv.c $(TOOLS)/apps/apps.ld
	mkdir -p $(BUILD)/apps
	$(CAPP_CC) $(CAPP_CFLAGS) -Wno-unused-variable \
		-Wl,--build-id=none -T $(TOOLS)/apps/apps.ld \
		-o $(BUILD)/conv.elf $<
	objcopy -O binary $(BUILD)/conv.elf $@
	@echo built $@

$(BUILD)/apps/STAR.TON: $(TOOLS)/apps/star.ton
	mkdir -p $(BUILD)/apps
	cp $< $@

$(BUILD)/apps/ODE.TON: $(TOOLS)/apps/ode.ton
	mkdir -p $(BUILD)/apps
	cp $< $@

# Prebuilt MicroPython external application (sources live in ../mp-port).
# The binary is kept in tools/data so a clean checkout still builds the
# desktop's Python icon without needing the MicroPython tree.
$(BUILD)/apps/PY.BIN: $(TOOLS)/data/PY.BIN
	mkdir -p $(BUILD)/apps
	cp $< $@

apps: $(APP_BINS)

# Optional: the C example needs a 32-bit gcc.  Kept out of `all` so the build
# still works on hosts without one.  Run `make capp` to try it.
CAPP_CC ?= gcc
CAPP_CFLAGS := -m32 -ffreestanding -nostdlib -fno-pic -fno-pie -no-pie \
	-mno-sse -mno-mmx -mno-80387 -Os -ffunction-sections

# Rebuild the MicroPython app from ../micropython + ../mp-port (both live
# outside the release tree, so this stays out of `all`).
pymod:
	$(MAKE) -C ../mp-port
	cp ../mp-port/build/PY.BIN $(BUILD)/apps/PY.BIN
	@echo "PY.BIN copied into $(BUILD)/apps"

capp: $(BUILD)/CAPP.BIN

$(BUILD)/uefi_bootx64.o: $(SRC)/uefi/bootx64.c $(SRC)/uefi/efi.h $(SRC)/uefi/font8x16.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi_jump32.o: $(SRC)/uefi/jump32.S | $(BUILD)
	$(CC) -c $< -o $@

$(BUILD)/uefi_bootapp.o: $(SRC)/uefi/bootapp.c $(SRC)/uefi/efi.h | $(BUILD)
	$(CC) $(UEFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi_bootapp_ctx.o: $(SRC)/uefi/bootapp_ctx.S | $(BUILD)
	$(CC) -c $< -o $@

$(BUILD)/BOOTX64.EFI: $(BUILD)/uefi_bootx64.o $(BUILD)/uefi_jump32.o
	$(LD) $(UEFI_LDFLAGS) -o $@ $(BUILD)/uefi_bootx64.o $(BUILD)/uefi_jump32.o
	$(PYTHON) $(TOOLS)/pe_fixup_efi.py $@
	@echo built $@

$(BUILD)/BOOTX64.WIN.EFI: $(BUILD)/uefi_bootx64.o $(BUILD)/uefi_jump32.o $(BUILD)/uefi_bootapp.o $(BUILD)/uefi_bootapp_ctx.o
	$(LD) $(UEFI_BOOTAPP_LDFLAGS) -o $@ $(BUILD)/uefi_bootx64.o $(BUILD)/uefi_jump32.o $(BUILD)/uefi_bootapp.o $(BUILD)/uefi_bootapp_ctx.o
	$(PYTHON) $(TOOLS)/pe_fixup_efi.py $@
	@echo built $@

$(BUILD)/CAPP.BIN: $(TOOLS)/apps/capp.c $(TOOLS)/apps/apps.ld
	mkdir -p $(BUILD)
	$(CAPP_CC) $(CAPP_CFLAGS) -Wl,--build-id=none \
		-T $(TOOLS)/apps/apps.ld -o $(BUILD)/capp.elf $<
	objcopy -O binary $(BUILD)/capp.elf $@
	@echo built $@

$(BUILD)/c.img: $(TOOLS)/make_fat12.py $(IME_DATA) $(APP_BINS) \
                 $(BUILD)/BOOTX64.EFI $(BUILD)/BOOTX64.WIN.EFI $(wildcard $(BUILD)/apps/*) | $(BUILD)
	$(PYTHON) $< --drive C --out $@ --apps $(BUILD)/apps --efi $(BUILD)/BOOTX64.EFI --win-efi $(BUILD)/BOOTX64.WIN.EFI

$(BUILD)/d.img: $(TOOLS)/make_fat12.py | $(BUILD)
	$(PYTHON) $< --drive D --out $@

$(BUILD)/mini-os.raw: $(BUILD)/mbr.bin $(BUILD)/kernel.bin \
                      $(BUILD)/c.img $(BUILD)/d.img $(TOOLS)/build_image.py
	$(PYTHON) $(TOOLS)/build_image.py \
		--mbr $(BUILD)/mbr.bin \
		--kernel $(BUILD)/kernel.bin \
		--c-image $(BUILD)/c.img \
		--d-image $(BUILD)/d.img \
		--out $@

$(BUILD)/mini-os-part.img: $(BUILD)/vbr.bin $(BUILD)/kernel.bin \
                          $(BUILD)/c.img $(BUILD)/d.img $(TOOLS)/build_partition.py
	$(PYTHON) $(TOOLS)/build_partition.py \
		--vbr $(BUILD)/vbr.bin \
		--kernel $(BUILD)/kernel.bin \
		--c-image $(BUILD)/c.img \
		--d-image $(BUILD)/d.img \
		--out $@

part-image: $(BUILD)/mini-os-part.img

$(BUILD)/mini-os.vhdx: $(BUILD)/mini-os.raw
	rm -f $@
	tmp_vhdx=$$(mktemp /tmp/mini-os-vhdx.XXXXXX) && \
	$(QEMU_IMG) convert -f raw -O vhdx -o subformat=fixed \
		$(BUILD)/mini-os.raw "$$tmp_vhdx" && \
	mv "$$tmp_vhdx" $@

run: $(BUILD)/mini-os.raw
	$(QEMU_SYSTEM) -m 64M -drive format=raw,file=$(BUILD)/mini-os.raw,if=ide,index=0

qemu-test: $(BUILD)/mini-os.raw
	$(QEMU_SYSTEM) -m 64M -nographic \
		-drive format=raw,file=$(BUILD)/mini-os.raw,if=ide,index=0

clean:
	rm -rf $(BUILD)

# Header dependencies generated by -MMD: editing update.h (the version string
# lives there) must rebuild update.o, otherwise a stale object silently ships
# a kernel that reports the old version - exactly the v2.1 release bug.
-include $(wildcard $(BUILD)/*.d)
