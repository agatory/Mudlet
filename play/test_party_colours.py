"""Loopback ANSI rendering through a terminal and redirected output."""

from contextlib import ExitStack
from pathlib import Path
import os
import pty
import selectors
import shutil
import socket
import subprocess
import tempfile
import time

from test_party import BINARY, ROLES, ROOT


WIRE = (
    "MUD \x1b[31;44m기본\x1b[0;91;104m밝음\x1b[0;38;5;202;48;5;22m팔레트"
    "\x1b[0;38;2;12;34;56;48;2;10;20;30m직접"
    "\x1b[0;1;3;4;9;53m강조\x1b[0m 끝\r\n\x1b[35mTAIL\r\n\x1b[0mNEXT\r\n"
).encode("cp949")

SCRIPT = r"""
return function(scope, party)
  registerNamedRegexTrigger(scope, "colour-fixture", [[^MUD 기본밝음팔레트직접강조 끝$]], function()
    echo("plain-trigger-ok\n")
  end)
end
"""


def probe(policy="auto", *, terminal=False, colorterm="", no_color=False):
    with ExitStack() as stack:
        work = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        shutil.copytree(ROOT / "play/lua", work / "play/lua")
        (work / "play/lua/party/main.lua").write_text(SCRIPT, encoding="utf-8")
        server = stack.enter_context(socket.socket())
        server.bind(("127.0.0.1", 0))
        server.listen(len(ROLES))
        server.settimeout(12)
        if terminal:
            master, slave = pty.openpty()
            stack.callback(os.close, master)
            stack.callback(os.close, slave)
        else:
            slave = subprocess.PIPE
        env = dict(os.environ, TERM="xterm-256color", COLORTERM=colorterm)
        env.pop("NO_COLOR", None)
        if no_color:
            env["NO_COLOR"] = "1"
        proc = stack.enter_context(subprocess.Popen([
            str(BINARY), "--config-dir", str(work / "config"),
            "--host", "127.0.0.1", "--port", str(server.getsockname()[1]),
            "--color", policy,
        ], cwd=work, stdin=subprocess.PIPE, stdout=slave, stderr=subprocess.DEVNULL, env=env))
        stack.callback(lambda: proc.kill() if proc.poll() is None else None)
        peers = [stack.enter_context(server.accept()[0]) for _ in ROLES]
        output = master if terminal else proc.stdout.fileno()
        seen = bytearray()

        def expect(marker):
            deadline = time.monotonic() + 12
            with selectors.DefaultSelector() as selector:
                selector.register(output, selectors.EVENT_READ)
                while marker not in seen:
                    if not selector.select(max(0, deadline - time.monotonic())):
                        break
                    chunk = os.read(output, 65536)
                    if not chunk:
                        break
                    seen.extend(chunk)
            assert marker in seen, (marker, bytes(seen[-1800:]))

        proc.stdin.write(b":view tank\n")
        proc.stdin.flush()
        expect(b"Viewing: tank")
        for peer in peers:
            peer.sendall(WIRE)
        expect(b"[tank] plain-trigger-ok")
        expect(b"[tank] NEXT")
        proc.stdin.write(b":quit\n")
        proc.stdin.flush()
        assert proc.wait(timeout=12) == 0
        return bytes(seen).replace(b"\r\n", b"\n")


def verify():
    rgb = probe(terminal=True, colorterm="truecolor")
    assert (
        "[tank] MUD \x1b[0;38;2;128;0;0;48;2;0;0;128m기본"
        "\x1b[0;38;2;255;0;0;48;2;0;0;255m밝음"
        "\x1b[0;38;2;255;95;0;48;2;0;95;0m팔레트"
        "\x1b[0;38;2;12;34;56;48;2;10;20;30m직접"
        "\x1b[0;1;3;4;9;53m강조\x1b[0m 끝\n"
    ).encode() in rgb, rgb[-1800:]
    assert b"mTAIL\x1b[0m\n[tank] NEXT" in rgb, rgb[-1800:]

    indexed = probe("always")
    assert ";38;5;202;48;5;22m팔레트".encode() in indexed, indexed[-1800:]
    assert ";38;5;235;48;5;233m직접".encode() in indexed, indexed[-1800:]
    assert b"\x1b[0;1;3;4;9;53m" in indexed

    plain = "[tank] MUD 기본밝음팔레트직접강조 끝\n".encode()
    for output in (probe(), probe(terminal=True, no_color=True), probe("never", terminal=True, colorterm="truecolor")):
        assert plain in output and b"\x1b[" not in output, output[-1800:]
    print("Party terminal: ANSI/bright/background/256/RGB, styles, line reset and plain Lua triggers OK")


if __name__ == "__main__":
    verify()
