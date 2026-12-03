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

## Claude
Claude lives in Krill's terminal. Ask from any prompt with `? question`, or open a chat with `claude`. Claude answers, and it can also act in your shell. It runs commands in your session and writes files, and asks you before each one:

```
krill:~$ ? make me a script that greets me
Let me look around first.
  > run ls /reef
    allow? yes / no / always (this chat) yes
    scripts
    facts.txt
  > write greet.ksh (52 bytes)
    allow? yes / no / always (this chat) yes
Done - run it with ./greet.ksh
```

```
krill:~$ ? what's using all my heap?    # quick question (or: claude <question>)
krill:~$ cat notes.txt | claude tidy this up
krill:~$ claude                         # chat mode: /new resets, /exit or Ctrl+C leaves
krill:~$ claude -n ...                  # start a fresh conversation
```

Answers stream in as plain ASCII wrapped to the 80-column screen, and Ctrl+C stops one. The status bar shows `claude` while it's connected. "Always" lasts until you start a new conversation.

**Logging in** happens inside Krill:

```
krill:~$ claude login          # paste an API key (hidden), or press Enter for a browser sign-in
krill:~$ claude login <key>    # same, in one line (history keeps only "claude login ********")
krill:~$ claude status         # which credential is in use, and whether it works
krill:~$ claude logout         # forget the key Krill saved
```

Claude doesn't sign in with an email and password. Use an API key from [platform.claude.com/settings/keys](https://platform.claude.com/settings/keys), or the browser sign-in, which needs Anthropic's `ant` CLI on the host. The bridge checks a key with the API before saving it, then stores it on the host in `~/.config/krill-os/api-key`, readable only by you. A saved key takes priority over `ANTHROPIC_API_KEY` and `ant auth login` credentials already set up on the host.

**How it reaches Claude:** Krill has no network stack. It talks over its second serial port (COM2). QEMU exposes that port as a socket, and `tools/claude-bridge.py` on the host relays it to the Claude API (`claude-opus-5-5`). `make run` and the launcher start the bridge for you. It needs [uv](https://docs.astral.sh/uv/) on the host.

## Kernel
- Multiboot kernel: GDT, IDT, remapped PIC, exception handler with a panic screen
- PIT timer at 100 Hz, CMOS real-time clock
- PS/2 keyboard (including arrows, Home/End, PgUp/PgDn, Delete), and a COM1 serial console that understands ANSI keys
- VGA text mode with 16 background colors (blink disabled), a scrolling region and scrollback
- Heap with first-fit allocation and coalescing (`kmalloc`, `krealloc`, `kfree`)
- **krillfs:** an in-memory directory tree (256 nodes)
- COM2 with an interrupt-driven receive buffer, for the Claude bridge

## Install (Arch / Omarchy)
```sh
git clone https://github.com/DevBWMC/krill-TRM && cd krill-TRM/packaging/aur
makepkg -si          # installs the "Krill OS" app with its launcher icon
```

## Build & run
Needs `gcc` (with 32-bit support), `ld`, `make`, and QEMU (`sudo pacman -S qemu-system-x86 qemu-ui-gtk`).

```sh
make            # -> build/krill.elf
make run        # boots in a QEMU window, with Claude
make run-term   # boots inside your terminal over serial (ctrl+a then x to quit)
make run-plain  # boots without Claude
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
| `src/claude.c` | the `claude` command, tool approvals and the COM2 protocol |
| `tools/claude-bridge.py` | host side: relays COM2 to the Claude API and runs the tool loop |
