#include "krill.h"

struct multiboot_info { u32 flags, mem_lower, mem_upper; };

void kmain(u32 magic, struct multiboot_info *mb) {
    serial_init();
    vga_init();
    cpu_init();
    heap_init();
    if (magic == 0x2BADB002 && (mb->flags & 1)) mem_kb = mb->mem_lower + mb->mem_upper + 1024;
    timer_init(HZ);
    kbd_init();
    fs_init();
    claude_init();
    __asm__ volatile("sti");

    static const char *steps[] = { "gdt + idt", "pic + pit timer @ 100hz", "ps/2 keyboard + serial console", "heap (4 MiB)", "krillfs tree", "vga: 16 bg colors, 500-line scrollback", "com2: claude bridge port", "ksh advanced terminal" };
    for (unsigned i = 0; i < sizeof steps / sizeof *steps; i++) {
        cprintf(DGRAY, "[");
        cprintf(LGREEN, " ok ");
        cprintf(DGRAY, "] ");
        kprintf("%s\n", steps[i]);
        sleep_ms(80);
    }
    sleep_ms(250);
    vga_clear();
    shell_run();
}
