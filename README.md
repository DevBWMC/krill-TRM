# Krill 🦐

A tiny 32-bit x86 operating system with an advanced terminal. Written from scratch in C and assembly.

```
  _  __     _ _ _
 | |/ /_ __(_) | |
 | ' /| '__| | | |   advanced terminal, v0.2
 | . \| |  | | | |   pipes, redirects, globs, scripts, Tab, Ctrl+R
 |_|\_\_|  |_|_|_|   PgUp/PgDn scrollback, 'help' for everything
```

## The terminal (ksh)
- **Pipes and redirects:** `a | b`, `> file`, `>> file`, `< file`
- **Chaining:** `a && b`, `a || b`, `a ; b`, plus `# comments`
- **Variables:** `NAME=value`, `export`, `$VAR`, `${VAR}`, `$?`, `$PWD`, `$RANDOM`, `$UPTIME`, `~`
- **Quoting:** `'single'` (literal) and `"double $VAR"` (expanded), with `\` escapes
- **Wildcards:** `*.txt`, `file?.log`
- **Aliases:** `alias ll='ls -l'`, set up in `/etc/krillrc`, which runs at boot
- **Scripts:** `./script.ksh`, `source file`
- **History:** Up/Down, Ctrl+R reverse search, `!!`, `!12`, `!prefix`
- **Line editing:** Left/Right, Home/End, Ctrl+A/E/U/K/W, Delete
- **Tab completion** for commands and paths (lists the choices when there's more than one)
- **500-line scrollback** with PgUp/PgDn
- **Live status bar:** current folder, uptime, heap, file count, caps lock and clock
- **Themes:** `theme ocean|deep|coral|kelp|paper|mono`
- **Full-screen editor:** `edit file` (Ctrl+S save, Ctrl+Q quit, Ctrl+F find, Ctrl+G go to line, Ctrl+K/U cut/paste, Ctrl+D duplicate)

61 commands:

| | |
|---|---|
| files | `ls cd pwd tree cat touch mkdir rm rmdir cp mv write append edit` |
| text | `echo grep wc head tail sort uniq rev upper lower seq hexdump tee yes calc` |
| shell | `help clear history alias unalias env export set unset type source . sleep time watch true false exit` |
| look | `theme color colors krillfetch neofetch swim fact krillsay` |
| system | `uptime date mem reboot halt panic` |

Try: `cat facts.txt | grep -i whale`, `sort -r facts.txt > s.txt && cat s.txt`, `watch -n 1 date`, `scripts/hello.ksh`.

## Kernel
- Multiboot kernel: GDT, IDT, remapped PIC, exception handler with a panic screen
- PIT timer at 100 Hz, CMOS real-time clock
- PS/2 keyboard (including arrows, Home/End, PgUp/PgDn, Delete), and a COM1 serial console that understands ANSI keys
- VGA text mode with 16 background colors (blink disabled), a scrolling region and scrollback
- Heap with first-fit allocation and coalescing (`kmalloc`, `krealloc`, `kfree`)
- **krillfs:** an in-memory directory tree (256 nodes)

## Install (Arch / Omarchy)
```sh
git clone https://github.com/DevBWMC/krill-os && cd krill-os/packaging/aur
makepkg -si          # installs the "Krill OS" app with its launcher icon
```

## Build & run
Needs `gcc` (with 32-bit support), `ld`, `make`, and QEMU (`sudo pacman -S qemu-system-x86 qemu-ui-gtk`).

```sh
make            # -> build/krill.elf
make run        # boots in a QEMU window
make run-term   # boots inside your terminal over serial (ctrl+a then x to quit)
```

## Layout
| File | What |
|---|---|
| `src/boot.S` | multiboot header, stack, GDT/IDT loading, interrupt stubs |
| `src/kernel.c` | `kmain`: brings everything up and starts the shell |
| `src/cpu.c` | GDT, IDT, PIC, exception/IRQ dispatch, panic screen |
| `src/vga.c` / `serial.c` | screen (scroll region, scrollback), serial mirror |
| `src/keyboard.c` / `timer.c` | input, ticks, sleep, RTC |
| `src/mem.c` / `fs.c` | heap and krillfs |
| `src/shell.c` | ksh: parser, pipelines, expansion, line editor, completion, status bar |
| `src/cmds.c` | all built-in commands |
| `src/editor.c` | kedit, the full-screen editor |
