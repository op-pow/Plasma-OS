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

all: $(EFI)

$(BUILD)/%.obj: src/%.c $(wildcard include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(EFI): $(OBJS)
	$(LD) $(LDFLAGS) $(OBJS)
	@ls -l $(EFI)

$(HOSTBIN): $(HOST_SRCS) $(wildcard include/*.h)
	@mkdir -p $(BUILD)
	$(HOSTCC) $(HOSTFLAGS) $(HOST_SRCS) -o $@

test: $(HOSTBIN)
	./$(HOSTBIN)

esp: $(EFI)
	./scripts/mkesp.sh

# Real GPT disk with a standards-compliant ESP: boots on hardware that ignores
# superfloppy volumes. Writable.
gpt: $(EFI)
	./scripts/mkgpt.sh

# CD/DVD image (El Torito). Boots everywhere an optical drive exists, but the
# medium is read-only, so writes inside the shell fail by design.
iso: $(EFI)
	./scripts/mkiso.sh

smoke: $(EFI)
	./scripts/smoke.sh

clean:
	rm -rf $(BUILD)

.PHONY: all test esp gpt iso smoke clean
