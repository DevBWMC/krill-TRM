#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.10"
# dependencies = ["anthropic"]
# ///
"""claude-bridge: connects Krill OS's COM2 port to the Claude API.

Krill has no network stack, so the `claude` command in the kernel talks to this
script over a serial port that QEMU exposes as a unix socket. Claude can also
act in Krill: the bridge asks the kernel to run shell commands and write files,
and the kernel asks the user before each one. Run it with `make run`, which
starts QEMU and this bridge together.

Credentials: `ant auth login`, or set ANTHROPIC_API_KEY.
Protocol: see the comment at the top of src/claude.c.
"""

import json
import re
import socket
import sys
import threading
import time
import unicodedata

import anthropic

MODEL = "claude-opus-5-5"
SOH, EOT, ACK, NAK, CAN, RS = b"\x01", b"\x04", b"\x06", b"\x15", b"\x18", "\x1e"

SYSTEM_PROMPT = """You are Claude, and you live inside Krill OS, a tiny hobby operating \
system for 32-bit x86 (C and assembly, booted by QEMU). The user reaches you from Krill's shell, \
ksh, by typing `? question`, `claude question`, or `claude` for a chat. You share the terminal \
with them: you can run commands in their shell session and write files, and they approve each \
action. Use that when it helps (look around with ls, cat and tree before guessing; make the files \
they ask for), and just answer when it doesn't.

Your replies appear on an 80x25 VGA text screen that shows only plain ASCII: no markdown \
rendering, no tables, no emoji. Write plain text; use short paragraphs, simple "-" lists and \
indented code. Keep answers short, since the screen is small. Each question starts with a \
[cwd: ...] line giving the shell's current directory.

About Krill: the shell supports pipes, redirects (> >> <), && || ;, $VARS, quotes, globs, \
aliases, scripts (.ksh files, run with ./name.ksh or source), history (Ctrl+R) and Tab \
completion. The filesystem, krillfs, lives in RAM and is lost on reboot; home is /reef. Commands: \
ls cd pwd tree cat touch mkdir rm rmdir cp mv write append edit echo grep wc head tail sort uniq \
rev upper lower seq hexdump tee calc help clear history alias unalias env export set unset type \
source sleep time watch true false theme color colors krillfetch swim fact krillsay uptime date \
mem reboot halt panic, and claude (you). `help <command>` shows usage. There is no network, no \
compiler and no package manager. Text piped into `claude` arrives after a "--- piped input ---" \
line."""

TOOLS = [
    {
        "name": "run_command",
        "description": "Run one command line in the user's Krill shell (ksh) and get back its "
        "output (stdout and stderr together), exit status and the current directory afterwards. "
        "It runs in the user's own session, so cd, variables and aliases persist. The user "
        "approves each command, and may decline. Pipes, redirects, && and ; work. Don't run "
        "interactive or endless programs (edit, swim, watch, yes, claude): they are refused. "
        "Ask before destructive ones like rm -r, reboot or halt.",
        "eager_input_streaming": True,
        "input_schema": {
            "type": "object",
            "properties": {"command": {"type": "string", "description": "a single ksh line"}},
            "required": ["command"],
        },
    },
    {
        "name": "write_file",
        "description": "Create or overwrite a text file in krillfs with the given content. Use it "
        "for anything longer than one line (ksh's write command only takes one line). Relative "
        "paths start at the shell's current directory. ASCII only. The user approves each write.",
        "eager_input_streaming": True,
        "input_schema": {
            "type": "object",
            "properties": {"path": {"type": "string"}, "content": {"type": "string"}},
            "required": ["path", "content"],
        },
    },
]

# characters VGA can't show -> ASCII stand-ins
REPLACE = {
    "‘": "'", "’": "'", "“": '"', "”": '"', "–": "-", "—": "-",
    "…": "...", "•": "-", "→": "->", "←": "<-", " ": " ", "−": "-",
    "×": "x", "≤": "<=", "≥": ">=", "≠": "!=", "✓": "v", "✗": "x",
}


