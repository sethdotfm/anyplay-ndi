"""The protocol from end to end against the built helper (docs/PROTOCOL.md).

HELPER names the program. It must have the fake runtime (src/runtime_fake.cpp), whose source
names and patterns these tests know. The reader here is written from the document and shares no
code with the helper.
"""

import json
import mmap
import os
import queue
import struct
import subprocess
import sys
import threading
import time
import unittest

HELPER = os.environ["HELPER"]
WINDOWS = sys.platform == "win32"
WAIT = 10
NO_TIMECODE = 2**63 - 1
INTERLACED, ALPHA, GAP = 1, 2, 4

if WINDOWS:
    import ctypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenFileMappingW.restype = ctypes.c_void_p
    kernel32.OpenFileMappingW.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_wchar_p]
    kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
else:
    import _posixshmem


def shm_exists(name):
    if WINDOWS:
        handle = kernel32.OpenFileMappingW(4, 0, name)
        if handle:
            kernel32.CloseHandle(handle)
        return bool(handle)
    try:
        os.close(_posixshmem.shm_open(name, os.O_RDWR, mode=0o600))
        return True
    except FileNotFoundError:
        return False


class Slot:
    def __init__(self, picture, audio, timecode, flags):
        self.picture, self.audio, self.timecode, self.flags = picture, audio, timecode, flags


