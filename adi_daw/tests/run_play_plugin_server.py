#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Gate the actual player against a private, native CLAP loopback host."""

from contextlib import closing
import os
from pathlib import Path
import re
import select
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import threading

from audiogridder_fixture import listener
from run_native_plugin_host import bridge


PLUGIN_ID = "org.adi.test.native-host"
BLOCK_FRAMES = 64
RESULT = 4
RENDER_SECONDS = "0.064"
RENDER_FRAMES = 3072


class Case:
    def __init__(self, directory, seed, player, port=0):
        directory.mkdir()
        home = directory / "home"
        home.mkdir()
        self.env = {**os.environ, "ADI_HOME": str(home)}
        self.player = player
        self.project = directory / "fixture.adi"
        self.output = directory / "render.wav"
        subprocess.run([seed, self.project, str(port)], env=self.env, check=True, timeout=20)

    def command(self, plugins):
        return [self.player, self.project, "--rate", "48000", "--block", str(BLOCK_FRAMES),
                "--search-only", plugins, "--require-devices"]

    def render(self, plugins):
        return self.command(plugins) + ["--render", RENDER_SECONDS, "--render-output", self.output,
                                        "--require-peak", "-24"]

    def run(self, command):
        result = subprocess.run(command, env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=20)
        assert result.returncode == 0, result.stdout
        return result.stdout

    def discover(self, plugins):
        result = self.run([self.player, "--list", "--search-only", plugins])
        assert f"clap  {PLUGIN_ID}  Native host test" in result, result


def read_pcm(path):
    wave = path.read_bytes()
    assert wave[:4] == b"RIFF" and wave[8:12] == b"WAVE", path
    chunks = {}
    offset = 12
    while offset + 8 <= len(wave):
        name, size = struct.unpack_from("<4sI", wave, offset)
        start = offset + 8
        chunks[name] = wave[start:start + size]
        offset = start + size + size % 2
    fmt = chunks[b"fmt "]
    codec, channels, rate, _, stride, bits = struct.unpack_from("<HHIIHH", fmt)
    float_guid = bytes.fromhex("03000000 0000 1000 8000 00aa00389b71")
    assert codec == 3 or (codec == 0xFFFE and fmt[24:40] == float_guid), path
    assert (channels, rate, stride, bits) == (2, 48000, 8, 32), path
    pcm = chunks[b"data"]
    assert len(pcm) == RENDER_FRAMES * stride, path
    return pcm


def run_remote(server, host_binary, module, case, plugins, *, disconnect):
    waiting = threading.Event()
    release = threading.Event()
    errors = []
    replies = 0

    def forward_reply(command):
        nonlocal replies
        if command != RESULT:
            return True
        replies += 1
        if replies != 2:
            return True
        if disconnect:
            return False
        waiting.set()
        if not release.wait(5):
            raise TimeoutError("the harness did not release the held native reply")
        return True

    assert not select.select([server], [], [], 0)[0], "seeding connected before consent"
    server.settimeout(15)
    with subprocess.Popen([host_binary, "play-host", module], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE) as host:
        def serve():
            try:
                bridge(server, host, forward_reply)
            except Exception as error:
                errors.append(error)
                waiting.set()

        worker = threading.Thread(target=serve)
        worker.start()
        try:
            with subprocess.Popen(case.render(plugins), env=case.env, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, text=True) as player:
                try:
                    if not disconnect:
                        assert waiting.wait(15), "the player never requested a native render block"
                        if errors:
                            raise errors[0]
                        try:
                            player.wait(timeout=0.1)
                        except subprocess.TimeoutExpired:
                            pass
                        else:
                            raise AssertionError("the player completed while its native reply was withheld")
                        assert not case.output.exists(), "the player published an incomplete offline render"
                        release.set()
                    output, _ = player.communicate(timeout=20)
                finally:
                    if player.poll() is None:
                        player.kill()
            worker.join(10)
            assert not worker.is_alive(), "native fixture relay did not finish"
            if errors:
                raise errors[0]
            assert host.wait(timeout=5) == 0, "the real CLAP worker failed"
        finally:
            release.set()
            if host.poll() is None:
                host.kill()
            worker.join(16)

    assert replies == (2 if disconnect else RENDER_FRAMES // BLOCK_FRAMES), (replies, output)
    if disconnect:
        assert player.returncode != 0, output
        assert re.search(r"FAILED -- Native host test \(server #7\): .+", output), output
    else:
        assert player.returncode == 0, output


def main():
    seed, player, host, module = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="adi-play-plugin-server-") as scratch:
        root = Path(scratch).resolve()
        empty = root / "empty"
        empty.mkdir()

        local = Case(root / "local", seed, player)
        local.discover(module.parent)
        local.run(local.render(module.parent))
        reference = read_pcm(local.output)
        assert max(abs(value) for (value,) in struct.iter_unpack("<f", reference)) > 0.1

        with listener() as server:
            remote = Case(root / "remote", seed, player, server.getsockname()[1])
            run_remote(server, host, module, remote, empty, disconnect=False)
        silence = bytes(BLOCK_FRAMES * 2 * 4)
        assert reference[-len(silence):] == silence
        assert read_pcm(remote.output) == silence + reference[:-len(silence)], "remote/local PCM differed"
        print("adi_play waited for the native reply and matched the local CLAP PCM with a 64-frame delay", flush=True)

        with listener() as server:
            failed = Case(root / "failed", seed, player, server.getsockname()[1])
            failed.discover(module.parent)
            sentinel = b"prior output\n"
            failed.output.write_bytes(sentinel)
            run_remote(server, host, module, failed, module.parent, disconnect=True)
            assert failed.output.read_bytes() == sentinel, "a failed render replaced the prior output"
        print("adi_play named the disconnected device and server and preserved the prior render", flush=True)

        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as unavailable:
            unavailable.bind(("127.0.0.1", 0))
            fallback = Case(root / "fallback", seed, player, unavailable.getsockname()[1])
            fallback.discover(module.parent)
            output = fallback.run(fallback.command(module.parent) + ["--dry", "--save-state"])
            assert "server #7: Fixture:" in output and "(playing the local plug-in)" in output, output
            with closing(sqlite3.connect(fallback.project)) as project:
                saved = project.execute("SELECT data FROM plugin_state JOIN state_blobs "
                                        "ON hash_blake3=state_hash WHERE device_id=1 AND stream_role='chunk'")
                assert saved.fetchall() == [(b"\x02",)], output

    print("adi_play opened the same CLAP descriptor locally with the server unavailable")


if __name__ == "__main__":
    main()
