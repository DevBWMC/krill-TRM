#include "krill.h"

struct gdt_entry { u16 lim_lo, base_lo; u8 base_mid, access, gran, base_hi; } __attribute__((packed));
struct idt_entry { u16 off_lo, sel; u8 zero, flags; u16 off_hi; } __attribute__((packed));
struct dtr { u16 limit; u32 base; } __attribute__((packed));

static struct gdt_entry gdt[3];
static struct idt_entry idt[256];
static struct dtr gdtr, idtr;
static irq_fn irq_handlers[16];

extern void gdt_flush(struct dtr *);
extern void idt_load(struct dtr *);
extern u32 isr_table[48];

static void gdt_set(int i, u32 base, u32 limit, u8 access, u8 gran) {
    gdt[i] = (struct gdt_entry){ limit & 0xFFFF, base & 0xFFFF, (base >> 16) & 0xFF, access,
                                 ((limit >> 16) & 0x0F) | (gran & 0xF0), base >> 24 };
}

static void idt_set(int i, u32 off) {
    idt[i] = (struct idt_entry){ off & 0xFFFF, 0x08, 0, 0x8E, off >> 16 };
}

static void pic_remap(void) {
    u8 m1 = inb(0x21), m2 = inb(0xA1);
    outb(0x20, 0x11); io_wait(); outb(0xA0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait(); outb(0xA1, 0x28); io_wait();
    outb(0x21, 0x04); io_wait(); outb(0xA1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait(); outb(0xA1, 0x01); io_wait();
    (void)m1; (void)m2;
    outb(0x21, 0xFF); outb(0xA1, 0xFF);   /* mask all; drivers unmask */
}

void irq_install(int irq, irq_fn fn) {
    irq_handlers[irq] = fn;
    u16 port = irq < 8 ? 0x21 : 0xA1;
    outb(port, inb(port) & ~(1 << (irq & 7)));
    if (irq >= 8) outb(0x21, inb(0x21) & ~(1 << 2));  /* cascade */
}

void cpu_init(void) {
    gdt_set(0, 0, 0, 0, 0);
    gdt_set(1, 0, 0xFFFFF, 0x9A, 0xCF);   /* kernel code */
    gdt_set(2, 0, 0xFFFFF, 0x92, 0xCF);   /* kernel data */
    gdtr = (struct dtr){ sizeof gdt - 1, (u32)gdt };
    gdt_flush(&gdtr);

    for (int i = 0; i < 48; i++) idt_set(i, isr_table[i]);
    idtr = (struct dtr){ sizeof idt - 1, (u32)idt };
    idt_load(&idtr);
    pic_remap();
}

static const char *exc_names[32] = {
    "Divide by zero", "Debug", "NMI", "Breakpoint", "Overflow", "Bound range", "Invalid opcode",
    "Device not available", "Double fault", "Coprocessor overrun", "Invalid TSS", "Segment not present",
    "Stack fault", "General protection fault", "Page fault", "Reserved", "x87 FPU error",
    "Alignment check", "Machine check", "SIMD exception", "Virtualization", "Control protection",
    "Reserved", "Reserved", "Reserved", "Reserved", "Reserved", "Reserved", "Hypervisor injection",
    "VMM communication", "Security", "Reserved"
};

void isr_handler(struct regs *r) {
    if (r->int_no < 32) {
        __asm__ volatile("cli");
        vga_set_top(0);
        vga_setcolor(WHITE, RED);
        vga_fill(ATTR(WHITE, RED));
        vga_cursor_show(0);
        kprintf("\n\n   ~~~ KRILL PANIC ~~~  the krill has been eaten by a whale.\n\n");
        kprintf("   Exception %u: %s   (error code 0x%x)\n\n", r->int_no, exc_names[r->int_no], r->err_code);
        kprintf("   EIP=%08x  CS=%04x  EFLAGS=%08x\n", r->eip, r->cs, r->eflags);
        kprintf("   EAX=%08x  EBX=%08x  ECX=%08x  EDX=%08x\n", r->eax, r->ebx, r->ecx, r->edx);
        kprintf("   ESI=%08x  EDI=%08x  EBP=%08x  ESP=%08x\n", r->esi, r->edi, r->ebp, r->esp);
        if (r->int_no == 14) { u32 cr2; __asm__ volatile("mov %%cr2, %0" : "=r"(cr2)); kprintf("   CR2=%08x\n", cr2); }
        kprintf("\n   System halted. Press the reset button to respawn.\n");
        for (;;) __asm__ volatile("hlt");
    }
    int irq = r->int_no - 32;
    if (irq_handlers[irq]) irq_handlers[irq](r);
    if (irq >= 8) outb(0xA0, 0x20);
    outb(0x20, 0x20);
}
