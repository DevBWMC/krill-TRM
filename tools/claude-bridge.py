#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.10"
# dependencies = ["anthropic"]
# ///
"""claude-bridge: connects Krill OS's COM2 port to the Claude API.

Krill has no network stack, so the `claude` command in the kernel talks to this
script over a serial port that QEMU exposes as a unix socket. Run it with
`make run-claude`, which starts QEMU and this bridge together.

Credentials: `ant auth login`, or set ANTHROPIC_API_KEY.
Protocol: see the comment at the top of src/claude.c.
"""

import re
import socket
import sys
import threading
import time
import unicodedata

import anthropic

MODEL = "claude-opus-5-5"
EOT, ACK, NAK, CAN = b"\x04", b"\x06", b"\x15", b"\x18"

SYSTEM_PROMPT = """You are Claude, running as the `claude` command inside Krill OS, a tiny \
hobby operating system for 32-bit x86 (C and assembly, booted by QEMU). The user is typing at \
Krill's shell, ksh. Your replies appear on an 80x25 VGA text screen that can show only plain \
ASCII: no markdown rendering, no tables, no emoji. Write plain text; use short paragraphs, \
simple "-" lists and indented code. Keep answers short, since the screen is small.

About Krill, in case the user asks: the shell supports pipes, redirects (> >> <), && || ;, \
$VARS, quotes, globs, aliases, scripts, history (Ctrl+R) and Tab completion. The filesystem, \
krillfs, lives in RAM and is lost on reboot. Commands include ls cd pwd tree cat touch mkdir rm \
cp mv write append edit echo grep wc head tail sort uniq rev upper lower seq hexdump tee calc \
help history alias env export type source sleep time watch theme color krillfetch swim fact \
krillsay uptime date mem reboot halt, and claude (you). Text piped into `claude` arrives after \
a "--- piped input ---" line. You can't run commands yourself; suggest them for the user to type."""

# characters VGA can't show -> ASCII stand-ins
REPLACE = {
    "‘": "'", "’": "'", "“": '"', "”": '"', "–": "-", "—": "-",
    "…": "...", "•": "-", "→": "->", "←": "<-", " ": " ", "−": "-",
    "×": "x", "≤": "<=", "≥": ">=", "≠": "!=", "✓": "v", "✗": "x",
}


def to_ascii(text: str) -> str:
    text = "".join(REPLACE.get(ch, ch) for ch in text)
    text = unicodedata.normalize("NFKD", text)
    return text.encode("ascii", "ignore").decode()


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
        while True:
            with self.cv:
                while not self.frames and not self.closed:
                    self.cv.wait()
                if not self.frames:
                    return
                frame = self.frames.pop(0)
            if not frame:
                continue
            kind, body = chr(frame[0]), frame[1:].decode("latin-1")
            if kind == "P":
                self.send(ACK)
            elif kind == "N":
                self.messages.clear()
                log("new conversation")
            elif kind == "Q":
                self.answer(body)

    def answer(self, question: str) -> None:
        self.cancel.clear()
        log(f"> {question[:70]!r}")
        self.messages.append({"role": "user", "content": question})
        plain = Plain()
        try:
            with self.client.beta.messages.stream(
                model=MODEL,
                max_tokens=16000,
                system=SYSTEM_PROMPT,
                output_config={"effort": "low"},  # chat speed; raise for harder questions
                betas=["server-side-fallback-2026-07-01"],
                fallbacks="default",  # if the model declines, another takes over
                messages=self.messages,
            ) as stream:
                for text in stream.text_stream:
                    if self.cancel.is_set():
                        break
                    self.send(to_ascii(plain.feed(text)).encode())
                if self.cancel.is_set():
                    self.messages.pop()  # forget the cancelled question
                    self.send(EOT)
                    log("cancelled")
                    return
                self.send(to_ascii(plain.flush()).encode())
                response = stream.get_final_message()
            if response.stop_reason == "refusal":
                self.messages.pop()
                self.send(NAK + b"Claude declined to answer that.")
            else:
                self.messages.append({"role": "assistant", "content": response.content})
            self.send(EOT)
        except (anthropic.AuthenticationError, TypeError):
            # the SDK raises TypeError when no credential is configured at all
            self.fail("no Claude credentials on the host. Run `ant auth login` or set ANTHROPIC_API_KEY.")
        except anthropic.RateLimitError:
            self.fail("rate limited - try again in a moment.")
        except anthropic.APIStatusError as e:
            self.fail(f"API error {e.status_code}: {e.message}")
        except anthropic.APIConnectionError:
            self.fail("the host can't reach the Claude API.")
        except (BrokenPipeError, ConnectionResetError):
            raise
        except Exception as e:  # keep the bridge alive for the next question
            self.fail(f"bridge error: {e}")

    def fail(self, msg: str) -> None:
        log(msg)
        if self.messages and self.messages[-1]["role"] == "user":
            self.messages.pop()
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
