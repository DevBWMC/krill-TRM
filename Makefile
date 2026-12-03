CC      := gcc
CFLAGS  := -m32 -std=gnu11 -O2 -Wall -Wextra -ffreestanding -fno-pie -fno-stack-protector \
           -fno-builtin -fno-asynchronous-unwind-tables -mgeneral-regs-only -nostdlib
LDFLAGS := -m elf_i386 -T linker.ld -nostdlib
QEMU    := qemu-system-i386

SRCS := $(wildcard src/*.c) src/boot.S
OBJS := $(patsubst src/%,build/%.o,$(SRCS))

all: build/krill.elf

build/%.c.o: src/%.c src/krill.h | build
	$(CC) $(CFLAGS) -c $< -o $@

build/%.S.o: src/%.S | build
	$(CC) -m32 -c $< -o $@

build/krill.elf: $(OBJS) linker.ld
	ld $(LDFLAGS) $(OBJS) -o $@
	@echo "built $@ ($$(stat -c %s $@) bytes)"

build:
	mkdir -p build

# boot in a QEMU window (serial log mirrored to this terminal)
run: build/krill.elf
	$(QEMU) -kernel $< -m 64M -serial stdio

# boot right inside this terminal over the serial console (ctrl+a then x to quit)
run-term: build/krill.elf
	$(QEMU) -kernel $< -m 64M -nographic

clean:
	rm -f build/*.o build/krill.elf

.PHONY: all run run-term clean
