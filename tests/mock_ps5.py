"""
A small stand-in for ps5debug-NG, written from its PROTOCOL.md and server
source (scan.c). It serves a fake game whose memory the tests can change, so
the plugin's client, scanner and menu can be exercised without a console.
"""
import socket
import struct
import threading

SUCCESS, ERROR, DATA_NULL = 0x80000000, 0xF0000001, 0xF0000003
MAGIC = 0xFFAABBCC
SENTINEL = b"\xff" * 8
TYPE_FMT = {0: "<B", 1: "<b", 2: "<H", 3: "<h", 4: "<I", 5: "<i", 6: "<Q", 7: "<q", 8: "<f", 9: "<d"}
TYPE_SIZE = {0: 1, 1: 1, 2: 2, 3: 2, 4: 4, 5: 4, 6: 8, 7: 8, 8: 4, 9: 8}
NEEDS_VALUE = {0, 1, 2, 3, 4, 6, 8}
NEEDS_PREVIOUS = {5, 6, 7, 8, 9, 10}


def keystream():
    s1, s2, s3, s4 = 200, 300, 400, 500
    m = 0xFFFFFFFF
    out = bytearray()
    for _ in range(256):
        s1 = ((s1 << 18) & 0xFFF80000) ^ ((s1 ^ ((s1 << 6) & m)) >> 13)
        s2 = ((s2 << 2) & 0xFFFFFFE0) ^ ((s2 ^ ((s2 << 2) & m)) >> 27)
        s3 = ((s3 << 7) & 0xFFFFF800) ^ ((s3 ^ ((s3 << 13) & m)) >> 21)
        s4 = ((s4 << 13) & 0xFFF00000) ^ ((s4 ^ ((s4 << 3) & m)) >> 12)
        out.append((s1 ^ s2 ^ s3 ^ s4) & 0xFF)
    return bytes(out)


class Region:
    def __init__(self, name, start, size, prot):
        self.name, self.start, self.prot = name, start, prot
        self.data = bytearray(size)

    @property
    def end(self):
        return self.start + len(self.data)


class Game:
    """The fake target process."""

    def __init__(self, pid=77, title_id="PPSA01234", name="Mock Bandicoot", version="01.000"):
        self.pid, self.title_id, self.name, self.version = pid, title_id, name, version
        self.regions = []
        self.lock = threading.Lock()
        self.stops = []  # (pid, state) from PROCESS_STOP
        self.writes = 0

    def add(self, name, start, size, prot=3):
        region = Region(name, start, size, prot)
        self.regions.append(region)
        return region

    def read(self, address, size):
        out = bytearray(size)  # unreadable memory reads as zeros, like the server
        with self.lock:
            for r in self.regions:
                lo, hi = max(address, r.start), min(address + size, r.end)
                if lo < hi:
                    out[lo - address:hi - address] = r.data[lo - r.start:hi - r.start]
        return bytes(out)

    def write(self, address, data):
        ok = False
        with self.lock:
            for r in self.regions:
                lo, hi = max(address, r.start), min(address + len(data), r.end)
                if lo < hi:
                    r.data[lo - r.start:hi - r.start] = data[lo - address:hi - address]
                    ok = True
            self.writes += 1
        return ok

    def poke(self, address, type_id, value):
        self.write(address, struct.pack(TYPE_FMT[type_id], value))

    def peek(self, address, type_id):
        return struct.unpack(TYPE_FMT[type_id], self.read(address, TYPE_SIZE[type_id]))[0]


def compare(cmp, type_id, mem, pattern, previous):
    fmt, size = TYPE_FMT[type_id], TYPE_SIZE[type_id]
    cur = struct.unpack(fmt, mem)[0]
    val = struct.unpack(fmt, pattern[:size])[0] if pattern else None
    prev = struct.unpack(fmt, previous)[0] if previous else None
    if cmp == 0:
        return abs(cur - val) < 1.0 if type_id >= 8 else cur == val
    if cmp == 1:
        return abs(cur - val) < 1.0
    if cmp == 2:
        return cur > val
    if cmp == 3:
        return cur < val
    if cmp == 4:
        return val <= cur <= struct.unpack(fmt, pattern[size:2 * size])[0]
    if cmp == 5:
        return cur > prev
    if cmp == 6:
        return cur == prev + val
    if cmp == 7:
        return cur < prev
    if cmp == 8:
        return cur == prev - val
    if cmp == 9:
        return cur != prev
    if cmp == 10:
        return cur == prev
    return True


