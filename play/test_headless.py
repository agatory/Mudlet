"""Loopback-only smoke test for CP949, headless input and live Lua reload."""

import os
from pathlib import Path
import pty
import selectors
import shutil
import socket
import subprocess
import tempfile
import termios
import time


ROOT = Path(__file__).resolve().parents[1]
BINARY = ROOT / "build-linux-core-minimal/src/mudlet-headless"


def expect(stream, marker):
    deadline = time.monotonic() + 12
    seen = bytearray()
    with selectors.DefaultSelector() as selector:
        selector.register(stream, selectors.EVENT_READ)
        while marker not in seen:
            if not selector.select(max(0, deadline - time.monotonic())):
                break
            chunk = os.read(stream.fileno(), 65536)
            if not chunk:
                break
            seen.extend(chunk)
    assert marker in seen, f"expected {marker!r}; got {bytes(seen[-1800:])!r}"
    return seen


def install_script(path, tag):
    path.write_text(
        'return function(scope)\n'
        '  assert(registerNamedTrigger(scope, "probe", "trigger-probe", function()\n'
        f'    echo("{tag}\\n")\n'
        '  end))\n'
        'end\n',
        encoding="utf-8",
    )


def receive(conn, marker):
    seen = bytearray()
    while marker not in seen:
        chunk = conn.recv(4096)
        assert chunk, f"server lost the client: {seen!r}"
        seen.extend(chunk)
    return seen


def wait_for_echo(slave, enabled):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        if bool(termios.tcgetattr(slave)[3] & termios.ECHO) == enabled:
            return
        time.sleep(0.01)
    raise AssertionError(f"TTY echo did not become {enabled}")


def verify():
    with tempfile.TemporaryDirectory() as directory, socket.socket() as server:
        work = Path(directory)
        shutil.copytree(ROOT / "play/lua", work / "play/lua")
        main = work / "play/lua/main.lua"
        install_script(main, "version-one")
        server.bind(("127.0.0.1", 0))
        server.listen()
        server.settimeout(12)
        command = [
            str(BINARY), "-p", "Smoke", "--config-dir", str(work / "config"),
            "--host", "127.0.0.1", "--port", str(server.getsockname()[1]), "--no-tls",
            "--color", "never", "-e", 'dofile("play/lua/bootstrap.lua")',
            "-e", 'assert(getServerEncoding() == "WINDOWS-949")',
        ]
        with subprocess.Popen(command, cwd=work, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                expect(proc.stderr, b"[gangho] Lua loaded")
                conn, _ = server.accept()
                with conn:
                    conn.settimeout(12)
                    # Includes an ASCII-range trail byte, an extension Hangul pair, and a KS pair.
                    incoming = "갂뷁한".encode("cp949")
                    conn.sendall(b"\x1b[32m" + incoming[:1])
                    time.sleep(0.55)
                    conn.sendall(incoming[1:] + b"\x1b[0m\r\n")
                    expect(proc.stdout, "갂뷁한".encode())
                    conn.sendall("체력 갂".encode("cp949") + b"\xff\xf9")
                    expect(proc.stdout, "체력 갂".encode())

                    proc.stdin.write("한뷁갂\n".encode())
                    proc.stdin.flush()
                    sent = receive(conn, "한뷁갂".encode("cp949"))

                    conn.sendall(b"trigger-probe\r\n")
                    expect(proc.stderr, b"version-one")

                    main.write_text("not a Lua function$", encoding="utf-8")
                    proc.stdin.write(b":reload\n")
                    proc.stdin.flush()
                    expect(proc.stderr, b"Lua load failed")
                    conn.sendall(b"trigger-probe\r\n")
                    expect(proc.stderr, b"version-one")

                    install_script(main, "version-two")
                    proc.stdin.write(b":reload\n")
                    proc.stdin.flush()
                    expect(proc.stderr, b"[gangho] Lua loaded")
                    conn.sendall(b"trigger-probe\r\n")
                    assert b"version-one" not in expect(proc.stderr, b"version-two")

                    proc.stdin.write(b":quit\n")
                    proc.stdin.flush()
                    assert proc.wait(timeout=12) == 0
                    while chunk := conn.recv(4096):
                        sent.extend(chunk)
                    assert b":reload" not in sent and b":quit" not in sent
            finally:
                if proc.poll() is None:
                    proc.kill()
    print("Headless: CP949 send/receive, split bytes, GA prompt and live Lua reload OK", flush=True)


def verify_hidden_input():
    with tempfile.TemporaryDirectory() as directory, socket.socket() as server:
        server.bind(("127.0.0.1", 0))
        server.listen()
        server.settimeout(12)
        master, slave = pty.openpty()
        try:
            command = [
                str(BINARY), "-p", "Password smoke", "--config-dir", directory,
                "--host", "127.0.0.1", "--port", str(server.getsockname()[1]), "--no-tls",
                "-e", 'tempAlias("^:quit$", function() closeMudlet() end)',
            ]
            with subprocess.Popen(command, stdin=slave, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
                try:
                    conn, _ = server.accept()
                    with conn:
                        conn.settimeout(12)
                        wait_for_echo(slave, True)
                        conn.sendall(b"\xff\xfb\x01")  # IAC WILL ECHO
                        wait_for_echo(slave, False)
                        password = b"loopback-dummy"
                        os.write(master, password + b"\n")
                        receive(conn, password)
                        conn.sendall(b"\xff\xfc\x01")  # IAC WONT ECHO
                        wait_for_echo(slave, True)
                        os.write(master, b":quit\n")
                        output, errors = proc.communicate(timeout=12)
                        assert proc.returncode == 0, errors[-1800:]
                        assert password not in output + errors
                        os.set_blocking(master, False)
                        assert password not in os.read(master, 4096)
                finally:
                    if proc.poll() is None:
                        proc.kill()
        finally:
            os.close(master)
            os.close(slave)
    print("Headless: Linux TTY hides password and restores echo", flush=True)


if __name__ == "__main__":
    verify()
    verify_hidden_input()
