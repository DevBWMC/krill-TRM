#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.10"
# dependencies = ["anthropic"]
# ///
"""claude-bridge: connects Krill OS's COM2 port to the Claude API.

Krill has no network stack, so the `claude` command in the kernel talks to this
script over a serial port that QEMU exposes as a unix socket. Two ways to pay for Claude:
- an API key (`claude login <key>` in Krill), used here with the Claude API;
- your Claude subscription (`claude login subscription`): the bridge runs your own,
  unmodified Claude Code (`claude -p`), which signs in with your /login. The bridge
  never reads or stores that login; Krill's tools reach Claude Code through
  tools/krill-mcp.py.

Claude can also
act in Krill: the bridge asks the kernel to run shell commands and write files,
and the kernel asks the user before each one. Run it with `make run`, which
starts QEMU and this bridge together.

Credentials: log in from Krill with `claude login` (an API key, or your Claude
subscription through Claude Code on the host).
Protocol: see the comment at the top of src/claude.c.
"""

import json
import os
import re
import shutil
import subprocess
import tempfile
import socket
import sys
import threading
import time
import unicodedata
import uuid
from pathlib import Path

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


def key_file() -> Path:
    """Where `claude login <key>` keeps the key: on the host, readable only by its owner."""
    config = os.environ.get("XDG_CONFIG_HOME") or str(Path.home() / ".config")
    return Path(config) / "krill-os" / "api-key"


def saved_key() -> str | None:
    try:
        return key_file().read_text().strip() or None
    except OSError:
        return None


def save_key(key: str) -> None:
    path = key_file()
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        f.write(key + "\n")
    os.chmod(path, 0o600)


def mode_file() -> Path:
    """Present (containing "subscription") when Krill should use the Claude subscription."""
    return key_file().with_name("mode")


def use_subscription() -> bool:
    try:
        return mode_file().read_text().strip() == "subscription"
    except OSError:
        return False


def set_subscription(on: bool) -> None:
    if on:
        mode_file().parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        mode_file().write_text("subscription\n")
    else:
        mode_file().unlink(missing_ok=True)


MCP_SCRIPT = str(Path(__file__).resolve().with_name("krill-mcp.py"))


def claude_code_env() -> dict:
    """Environment for Claude Code: without API credentials, which would win over
    the subscription login, and without the marker of an enclosing Claude Code."""
    env = dict(os.environ)
    for name in ("ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN", "CLAUDECODE"):
        env.pop(name, None)
    return env


def claude_code_auth() -> dict | None:
    """What `claude auth status` says, or None if Claude Code isn't installed."""
    exe = shutil.which("claude")
    if not exe:
        return None
    try:
        out = subprocess.run([exe, "auth", "status", "--json"], env=claude_code_env(),
                             capture_output=True, text=True, timeout=30)
        return json.loads(out.stdout)
    except (OSError, ValueError, subprocess.TimeoutExpired):
        return {"loggedIn": False}


def make_client() -> anthropic.Anthropic:
    """A key saved with `claude login` wins; otherwise the host's own credentials
    (ANTHROPIC_API_KEY, or an `ant auth login` sign-in)."""
    key = saved_key()
    return anthropic.Anthropic(api_key=key) if key else anthropic.Anthropic()


