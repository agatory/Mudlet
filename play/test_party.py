"""End-to-end test with five loopback game sockets and a real terminal."""

from contextlib import ExitStack
from pathlib import Path
import os
import pty
import re
import selectors
import shutil
import socket
import subprocess
import tempfile
import time

from test_headless import receive, wait_for_echo


ROOT = Path(__file__).resolve().parents[1]
BINARY = ROOT / "build-linux-core-minimal/play/gangho-party"
ROLES = ("tank", "deal", "heal1", "heal2", "heal3")
ROLE_MARK = re.compile(rb"wire-(tank|deal|heal[123])\r?\n")

SCRIPT = r"""
return function(scope, party, alias)
  registerNamedRegexTrigger(scope, "fixture-status", [[^HP (\d+)$]], function()
    party.set("hp", tonumber(matches[2]))
  end)
  registerNamedEventHandler(scope, "fixture-watch", "gangho.state", function(_, owner, key, value)
    if key == "hp" then
      assert(party.get(owner, key) == value)
      echo("observed " .. owner .. " hp=" .. tostring(value) .. "\n")
    end
  end)
  registerNamedEventHandler(scope, "fixture-message", "gangho.event.notice", function(_, owner, value)
    echo("revision-one notice from " .. owner .. ": " .. value .. "\n")
  end)
  registerNamedTrigger(scope, "fixture-filter", "filtered-heal2", function()
    party.sendEvent("tank", "notice", "filter barrier")
  end)
  alias("^fixture-alias$", function() echo("revision-one alias\n") end)
end
"""


class Terminal:
    def __init__(self, master, proc):
        self.master = master
        self.proc = proc
        self.seen = bytearray()

    def command(self, text):
        mark = len(self.seen)
        os.write(self.master, text.encode() + b"\n")
        return mark

    def expect(self, text, mark=0):
        marker = text.encode()
        deadline = time.monotonic() + 12
        with selectors.DefaultSelector() as selector:
            selector.register(self.proc.stdout, selectors.EVENT_READ)
            while self.seen.find(marker, mark) < 0:
                if not selector.select(max(0, deadline - time.monotonic())):
                    break
                chunk = os.read(self.proc.stdout.fileno(), 65536)
                if not chunk:
                    break
                self.seen.extend(chunk)
        assert self.seen.find(marker, mark) >= 0, (text, self.seen[-2400:].decode(errors="replace"))


def identify(conn):
    seen = bytearray()
    while not (match := ROLE_MARK.search(seen)):
        chunk = conn.recv(4096)
        assert chunk, seen
        seen.extend(chunk)
    return match[1].decode()


