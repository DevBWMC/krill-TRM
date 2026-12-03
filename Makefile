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

# Claude lives in Krill: the `claude` command (and `? question`) reaches the Claude API
# through COM2 and tools/claude-bridge.py on the host. The bridge needs uv, plus
# `ant auth login` or ANTHROPIC_API_KEY; without them Krill still boots, Claude just
# reports what's missing.
CLAUDE_SOCK ?= /tmp/krill-claude-$(shell id -u).sock
BRIDGE = rm -f $(CLAUDE_SOCK); (tools/claude-bridge.py $(CLAUDE_SOCK) 2>>/tmp/krill-claude-$(shell id -u).log &);
COM2   = -chardev socket,id=claude,path=$(CLAUDE_SOCK),server=on,wait=off -serial chardev:claude

# boot in a QEMU window (serial log mirrored to this terminal), with Claude
run: build/krill.elf
	@$(BRIDGE) $(QEMU) -kernel $< -m 64M -serial stdio $(COM2)

run-claude: run

# boot right inside this terminal over the serial console (ctrl+a then x to quit), with Claude
run-term: build/krill.elf
	@$(BRIDGE) $(QEMU) -kernel $< -m 64M -nographic -serial mon:stdio $(COM2)

# no Claude, no bridge
run-plain: build/krill.elf
	$(QEMU) -kernel $< -m 64M -serial stdio

clean:
	rm -f build/*.o build/krill.elf

.PHONY: all run run-term run-claude run-plain clean