class Bridge:
    def __init__(self, sock: socket.socket):
        self.sock = sock
        self.client = make_client()
        self.messages = []
        self.cancel = threading.Event()
        self.frames = []
        self.cv = threading.Condition()
        self.closed = False
        self.lock = threading.RLock()     # one writer at a time on the Krill socket
        self.plain = None                 # the answer being streamed, in subscription mode
        self.session_id = str(uuid.uuid4())
        self.session_started = False
        self.tool_path = os.path.join(tempfile.mkdtemp(prefix="krill-tools-"), "tools.sock")
        threading.Thread(target=self.tool_server, daemon=True).start()

    def send(self, data: bytes) -> None:
        with self.lock:
            self.sock.sendall(data)

    def usage_start(self) -> None:
        self.tok_in = self.tok_out = 0

    def usage_add(self, u) -> None:
        """Adds one model call's usage and tells Krill: SOH T in out context EOT."""
        get = (lambda k: u.get(k)) if isinstance(u, dict) else (lambda k: getattr(u, k, None))
        cin = sum(get(k) or 0 for k in ("input_tokens", "cache_read_input_tokens", "cache_creation_input_tokens"))
        out = get("output_tokens") or 0
        self.tok_in += cin
        self.tok_out += out
        self.send(SOH + f"T{self.tok_in} {self.tok_out} {cin + out}".encode() + EOT)

    def tool_server(self) -> None:
        """Local socket where krill-mcp.py hands over Claude Code's tool calls."""
        srv = socket.socket(socket.AF_UNIX)
        srv.bind(self.tool_path)
        os.chmod(self.tool_path, 0o600)
        srv.listen()
        while True:
            conn, _ = srv.accept()
            threading.Thread(target=self.tool_conn, args=(conn,), daemon=True).start()

    def tool_conn(self, conn: socket.socket) -> None:
        with conn:
            data = b""
            while not data.endswith(b"\n"):
                chunk = conn.recv(65536)
                if not chunk:
                    return
                data += chunk
            req = json.loads(data)
            if req.get("list"):
                out = {"tools": [{"name": t["name"], "description": t["description"],
                                  "inputSchema": t["input_schema"]} for t in TOOLS]}
            else:
                with self.lock:  # text Claude wrote before the call goes out first
                    if self.plain:
                        self.sock.sendall(to_ascii(self.plain.flush()).encode())
                text, is_error = self.tool_text(req.get("name"), req.get("arguments") or {})
                out = {"text": text, "is_error": is_error}
            conn.sendall(json.dumps(out).encode() + b"\n")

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
                self.session_id, self.session_started = str(uuid.uuid4()), False
                log("new conversation")
            elif kind == "L":
                self.login_key(body.strip())
            elif kind == "U":
                self.login_subscription()
            elif kind == "X":
                self.logout()
            elif kind == "S":
                self.status()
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
        if use_subscription():
            self.usage_start()
            return self.answer_subscription(f"[cwd: {cwd}]\n{question}")
        start = len(self.messages)
        self.usage_start()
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

                self.usage_add(response.usage)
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
            self.fail_turn(start, "not logged in. Run `claude login` (an API key, or Enter for your subscription).")
        except anthropic.RateLimitError:
            self.fail_turn(start, "rate limited - try again in a moment.")
        except anthropic.APIStatusError as e:
            self.fail_turn(start, f"API error {e.status_code}: {e.message}")
        except anthropic.APIConnectionError:
            self.fail_turn(start, "the host can't reach the Claude API.")
        except Exception as e:  # keep the bridge alive for the next question
            self.fail_turn(start, f"bridge error: {e}")

    def answer_subscription(self, prompt: str, retry: bool = True) -> None:
        """One turn through the user's own Claude Code, which uses their /login."""
        exe = shutil.which("claude")
        if not exe:
            return self.reply("Claude Code isn't installed on the host, so Krill can't use your\n"
                              "subscription. Install it, or log in with an API key: claude login <key>", ok=False)
        workdir = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "krill-os" / "claude"
        workdir.mkdir(parents=True, exist_ok=True)
        mcp = {"mcpServers": {"krill": {"type": "stdio", "command": sys.executable,
                                        "args": [MCP_SCRIPT, self.tool_path]}}}
        args = [exe, "-p", "--output-format", "stream-json", "--verbose", "--include-partial-messages",
                "--model", "opus", "--system-prompt", SYSTEM_PROMPT,
                "--tools", "",                 # no Claude Code tools on the host: only Krill's
                "--setting-sources", "",       # nor the user's hooks, plugins and settings
                "--strict-mcp-config", "--mcp-config", json.dumps(mcp),
                "--allowedTools", "mcp__krill__run_command,mcp__krill__write_file"]  # Krill asks instead
        args += ["--resume", self.session_id] if self.session_started else ["--session-id", self.session_id]
        err = tempfile.TemporaryFile(mode="w+")
        proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=err,
                                text=True, cwd=workdir, env=claude_code_env())
        proc.stdin.write(prompt)
        proc.stdin.close()

        def watch():  # Ctrl+C in Krill stops Claude Code
            while proc.poll() is None:
                if self.cancel.wait(0.2):
                    proc.terminate()
                    return
        threading.Thread(target=watch, daemon=True).start()

        self.plain, result = Plain(), None
        for line in proc.stdout:
            try:
                msg = json.loads(line)
            except ValueError:
                continue
            if msg.get("type") == "system" and msg.get("subtype") == "init":
                self.session_started = True
            elif msg.get("type") == "stream_event":
                ev = msg.get("event", {})
                delta = ev.get("delta", {})
                if ev.get("type") == "content_block_delta" and delta.get("type") == "text_delta":
                    with self.lock:
                        self.sock.sendall(to_ascii(self.plain.feed(delta["text"])).encode())
                elif ev.get("type") == "message_delta" and ev.get("usage"):
                    self.usage_add(ev["usage"])   # one model call finished
            elif msg.get("type") == "result":
                result = msg
        proc.wait()
        with self.lock:
            self.sock.sendall(to_ascii(self.plain.flush()).encode())
            self.plain = None
        if self.cancel.is_set():
            self.send(EOT)
            return log("cancelled")
        if result and not result.get("is_error") and result.get("subtype") == "success":
            return self.send(EOT)

        err.seek(0)
        why = (result or {}).get("result") or " ".join((result or {}).get("errors") or []) or err.read().strip()
        log(f"claude code failed: {why[:200]}")
        if retry and "no conversation found" in why.lower():
            self.session_id, self.session_started = str(uuid.uuid4()), False
            return self.answer_subscription(prompt, retry=False)
        if "login" in why.lower() or "auth" in why.lower():
            why = "Claude Code on the host isn't logged in. Run `claude` there and use /login."
        self.reply(why.splitlines()[-1][:300] if why else "Claude Code stopped without an answer.", ok=False)

    # ---- account: claude login / logout / status ----

    def check(self, client: anthropic.Anthropic) -> str | None:
        """None if the credential works, else why not. Reading a model's details is free."""
        try:
            client.models.retrieve(MODEL)
            return None
        except TypeError:
            return "no credential found"
        except anthropic.AuthenticationError:
            return "the API didn't accept it"
        except anthropic.PermissionDeniedError:
            return "that account can't use " + MODEL
        except anthropic.APIStatusError as e:
            return f"API error {e.status_code}: {e.message}"
        except anthropic.APIConnectionError:
            return "the host can't reach the Claude API"

    def reply(self, text: str, ok: bool = True) -> None:
        self.send((b"" if ok else NAK) + to_ascii(text).encode() + EOT)

    def login_key(self, key: str) -> None:
        log("login with an API key")
        if not key or " " in key:
            return self.reply("that doesn't look like an API key.", ok=False)
        client = anthropic.Anthropic(api_key=key)
        why = self.check(client)
        if why:
            return self.reply(f"login failed: {why}. Nothing was saved.", ok=False)
        save_key(key)
        set_subscription(False)
        self.client = client
        self.reply(f"Logged in. The key (...{key[-4:]}) is saved on the host in {key_file()},\n"
                   "readable only by you. `claude logout` removes it.")

    def login_subscription(self) -> None:
        """Use the Claude subscription that Claude Code on the host is logged in with.
        The login itself is Claude Code's (its /login); Krill only asks if there is one."""
        log("login with the Claude subscription")
        auth = claude_code_auth()
        if auth is None:
            return self.reply("Claude Code isn't installed on the host. Install it and log in there\n"
                              "with /login, then run claude login subscription again.", ok=False)
        if not auth.get("loggedIn"):
            return self.reply("Claude Code on the host isn't logged in. Run `claude` there and use\n"
                              "/login, then run claude login subscription again.", ok=False)
        set_subscription(True)
        self.session_id, self.session_started = str(uuid.uuid4()), False
        who = auth.get("email") or "your account"
        how = "your Claude subscription" if auth.get("authMethod") == "claude.ai" else "Claude Code's login"
        self.reply(f"Using {how} ({who}) through Claude Code on the host.\n"
                   "`claude logout` switches it off; Claude Code itself stays logged in.")

    def logout(self) -> None:
        had_key, had_sub = saved_key(), use_subscription()
        key_file().unlink(missing_ok=True)
        set_subscription(False)
        self.client = make_client()
        log("logged out")
        if had_key or had_sub:
            gone = "Krill's saved key is gone" if had_key else "Krill stopped using your subscription"
            return self.reply(f"Logged out: {gone}. (Logins on the host itself, like Claude Code's,\n"
                              "are left alone.)")
        self.reply("Krill wasn't logged in. (Logins on the host itself are left alone.)")

    def status(self) -> None:
        if use_subscription():
            auth = claude_code_auth()
            if not auth or not auth.get("loggedIn"):
                return self.reply("Set to use your Claude subscription, but Claude Code on the host isn't\n"
                                  "logged in. Run `claude` there and use /login.", ok=False)
            how = "your Claude subscription" if auth.get("authMethod") == "claude.ai" else "Claude Code's login"
            return self.reply(f"Using {how} ({auth.get('email') or 'logged in'}) through Claude Code.")
        key = saved_key()
        if key:
            source = f"a key saved with claude login (...{key[-4:]})"
        elif os.environ.get("ANTHROPIC_API_KEY"):
            source = "ANTHROPIC_API_KEY on the host"
        else:
            source = "nothing"
        why = self.check(self.client) if source != "nothing" else "not logged in"
        if why:
            return self.reply(f"Credentials: {source}. Not working: {why}.\nRun `claude login` to log in.", ok=False)
        self.reply(f"Logged in with {source}. Model: {MODEL}.")

    def run_tool(self, block) -> dict:
        text, is_error = self.tool_text(block.name, block.input)
        return {"type": "tool_result", "tool_use_id": block.id, "content": text, "is_error": is_error}

    def tool_text(self, name: str, args) -> tuple[str, bool]:
        """Carries out one tool call in Krill; returns (result text, is_error)."""
        if not isinstance(args, dict):
            args = {}
        if name == "run_command" and isinstance(args.get("command"), str):
            command = args["command"].strip()
            if not command or "\n" in command:
                return "give exactly one non-empty line; join commands with ; or &&", True
            log(f"run {command!r}")
            reply = self.request(b"R" + to_ascii(command).encode())
        elif name == "write_file" and isinstance(args.get("path"), str) and isinstance(args.get("content"), str):
            log(f"write {args['path']!r} ({len(args['content'])} chars)")
            reply = self.request(b"W" + to_ascii(args["path"]).encode() + RS.encode() + to_ascii(args["content"]).encode())
        else:
            return "invalid input: " + json.dumps(args), True
        if reply is None or reply[:1] != b"O":
            return "The user declined this action.", True
        status, cwd, output = (reply[1:].decode("latin-1").split(RS, 2) + ["", ""])[:3]
        head = f"exit status {status}, cwd now {cwd}"
        return (f"{head}\n{output}" if output else head), status != "0"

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