def to_ascii(text: str) -> str:
    text = "".join(REPLACE.get(ch, ch) for ch in text)
    text = unicodedata.normalize("NFKD", text)
    text = text.encode("ascii", "ignore").decode()
    # control bytes are protocol markers on the wire; keep only newline and tab
    return "".join(ch for ch in text if (" " <= ch < "\x7f") or ch in "\n\t")


class Plain:
    """Strips light markdown from a text stream, line by line."""

    def __init__(self):
        self.buf = ""
        self.in_code = False

    def feed(self, text: str) -> str:
        self.buf += text
        out = []
        while "\n" in self.buf:
            line, self.buf = self.buf.split("\n", 1)
            line = self.line(line)
            if line is not None:
                out.append(line + "\n")
        return "".join(out)

    def flush(self) -> str:
        rest, self.buf = self.buf, ""
        return (self.line(rest) or "") if rest else ""

    def line(self, line: str) -> str | None:
        if line.strip().startswith("```"):
            self.in_code = not self.in_code
            return None
        if self.in_code:
            return "    " + line
        line = re.sub(r"^#{1,6}\s+", "", line)
        line = re.sub(r"\*\*(.+?)\*\*|__(.+?)__", lambda m: m.group(1) or m.group(2), line)
        line = re.sub(r"`([^`]+)`", r"\1", line)
        line = re.sub(r"^(\s*)[*+] ", r"\1- ", line)
        return line


