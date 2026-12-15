# PlasmaOS - x86_64 UEFI shell
# Builds a PE32+ EFI application with clang + lld-link. No EDK2, no gnu-efi, no libc.

ifeq ($(origin CC),default)
CC := clang
endif
HOSTCC  ?= cc
LD       = lld-link
TARGET   = x86_64-pc-win32-coff
BUILD    = build

SRCS := $(wildcard src/*.c) $(wildcard src/cmds/*.c)
OBJS := $(patsubst src/%.c,$(BUILD)/%.obj,$(SRCS))
EFI  := $(BUILD)/BOOTX64.EFI

CFLAGS = --target=$(TARGET) -std=c11 -O2 -ffreestanding -fno-builtin \
         -fno-stack-protector -mno-red-zone -mno-mmx \
         -Wall -Wextra -Wno-unused-parameter -Iinclude

LDFLAGS = /machine:x64 /subsystem:efi_application /entry:efi_main \
          /nodefaultlib /out:$(EFI) /debug:none

HOSTFLAGS = -std=c11 -O1 -g -Wall -Wextra -DPLASMA_HOST -Iinclude
HOST_SRCS = tests/host_test.c src/lib.c src/format.c src/tokenize.c src/path.c src/vfs.c src/eightball.c
HOSTBIN   = $(BUILD)/host_test

# freestanding kernel, embedded into the EFI application as a C array
KERNEL_BLOB = $(BUILD)/kernel_blob.c

all: $(EFI)

$(KERNEL_BLOB): $(wildcard kernel/*.c) $(wildcard kernel/*.h) kernel/ap.S kernel/link.ld scripts/mkkernel.sh scripts/embed.py $(wildcard include/*.h)
	@mkdir -p $(BUILD)
	./scripts/mkkernel.sh

$(BUILD)/kernel_blob.obj: $(KERNEL_BLOB)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

OBJS += $(BUILD)/kernel_blob.obj

$(BUILD)/%.obj: src/%.c $(wildcard include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(EFI): $(OBJS) $(KERNEL_BLOB) | deps
	$(LD) $(LDFLAGS) $(OBJS)
	@ls -l $(EFI)

$(HOSTBIN): $(HOST_SRCS) $(wildcard include/*.h) | deps
	@mkdir -p $(BUILD)
	$(HOSTCC) $(HOSTFLAGS) $(HOST_SRCS) -o $@

test: $(HOSTBIN)
	./$(HOSTBIN)

esp: $(EFI)
	./scripts/mkesp.sh

vbox: $(EFI)
	./scripts/mkvirtualbox.sh

iso: $(EFI)
	./scripts/mkiso.sh

# Real GPT disk with a standards-compliant ESP: boots on hardware that ignores
# superfloppy volumes. Writable.
gpt: $(EFI)
	./scripts/mkgpt.sh

# boot PlasmaOS in QEMU with a window; ARGS="-nographic" for serial only
run: $(EFI)
	./scripts/run-qemu.sh $(ARGS)

# boot the kernel from the CD image: ATAPI + ISO9660 instead of AHCI + FAT32
iso-test: $(EFI) iso
	python3 ./scripts/iso-test.py

smoke: $(EFI)
	./scripts/smoke.sh

# boot the kernel: firmware -> loader -> ExitBootServices -> ring 0
kernel-test: $(EFI)
	python3 ./scripts/kernel-test.py

# check the toolchain first: missing clang/lld/cc/make are installed
# automatically through scripts/deps.sh (pacman, apt, dnf, zypper, apk,
# xbps). Order-only on $(EFI) so it runs every time but never forces a
# rebuild. Images and launchers pull in their own tools (mtools, xorriso,
# qemu, qemu-img) the same way.
deps:
	@./scripts/deps.sh make clang lld cc

clean:
	rm -rf $(BUILD)

.PHONY: all test run esp gpt vbox iso smoke kernel-test iso-test deps clean