class Area:
    """The reader side of the shared memory."""

    def __init__(self, shm):
        if WINDOWS:
            assert shm_exists(shm["name"]), shm
            self.map = mmap.mmap(-1, shm["size"], tagname=shm["name"])
        else:
            fd = _posixshmem.shm_open(shm["name"], os.O_RDWR, mode=0o600)
            try:
                self.map = mmap.mmap(fd, shm["size"])
            finally:
                os.close(fd)
        (self.magic, self.layout, self.slots, self.picture_bytes, self.audio_bytes,
         self.channels) = struct.unpack_from("<4s5I", self.map, 0)
        self.records, self.record_bytes = struct.unpack_from("<QI", self.map, 48)
        self.size = shm["size"]

    def u64(self, at):
        return struct.unpack_from("<Q", self.map, at)[0]

    written = property(lambda self: self.u64(24))
    read = property(lambda self: self.u64(32))
    dropped = property(lambda self: self.u64(40))

    def next(self, timeout=WAIT):
        """The next slot, by the rules of the document. None after `timeout`."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            written, read = self.written, self.read
            if read >= written:
                time.sleep(0.001)
                continue
            n = read if written - read <= self.slots else written - 1
            slot = self.copy(n)
            struct.pack_into("<Q", self.map, 32, n + 1)
            if slot:
                return slot
        return None

    def copy(self, n):
        at = 64 + (n % self.slots) * (self.picture_bytes + self.audio_bytes)
        record = self.records + (n % self.slots) * self.record_bytes
        count, timecode, samples, flags = struct.unpack_from("<QqII", self.map, record)
        if count != n + 1:
            return None
        picture = self.map[at:at + self.picture_bytes]
        audio_at = at + self.picture_bytes
        audio = struct.unpack_from(f"<{samples * self.channels}i", self.map, audio_at)
        if self.u64(record) != n + 1:
            return None
        return Slot(picture, audio, timecode, flags)

    def close(self):
        self.map.close()


class Helper:
    def __init__(self, *args, env=None):
        self.process = subprocess.Popen(
            [HELPER, *args], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, env=env)
        self.lines = queue.Queue()
        self.seen = []
        self.reader = threading.Thread(target=self._pump, daemon=True)
        self.reader.start()

    def _pump(self):
        for line in self.process.stdout:
            self.lines.put(line)
        self.lines.put(None)

    def raw(self, data):
        self.process.stdin.write(data)
        self.process.stdin.flush()

    def send(self, type_, **fields):
        self.raw(json.dumps({"type": type_, **fields}, ensure_ascii=False).encode() + b"\n")

    def next(self, timeout=WAIT):
        line = self.lines.get(timeout=timeout)
        if line is None:
            return None
        assert line.endswith(b"\n") and not line.endswith(b"\r\n") and len(line) <= 65536, line
        message = json.loads(line)
        self.seen.append(message)
        return message

    def wait(self, *types, timeout=WAIT, **fields):
        end = time.monotonic() + timeout
        while True:
            try:
                m = self.next(max(0.001, end - time.monotonic()))
            except queue.Empty:
                raise AssertionError(f"no {types} {fields}, last: {self.seen[-5:]}") from None
            assert m is not None, f"the helper ended before {types}"
            if m["type"] in types and all(m.get(k) == v for k, v in fields.items()):
                return m

    def stop(self):
        try:
            self.process.stdin.close()
        except OSError:
            pass
        try:
            self.process.wait(WAIT)
        finally:
            self.process.kill()
            self.process.wait()
            self.reader.join(WAIT)
            self.process.stdout.close()


class Protocol(unittest.TestCase):
    def helper(self, *args, **kwargs):
        h = Helper(*args, **kwargs)
        self.addCleanup(h.stop)
        self.hello = h.wait("hello")
        self.assertEqual(len(h.seen), 1, "hello is the first line")
        h.send("hello", version={"major": 1, "minor": 0}, app="anyplay 0.1.0")
        return h

    def area(self, message):
        a = Area(message["shm"])
        self.addCleanup(a.close)
        f = message["format"]
        self.assertEqual((a.magic, a.layout, a.channels), (b"APDL", 1, f["audio_channels"]))
        self.assertEqual(a.picture_bytes, f["width"] * f["height"] * 4)
        self.assertGreaterEqual(a.records, 64 + a.slots * (a.picture_bytes + a.audio_bytes))
        self.assertGreaterEqual(a.size, a.records + a.slots * a.record_bytes)
        return a

    def open(self, name, bandwidth="highest"):
        h = self.helper()
        h.send("open_source", name=name, bandwidth=bandwidth)
        opened = h.wait("opened")
        return h, opened["format"], self.area(opened)

    def number(self, slot, fmt, alpha=False):
        """Checks every pixel of a picture and returns its number."""
        w, h = fmt["width"], fmt["height"]
        n = slot.picture[0]
        for y in range(h):
            row = bytearray(w * 4)
            row[0::4] = bytes([n]) * w
            row[1::4] = bytes([y & 255]) * w
            row[2::4] = bytes((x + n) & 255 for x in range(w))
            row[3::4] = bytes((x + y) & 255 for x in range(w)) if alpha else b"\xff" * w
            self.assertEqual(slot.picture[y * w * 4:(y + 1) * w * 4], bytes(row), f"line {y}")
        return n

    def ramp(self, slots, channels):
        """Checks that the audio of the slots is one unbroken ramp. Returns its length."""
        flat = [v for s in slots for v in s.audio]
        self.assertEqual(len(flat) % channels, 0)
        first = round(flat[0] / 65536)
        for i in range(len(flat) // channels):
            for c in range(channels):
                want = ((first + i) % 1000 + 1000 * c) * 65536
                self.assertLess(abs(flat[i * channels + c] - want), 512, f"sample {i} channel {c}")
        return len(flat) // channels

    # The control pipe

    def test_hello_names_the_protocol_and_the_runtime(self):
        self.helper()
        self.assertEqual(self.hello["version"], {"major": 1, "minor": 1})
        self.assertIs(self.hello["runtime"], True)
        self.assertIn("anyplay-ndi 1.", self.hello["helper"])

    def test_without_the_runtime_the_helper_starts_and_says_so(self):
        h = self.helper("--no-runtime")
        self.assertIs(self.hello["runtime"], False)
        for command in ({"type_": "list_sources"},
                        {"type_": "open_source", "name": "STUDIO-PC (Bars)", "bandwidth": "highest"}):
            h.send(**command)
            error = h.next()
            self.assertEqual((error["type"], error["code"]), ("error", "no_driver"))
            self.assertEqual(error["reason"], "The NDI runtime is not installed.")

    def test_another_major_version_ends_the_helper(self):
        h = Helper()
        self.addCleanup(h.stop)
        h.wait("hello")
        h.send("hello", version={"major": 2, "minor": 0})
        h.wait("error", code="internal")
        self.assertIsNone(h.next())
        self.assertNotEqual(h.process.wait(WAIT), 0)

    def test_sources_are_listed_with_their_exact_names(self):
        h = self.helper()
        h.send("list_sources")
        sources = h.wait("sources")["sources"]
        names = [s["name"] for s in sources]
        self.assertIn("STUDIO-PC (Bars)", names)
        self.assertIn('MÜNCHEN (Kamera "A" \\ 1)', names)
        self.assertNotIn("url", sources[0])
        self.assertEqual(sources[1]["url"], "192.0.2.1:5961")

    def test_a_name_with_quotes_and_umlauts_opens(self):
        self.open('MÜNCHEN (Kamera "A" \\ 1)')

    def test_bad_lines_and_unknown_types_are_skipped(self):
        h = self.helper()
        h.raw(b'not json\n\n[]\n{"type":"tally","on_program":true}\n{"type":7}\n')
        h.raw(b'{"type":"' + b"x" * 70000 + b'"}\n')
        h.raw(b' { "new" : [1, {"a": null}] , "type" : "list_sources" } \r\n')
        self.assertEqual(h.next()["code"], "internal")
        self.assertEqual(h.next()["type"], "sources")

    def test_bye_and_the_end_of_stdin_end_the_helper(self):
        for end in (lambda h: h.send("bye"), lambda h: h.process.stdin.close()):
            h, _, area = self.open("STUDIO-PC (Bars)")
            name = h.seen[-1]["shm"]["name"]
            area.close()
            end(h)
            self.assertEqual(h.process.wait(WAIT), 0)
            self.assertFalse(shm_exists(name))

    def test_a_closed_stdout_ends_the_helper(self):
        # AnyPlay died and something else keeps stdin open. No reader thread here: the pipe must
        # close while nothing reads it.
        process = subprocess.Popen([HELPER], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                   stderr=subprocess.DEVNULL)
        self.addCleanup(process.wait)
        self.addCleanup(process.kill)
        self.addCleanup(process.stdin.close)
        process.stdin.write(b'{"type":"open_source","name":"STUDIO-PC (Bars)"}\n')
        process.stdin.flush()
        self.assertEqual(json.loads(process.stdout.readline())["type"], "hello")
        opened = json.loads(process.stdout.readline())
        self.assertEqual(opened["type"], "opened")
        process.stdout.close()
        self.assertEqual(process.wait(WAIT), 1)
        self.assertFalse(shm_exists(opened["shm"]["name"]))

    # Open and close

    def test_open_reports_the_format_then_running(self):
        h, fmt, _ = self.open("STUDIO-PC (Bars)", "lowest")
        self.assertEqual(fmt, {
            "codec": "full", "width": 64, "height": 36, "fps_num": 50, "fps_den": 1,
            "progressive": True, "audio_channels": 2, "sample_rate": 48000, "bandwidth": "lowest"})
        self.assertEqual(h.next(), {"type": "status", "state": "running", "dropped": 0})
        self.assertEqual(h.next()["type"], "timecode")

    def test_close_removes_the_memory_and_the_helper_stays(self):
        h, _, area = self.open("STUDIO-PC (Bars)")
        name = h.seen[-1]["shm"]["name"]
        self.assertTrue(shm_exists(name))
        area.close()
        h.send("close")
        h.wait("status", state="idle")
        self.assertFalse(shm_exists(name))
        with self.assertRaises(queue.Empty):
            h.next(0.3)
        h.send("open_source", name="STUDIO-PC (HD)", bandwidth="highest")
        again = h.wait("opened")
        self.assertEqual(again["format"]["width"], 1920)
        self.assertNotEqual(again["shm"]["name"], name)

    def test_open_replaces_the_open_source(self):
        h, _, area = self.open("STUDIO-PC (Bars)")
        name = h.seen[-1]["shm"]["name"]
        area.close()
        h.send("open_source", name="STUDIO-PC (HD)", bandwidth="highest")
        self.assertEqual(h.wait("opened")["format"]["width"], 1920)
        self.assertFalse(shm_exists(name))

    def test_a_source_that_does_not_open_is_an_error(self):
        h = self.helper()
        for name in ("EDIT-MAC (Refused)", ""):
            h.send("open_source", name=name, bandwidth="highest")
            self.assertEqual(h.next()["code"], "no_device")

    def test_a_source_that_is_not_there_is_no_signal(self):
        h = self.helper()
        h.send("open_source", name="NOBODY (Nothing)", bandwidth="highest")
        self.assertEqual(h.next(), {"type": "status", "state": "no_signal", "dropped": 0})
        h.send("close")
        self.assertEqual(h.next()["state"], "idle")

    def test_a_picture_that_is_too_large_is_one_error(self):
        h = self.helper()
        h.send("open_source", name="EDIT-MAC (Too large)", bandwidth="highest")
        self.assertEqual(h.next()["code"], "bad_mode")
        with self.assertRaises(queue.Empty):
            h.next(0.5)

    # Pictures, audio and timecode

    def test_pictures_audio_and_timecode_arrive_whole_and_in_order(self):
        h, fmt, area = self.open("STUDIO-PC (Bars)")
        slots = [area.next() for _ in range(60)]
        numbers = [self.number(s, fmt) for s in slots]
        self.assertEqual(numbers, list(range(numbers[0], numbers[0] + 60)))
        self.assertEqual(self.ramp(slots, 2), 60 * 960)
        ticks = [s.timecode for s in slots]
        self.assertEqual(ticks, [360_000_000_000 + n * 200_000 for n in numbers])
        self.assertEqual({s.flags for s in slots}, {0})
        self.assertEqual([h.wait("timecode")["ticks"] for _ in range(60)], ticks)
        self.assertEqual(area.dropped, 0)

    def test_hd_at_59_94_keeps_up(self):
        h, fmt, area = self.open("STUDIO-PC (HD)")
        self.assertEqual((fmt["fps_num"], fmt["fps_den"]), (60000, 1001))
        start = time.monotonic()
        slots = []
        for _ in range(120):
            s = area.next()
            s.picture = s.picture[:4]
            slots.append(s)
        # 120 pictures last 2 s. The limit allows for a slow CI machine.
        self.assertLess(time.monotonic() - start, 6)
        if area.dropped == 0:
            self.assertEqual([s.picture[0] for s in slots],
                             [(slots[0].picture[0] + i) % 256 for i in range(120)])
            # 59.94 pictures do not divide 48000 samples, so the slots differ in length.
            self.assertEqual({len(s.audio) // 2 for s in slots}, {800, 801})
            self.ramp(slots, 2)

    def test_alpha_is_kept_and_no_timecode_is_passed_on(self):
        h, fmt, area = self.open("STUDIO-PC (Alpha)")
        slot = area.next()
        self.number(slot, fmt, alpha=True)
        self.assertEqual((slot.flags, slot.timecode), (ALPHA, NO_TIMECODE))
        self.assertEqual(h.wait("timecode")["ticks"], NO_TIMECODE)

    def test_two_fields_become_one_interlaced_picture(self):
        _, fmt, area = self.open("STUDIO-PC (Fields)")
        self.assertEqual((fmt["height"], fmt["fps_num"], fmt["progressive"]), (36, 25, False))
        slots = [area.next() for _ in range(10)]
        numbers = [self.number(s, fmt) for s in slots]
        self.assertEqual(numbers, list(range(numbers[0], numbers[0] + 10)))
        self.assertEqual({s.flags for s in slots}, {INTERLACED})
        self.assertEqual(self.ramp(slots, 2), 10 * 1920)

    def test_a_source_without_audio_opens_with_no_channels(self):
        _, fmt, area = self.open("STUDIO-PC (Silent)")
        self.assertEqual((fmt["audio_channels"], fmt["sample_rate"], area.audio_bytes), (0, 0, 0))
        self.assertEqual(area.next().audio, ())

    def test_audio_that_starts_late_is_a_format_change(self):
        h, fmt, _ = self.open("STUDIO-PC (Late audio)")
        self.assertEqual(fmt["audio_channels"], 0)
        change = h.wait("format")
        self.assertEqual((change["format"]["audio_channels"], change["format"]["sample_rate"]), (6, 48000))
        area = self.area(change)
        self.assertEqual(self.ramp([area.next() for _ in range(10)], 6), 10 * 960)

    def test_a_reader_that_stops_loses_pictures_and_the_count_says_so(self):
        h, fmt, area = self.open("STUDIO-PC (Bars)")
        first = self.number(area.next(), fmt)
        h.wait("status", state="running")
        status = h.wait("status", state="running")
        self.assertGreater(status["dropped"], 0)
        slot = area.next()
        self.assertGreater(self.number(slot, fmt), first + area.slots)
        self.assertGreater(area.dropped, 0)

    # A change, a loss and a return

    def test_a_new_size_comes_with_a_new_memory(self):
        h, fmt, old = self.open("EDIT-MAC (Resize)")
        name = h.seen[-1]["shm"]["name"]
        change = h.wait("format")
        new = change["format"]
        self.assertEqual((new["width"], new["height"], new["fps_num"]), (96, 54, 25))
        self.assertNotEqual(change["shm"]["name"], name)
        area = self.area(change)
        slots = [area.next() for _ in range(5)]
        self.assertEqual([self.number(s, new) for s in slots], [25, 26, 27, 28, 29])
        self.ramp(slots, 2)
        # The reader keeps its mapping of the old one, with whole pictures.
        self.assertEqual(self.number(old.copy(old.written - 1), fmt), 24)
        old.close()
        h.wait("timecode")
        self.assertFalse(shm_exists(name))

    def check_loss(self, name, silence):
        h, fmt, area = self.open(name)
        h.wait("status", state="running")
        lost = h.wait("status", state="no_signal")
        at = time.monotonic()
        before = []
        while area.read < area.written:
            before.append(area.next())
        self.assertEqual(self.number(before[-1], fmt), 24, "no picture is lost before the loss")
        for m in h.seen[h.seen.index(lost) + 1:]:
            self.fail(f"{m} during the loss")
        back = h.next()
        self.assertGreater(time.monotonic() - at, silence)
        return h, fmt, area, back

    def test_a_source_that_leaves_and_returns_goes_on_in_the_same_memory(self):
        h, fmt, area, back = self.check_loss("EDIT-MAC (Loss)", 0.5)
        self.assertEqual((back["type"], back["state"]), ("status", "running"))
        slots = [area.next() for _ in range(5)]
        self.assertEqual([self.number(s, fmt) for s in slots], [25, 26, 27, 28, 29])
        self.assertEqual([s.flags for s in slots], [GAP, 0, 0, 0, 0])
        self.assertEqual(self.ramp(slots, 2), 5 * 960)

    def test_a_connected_source_without_pictures_is_no_signal(self):
        _, fmt, area, back = self.check_loss("EDIT-MAC (Stall)", 0.5)
        self.assertEqual((back["type"], back["state"]), ("status", "running"))
        self.assertEqual(self.number(area.next(), fmt), 25)

    def test_a_source_that_returns_with_a_new_size_reports_it_first(self):
        _, _, _, back = self.check_loss("EDIT-MAC (Loss and resize)", 0.5)
        self.assertEqual(back["type"], "format")
        slot = self.area(back).next()
        self.assertEqual((self.number(slot, back["format"]), slot.flags), (25, GAP))

    # A kill

    def test_the_memory_of_a_killed_helper_is_removed(self):
        h, _, area = self.open("STUDIO-PC (Bars)")
        name = h.seen[-1]["shm"]["name"]
        area.close()
        h.process.kill()
        h.process.wait()
        if not WINDOWS:
            self.assertTrue(shm_exists(name), "POSIX keeps it, so the next helper must remove it")
        other = self.helper()
        other.send("list_sources")
        other.wait("sources")
        self.assertFalse(shm_exists(name))

    def test_a_running_helper_keeps_its_memory_when_another_starts(self):
        h, _, _ = self.open("STUDIO-PC (Bars)")
        self.helper()
        self.assertTrue(shm_exists(h.seen[-1]["shm"]["name"]))


def load_tests(loader, tests, _pattern):
    """SHARD=i/n runs each n-th test from i on, so that ctest can run the parts side by side."""
    part, parts = map(int, os.environ.get("SHARD", "0/1").split("/"))
    names = loader.getTestCaseNames(Protocol)
    return unittest.TestSuite(Protocol(name) for name in names[part::parts])


if __name__ == "__main__":
    unittest.main()