class Bridge:
    def __init__(self, sock: socket.socket):
        self.sock = sock
        self.client = anthropic.Anthropic()
        self.messages = []
        self.cancel = threading.Event()
        self.frames = []
        self.cv = threading.Condition()
        self.closed = False

    def send(self, data: bytes) -> None:
        self.sock.sendall(data)

    def reader(self) -> None:
        """Splits the byte stream into frames; CAN is handled at once."""
        cur = bytearray()
        while True:
            try:
                data = self.sock.recv(4096)
            except OSError:
                data = b""
            if not data:
                break
            for b in data:
                if b == CAN[0]:
                    self.cancel.set()
                elif b == EOT[0]:
                    with self.cv:
                        self.frames.append(bytes(cur))
                        self.cv.notify()
                    cur.clear()
                else:
                    cur.append(b)
        with self.cv:
            self.closed = True
            self.cv.notify()

    def run(self) -> None:
        threading.Thread(target=self.reader, daemon=True).start()
        self.send(ACK)  # lets Krill's status bar show that Claude is here
        while True:
            frame = self.next_frame()
            if frame is None:
                return
            if not frame:
                continue
            kind, body = chr(frame[0]), frame[1:].decode("latin-1")
            if kind == "P":
                self.send(ACK)
            elif kind == "N":
                self.messages.clear()
                log("new conversation")
            elif kind == "Q":
                cwd, _, question = body.partition(RS)
                self.answer(cwd, question)

    def next_frame(self) -> bytes | None:
        with self.cv:
            while not self.frames and not self.closed:
                self.cv.wait()
            return self.frames.pop(0) if self.frames else None

    def answer(self, cwd: str, question: str) -> None:
        self.cancel.clear()
        log(f"> {question[:70]!r}")
        start = len(self.messages)
        self.messages.append({"role": "user", "content": f"[cwd: {cwd}]\n{question}"})
        json_retries = 0
        try:
            while True:
                plain = Plain()
                try:
                    with self.client.beta.messages.stream(
                        model=MODEL,
                        max_tokens=16000,
                        system=SYSTEM_PROMPT,
                        tools=TOOLS,
                        output_config={"effort": "medium"},
                        betas=["server-side-fallback-2026-07-01"],
                        fallbacks="default",  # if the model declines, another takes over
                        messages=self.messages,
                    ) as stream:
                        for event in stream:
                            if self.cancel.is_set():
                                break
                            if event.type == "text":
                                self.send(to_ascii(plain.feed(event.text)).encode())
                        if self.cancel.is_set():
                            return self.stop(start, "cancelled")
                        self.send(to_ascii(plain.flush()).encode())
                        response = stream.get_final_message()
                    json_retries = 0
                except ValueError:
                    # a tool input the SDK couldn't parse at all: re-issue the turn
                    json_retries += 1
                    if json_retries > 2:
                        raise
                    continue

                if response.stop_reason == "refusal":
                    del self.messages[start:]
                    self.send(NAK + b"Claude declined to answer that." + EOT)
                    return
                self.messages.append({"role": "assistant", "content": response.content})
                tool_uses = [b for b in response.content if b.type == "tool_use"]
                if not tool_uses:
                    self.send(EOT)
                    return
                if response.stop_reason == "max_tokens":
                    return self.fail_turn(start, "the answer ran out of room.")

                results = []
                for block in tool_uses:
                    results.append(self.run_tool(block))
                    if self.cancel.is_set():
                        return self.stop(start, "cancelled during a tool")
                self.messages.append({"role": "user", "content": results})
        except (BrokenPipeError, ConnectionResetError):
            raise
        except (anthropic.AuthenticationError, TypeError):
            # the SDK raises TypeError when no credential is configured at all
            self.fail_turn(start, "no Claude credentials on the host. Run `ant auth login` or set ANTHROPIC_API_KEY.")
        except anthropic.RateLimitError:
            self.fail_turn(start, "rate limited - try again in a moment.")
        except anthropic.APIStatusError as e:
            self.fail_turn(start, f"API error {e.status_code}: {e.message}")
        except anthropic.APIConnectionError:
            self.fail_turn(start, "the host can't reach the Claude API.")
        except Exception as e:  # keep the bridge alive for the next question
            self.fail_turn(start, f"bridge error: {e}")

    def run_tool(self, block) -> dict:
        args = block.input if isinstance(block.input, dict) else {}
        result = {"type": "tool_result", "tool_use_id": block.id}
        if block.name == "run_command" and isinstance(args.get("command"), str):
            command = args["command"].strip()
            if not command or "\n" in command:
                return result | {"is_error": True, "content": "give exactly one non-empty line; join commands with ; or &&"}
            log(f"run {command!r}")
            reply = self.request(b"R" + to_ascii(command).encode())
        elif block.name == "write_file" and isinstance(args.get("path"), str) and isinstance(args.get("content"), str):
            log(f"write {args['path']!r} ({len(args['content'])} chars)")
            reply = self.request(b"W" + to_ascii(args["path"]).encode() + RS.encode() + to_ascii(args["content"]).encode())
        else:
            return result | {"is_error": True, "content": "invalid input: " + json.dumps(block.input)}

        if reply is None or reply[:1] != b"O":
            return result | {"is_error": True, "content": "The user declined this action."}
        status, cwd, output = (reply[1:].decode("latin-1").split(RS, 2) + ["", ""])[:3]
        return result | {
            "is_error": status != "0",
            "content": f"exit status {status}, cwd now {cwd}\n{output}" if output else f"exit status {status}, cwd now {cwd}",
        }

    def request(self, payload: bytes) -> bytes | None:
        """Asks Krill to do something and waits for its O (done) or D (declined) frame."""
        self.send(SOH + payload + EOT)
        while True:
            frame = self.next_frame()
            if frame is None:
                raise ConnectionResetError
            if frame[:1] in (b"O", b"D"):
                return frame
            if frame[:1] == b"P":
                self.send(ACK)

    def stop(self, start: int, why: str) -> None:
        del self.messages[start:]  # forget the interrupted exchange
        self.send(EOT)
        log(why)

    def fail_turn(self, start: int, msg: str) -> None:
        log(msg)
        del self.messages[start:]
        self.send(NAK + to_ascii(msg).encode() + EOT)


def log(msg: str) -> None:
    print(f"[claude-bridge] {msg}", file=sys.stderr, flush=True)


def main() -> None:
    path = sys.argv[1] if len(sys.argv) > 1 else "/tmp/krill-claude.sock"
    # QEMU owns the socket; wait for it to come up
    for _ in range(300):
        try:
            sock = socket.socket(socket.AF_UNIX)
            sock.connect(path)
            break
        except OSError:
            sock.close()
            time.sleep(0.1)
    else:
        log(f"couldn't connect to {path}")
        sys.exit(1)
    log(f"connected to {path}")
    try:
        Bridge(sock).run()
    except (BrokenPipeError, ConnectionResetError):
        pass
    log("Krill went away; bye")


if __name__ == "__main__":
    main()