def verify():
    with ExitStack() as stack:
        work = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        shutil.copytree(ROOT / "play/lua", work / "play/lua")
        script = work / "play/lua/party/main.lua"
        script.write_text(SCRIPT, encoding="utf-8")
        server = stack.enter_context(socket.socket())
        server.bind(("127.0.0.1", 0))
        server.listen(5)
        server.settimeout(12)
        master, slave = pty.openpty()
        stack.callback(os.close, master)
        stack.callback(os.close, slave)
        errors = stack.enter_context(tempfile.TemporaryFile())
        proc = stack.enter_context(subprocess.Popen([
            str(BINARY), "--config-dir", str(work / "config"),
            "--host", "127.0.0.1", "--port", str(server.getsockname()[1]),
        ], cwd=work, stdin=slave, stdout=subprocess.PIPE, stderr=errors))
        stack.callback(lambda: proc.kill() if proc.poll() is None else None)
        terminal = Terminal(master, proc)

        sockets = []
        for _ in ROLES:
            conn, _ = server.accept()
            conn.settimeout(12)
            sockets.append(stack.enter_context(conn))
        for role in ROLES:
            terminal.expect(f"[{role}] connected")
            terminal.command(f":send {role} wire-{role}")
        peers = {identify(conn): conn for conn in sockets}
        assert set(peers) == set(ROLES), peers.keys()
        for role, conn in peers.items():
            conn.sendall(f"room-{role} 갂뷁한\r\n".encode("cp949"))
            terminal.expect(f"[{role}] room-{role} 갂뷁한")

        mark = terminal.command(":view tank")
        terminal.expect("[party] Viewing: tank", mark)
        peers["heal2"].sendall(b"filtered-heal2\r\n")
        terminal.expect("[tank] revision-one notice from heal2: filter barrier", mark)
        peers["tank"].sendall(b"visible-tank\r\n")
        terminal.expect("[tank] visible-tank", mark)
        mark = terminal.command(":view all")
        terminal.expect("[party] Viewing: all", mark)
        assert b"filtered-heal2" not in terminal.seen

        for _ in range(2):
            mark = len(terminal.seen)
            peers["tank"].sendall(b"HP 42\r\n")
            for role in ROLES:
                terminal.expect(f"[{role}] observed tank hp=42", mark)
        terminal.command(":use deal")
        mark = terminal.command(":state tank")
        terminal.expect("[deal] state tank: connected=true hp=42", mark)

        mark = terminal.command(':event heal2 notice quote" and slash\\')
        terminal.expect('[heal2] revision-one notice from deal: quote" and slash\\', mark)
        for role in ("tank", "deal", "heal1", "heal3"):
            assert f"[{role}] revision-one notice".encode() not in terminal.seen[mark:]

        script.write_text(SCRIPT.replace("revision-one", "revision-two"), encoding="utf-8")
        mark = terminal.command(":reload heal2")
        terminal.expect("[heal2] [party] Lua loaded", mark)
        mark = terminal.command(":send heal2 fixture-alias")
        terminal.expect("[heal2] revision-two alias", mark)
        mark = terminal.command(":event heal2 notice updated")
        terminal.expect("[heal2] revision-two notice from deal: updated", mark)
        mark = terminal.command(":event heal1 notice unchanged")
        terminal.expect("[heal1] revision-one notice from deal: unchanged", mark)

        broken = SCRIPT.replace("revision-one", "failed").rsplit("end", 1)[0]
        script.write_text(broken + '  error("failed install")\nend\n', encoding="utf-8")
        mark = terminal.command(":reload heal2")
        terminal.expect("[heal2] [party] Lua load failed:", mark)
        mark = terminal.command(":send heal2 fixture-alias")
        terminal.expect("[heal2] revision-two alias", mark)
        assert b"failed alias" not in terminal.seen[mark:]

        peers["heal1"].sendall(b"\xff\xfb\x01")  # IAC WILL ECHO
        receive(peers["heal1"], b"\xff\xfd\x01")
        wait_for_echo(slave, True)
        terminal.command(":use heal1")
        wait_for_echo(slave, False)
        terminal.command("loopback-hidden")
        receive(peers["heal1"], b"loopback-hidden")
        peers["heal1"].sendall(b"\xff\xfc\x01")  # IAC WONT ECHO
        wait_for_echo(slave, True)
        terminal.command(":use deal")

        mark = terminal.command(":disconnect tank")
        terminal.expect("[tank] offline", mark)
        mark = terminal.command(":state tank")
        terminal.expect("[deal] state tank: connected=false\n", mark)
        terminal.command(":send heal3 still-connected")
        receive(peers["heal3"], b"still-connected")
        mark = terminal.command(":connect tank")
        tank, _ = server.accept()
        tank.settimeout(12)
        stack.enter_context(tank)
        terminal.expect("[tank] connected", mark)
        terminal.command(":send tank reconnected")
        receive(tank, b"reconnected")
        terminal.command(":quit")
        assert proc.wait(timeout=12) == 0
        remaining, _ = proc.communicate()
        errors.seek(0)
        assert b"loopback-hidden" not in terminal.seen + remaining + errors.read()
    print("Party: five game sockets, role commands and output, shared Lua state/events, reload, hidden input and isolated reconnect OK")


if __name__ == "__main__":
    verify()