class Server:
    def __init__(self, game, turbo=True, resident_cap=1_000_000, firmware=960, port=0):
        self.game, self.turbo, self.resident_cap, self.firmware = game, turbo, resident_cap, firmware
        self.auth_ok = False
        self.foreground = True
        self.slow = []  # (start, end) reported as uncached and slow
        self.segments_seen = None
        self.sock = socket.socket()
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", port))
        self.port = self.sock.getsockname()[1]
        self.sock.listen(8)
        self.alive = True
        self.conns = []
        threading.Thread(target=self._accept, daemon=True).start()

    def close(self):
        self.alive = False
        try:
            self.sock.shutdown(socket.SHUT_RDWR)  # wakes accept(); close() alone does not
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass
        for c in self.conns:
            try:
                c.shutdown(socket.SHUT_RDWR)
                c.close()
            except OSError:
                pass

    def _accept(self):
        while self.alive:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            self.conns.append(conn)
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    @staticmethod
    def _recv(conn, n):
        buf = bytearray()
        while len(buf) < n:
            chunk = conn.recv(n - len(buf))
            if not chunk:
                raise ConnectionError
            buf += chunk
        return bytes(buf)

    @staticmethod
    def _status(conn, value):
        conn.sendall(struct.pack("<I", value))

    def _serve(self, conn):
        session = {"records": None, "type": 0}  # server-resident scan set of this connection
        try:
            while True:
                magic, cmd, length = struct.unpack("<III", self._recv(conn, 12))
                body = self._recv(conn, length) if length else b""
                if magic != MAGIC:
                    return
                self._dispatch(conn, cmd, body, session)
        except (ConnectionError, OSError, struct.error):
            pass
        finally:
            conn.close()

    # ---- scanning helpers ----

    def _scan_range(self, start, length, type_id, cmp, pattern, include_zero=True):
        size = TYPE_SIZE[type_id]
        data = self.game.read(start, length)
        for off in range(0, length - size + 1, size):
            mem = data[off:off + size]
            if cmp == 11:
                if include_zero or any(mem):
                    yield start + off, mem
            elif compare(cmp, type_id, mem, pattern, None):
                yield start + off, mem

    def _read_value(self, conn, cmp, len_data):
        return self._recv(conn, len_data) if cmp in NEEDS_VALUE else b""

    @staticmethod
    def _send_blocks(conn, entries):
        blob = b"".join(entries)
        step = 0x3FF00 - (0x3FF00 % max(len(entries[0]), 1)) if entries else 0
        for i in range(0, len(blob), step or 1):
            part = blob[i:i + step]
            conn.sendall(struct.pack("<Q", len(part)) + part)
        conn.sendall(SENTINEL)

    def _dispatch(self, conn, cmd, body, session):
        g, st = self.game, self._status
        if cmd == 0xBD000001:
            conn.sendall(struct.pack("<I", 3) + b"1.3")
        elif cmd == 0xBD000500:
            conn.sendall(struct.pack("<H", self.firmware))
        elif cmd == 0xBD000501:
            text = b"ps5debug-NG by OSR v1.3.2 [mock]\x00" + (b"1.1" if self.turbo else b"0.0")
            conn.sendall(struct.pack("<I", len(text)) + text)
        elif cmd == 0xBDAACC06:
            st(conn, SUCCESS)
        elif cmd == 0xBDDD0004:
            _, n = struct.unpack("<II", body)
            self._recv(conn, n)
            st(conn, SUCCESS)
        elif cmd == 0xBDDD0006:
            st(conn, SUCCESS)
            pid = g.pid if self.foreground else 0
            conn.sendall(struct.pack("<i16s64s40s16s", pid, g.title_id.encode(), b"IV0000-" + g.title_id.encode(),
                                     g.name.encode(), g.version.encode()))
        elif cmd == 0xBDAA0004:
            st(conn, SUCCESS)
            conn.sendall(struct.pack("<I", len(g.regions)))
            for r in g.regions:
                conn.sendall(struct.pack("<32sQQQH", r.name.encode(), r.start, r.end, 0, r.prot))
        elif cmd == 0xBDAA0002:
            _, address, n = struct.unpack("<IQI", body)
            st(conn, SUCCESS)
            conn.sendall(g.read(address, n))
        elif cmd == 0xBDAA0003:
            _, address, n = struct.unpack("<IQI", body)
            st(conn, SUCCESS)
            st(conn, SUCCESS if g.write(address, self._recv(conn, n)) else ERROR)
        elif cmd == 0xBDAACC04:
            _, count, flags = struct.unpack("<III", body)
            st(conn, SUCCESS)
            statuses = bytearray()
            for _ in range(count):
                address, n = struct.unpack("<QI", self._recv(conn, 12))
                statuses.append(0 if g.write(address, self._recv(conn, n)) else 4)
            if flags & 1:
                conn.sendall(bytes(statuses))
            st(conn, SUCCESS)
        elif cmd == 0xBDBB0500:
            pid, state = struct.unpack("<IB", body)
            g.stops.append((pid, state))
            st(conn, SUCCESS)
        elif cmd == 0xBDAACCFF:
            magic, flags = struct.unpack("<II", body)
            if magic != 0xBB40E64D:
                return st(conn, DATA_NULL)
            st(conn, SUCCESS)
            challenge = bytes((i * 7 + 3) & 0xFF for i in range(64))
            conn.sendall(struct.pack("<H", 64) + challenge)
            answer = self._recv(conn, 64)
            good = bytes(a ^ b for a, b in zip(challenge, keystream()))
            if answer == good and flags & 2:
                self.auth_ok = True
            st(conn, SUCCESS if answer == good else DATA_NULL)
        elif cmd == 0xBDAACC01:
            pid, address, n, type_id, cmp, align, len_data = struct.unpack("<IQIBBBI", body)
            if not self.auth_ok or len_data == 0:
                return st(conn, DATA_NULL)
            st(conn, SUCCESS)
            pattern = self._read_value(conn, cmp, len_data)
            st(conn, SUCCESS)
            entries = [struct.pack("<I", a - address) + v for a, v in self._scan_range(address, n, type_id, cmp, pattern)]
            self._send_blocks(conn, entries)
            st(conn, SUCCESS)
        elif cmd == 0xBDAACC02:
            pid, base, type_id, cmp, len_data = struct.unpack("<IQBBI", body)
            if not self.auth_ok:
                return st(conn, DATA_NULL)
            st(conn, SUCCESS)
            pattern = self._read_value(conn, cmp, len_data)
            size = TYPE_SIZE[type_id]
            entry = 4 + (size if cmp in NEEDS_PREVIOUS else 0)
            while True:
                (chunk_len,) = struct.unpack("<I", self._recv(conn, 4))
                if chunk_len == 0xFFFFFFFF:
                    break
                assert chunk_len <= 0x40000
                chunk = self._recv(conn, chunk_len)
                out, last = [], -1
                for o in range(0, chunk_len - entry + 1, entry):
                    (offset,) = struct.unpack("<I", chunk[o:o + 4])
                    assert offset > last, "candidates must be ascending"
                    last = offset
                    prev = chunk[o + 4:o + entry] if entry > 4 else None
                    mem = g.read(base + offset, size)
                    if compare(cmp, type_id, mem, pattern, prev):
                        out.append(struct.pack("<I", offset) + mem)
                self._send_blocks(conn, out)
            st(conn, SUCCESS)
        elif cmd == 0xBDAACC03:
            pid, count = struct.unpack("<II", body)
            if not self.auth_ok:
                return st(conn, DATA_NULL)
            st(conn, SUCCESS)
            wanted = [struct.unpack("<QI", self._recv(conn, 12)) for _ in range(count)]
            conn.sendall(b"".join(g.read(a, n) for a, n in wanted) + SENTINEL)
        elif cmd == 0xBDAACC10:
            if not self.turbo:
                return st(conn, ERROR)
            st(conn, SUCCESS)
            conn.sendall(struct.pack("<IIII", 1, 0x01 | 0x04 | 0x08 | 0x10, 4, 0))
        elif cmd == 0xBDAACC11:
            pid, address, n, type_id, cmp, align, len_data, flags = struct.unpack("<IQIBBBII", body)
            if not self.auth_ok:
                return st(conn, DATA_NULL)
            st(conn, SUCCESS)
            pattern = self._read_value(conn, cmp, len_data)
            st(conn, SUCCESS)
            assert flags & 0x10, "the plugin always sends a segment list"
            (count,) = struct.unpack("<I", self._recv(conn, 4))
            segments = [struct.unpack("<QI", self._recv(conn, 12)) for _ in range(count)]
            self.segments_seen = segments
            total = sum(length for _, length in segments)
            if flags & 0x04:  # snapshot
                conn.sendall(struct.pack("<QQ", total // TYPE_SIZE[type_id], total))
                records = []
                done = 0
                for start, length in segments:
                    records += list(self._scan_range(start, length, type_id, 11, b"", bool(flags & 0x08)))
                    done += length
                    conn.sendall(struct.pack("<Q", done))
                conn.sendall(SENTINEL)
                session["records"], session["type"] = records, type_id
                conn.sendall(struct.pack("<IQ", 1, len(records)))
                return st(conn, SUCCESS)
            records = []
            for start, length in segments:
                records += list(self._scan_range(start, length, type_id, cmp, pattern))
            if len(records) > self.resident_cap:
                conn.sendall(struct.pack("<IQ", 0, 0) + SENTINEL)
                return st(conn, SUCCESS)
            session["records"], session["type"] = records, type_id
            conn.sendall(struct.pack("<IQ", 1, len(records)))
            st(conn, SUCCESS)
        elif cmd == 0xBDAACC12:
            pid, base, type_id, cmp, len_data, flags = struct.unpack("<IQBBII", body)
            if not self.auth_ok or session["records"] is None:
                return st(conn, DATA_NULL)
            st(conn, SUCCESS)
            pattern = self._read_value(conn, cmp, len_data)
            size = TYPE_SIZE[type_id]
            kept = []
            for address, old in session["records"]:
                mem = g.read(address, size)
                if compare(cmp, type_id, mem, pattern, old):
                    kept.append((address, mem))
            session["records"] = kept
            conn.sendall(SENTINEL + struct.pack("<Q", len(kept)))
            st(conn, SUCCESS)
        elif cmd == 0xBDAACC13:
            start, count, _ = struct.unpack("<III", body)
            if session["records"] is None:
                return st(conn, DATA_NULL)
            st(conn, SUCCESS)
            window = session["records"][start:start + count]
            conn.sendall(struct.pack("<I", len(window)) + b"".join(struct.pack("<Q", a) + v + v for a, v in window))
            st(conn, SUCCESS)
        elif cmd == 0xBDAACC14:
            session["records"] = None
            st(conn, SUCCESS)
        elif cmd == 0xBDAACC16:
            st(conn, SUCCESS)
            readable = [r for r in g.regions if r.prot & 1]
            conn.sendall(struct.pack("<I", len(readable)))
            for r in readable:
                slow = any(s <= r.start < e for s, e in self.slow)
                conn.sendall(struct.pack("<QQIIII", r.start, r.end, r.prot, 1 if slow else 0, 40 if slow else 900, 0))
            st(conn, SUCCESS)
        elif cmd == 0xBDAACC17:
            st(conn, SUCCESS)
        else:
            st(conn, ERROR)


class ElfLoader:
    """Stands in for the ELF loader on port 9020: calls on_elf with what it received."""

    def __init__(self, on_elf):
        self.sock = socket.socket()
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.sock.listen(2)
        self.on_elf = on_elf
        threading.Thread(target=self._run, daemon=True).start()

    def _run(self):
        while True:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            data = bytearray()
            while True:
                chunk = conn.recv(65536)
                if not chunk:
                    break
                data += chunk
            conn.close()
            self.on_elf(bytes(data))
