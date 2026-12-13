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
HOST_SRCS = tests/host_test.c src/lib.c src/format.c src/tokenize.c src/path.c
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

vbox: $(EFI)
	./scripts/mkvirtualbox.sh

iso: $(EFI)
	./scripts/mkiso.sh

smoke: $(EFI)
	./scripts/smoke.sh

clean:
	rm -rf $(BUILD)

.PHONY: all test esp vbox iso smoke clean
