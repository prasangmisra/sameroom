"""Sends audio-sized packets from one relay place to another and counts them.

relaycheck.py https://the-service      uses only the Python standard library.
"""
import hashlib, hmac, json, os, socket, struct, sys, time, urllib.request

COOKIE = 0x2112A442
ALLOCATE, REFRESH, PERMIT, SEND, DATA = 0x003, 0x004, 0x008, 0x016, 0x017


def attr(kind, value):
    return struct.pack("!HH", kind, len(value)) + value + b"\0" * (-len(value) % 4)


def message(kind, attrs, key=None):
    head = lambda n: struct.pack("!HHI", kind, n, COOKIE) + tid
    tid = os.urandom(12)
    if key:
        attrs += attr(0x0008, hmac.new(key, head(len(attrs) + 24) + attrs, hashlib.sha1).digest())
    return head(len(attrs)) + attrs


def parse(packet):
    out, at = {}, 20
    while at + 4 <= len(packet):
        kind, n = struct.unpack_from("!HH", packet, at)
        out.setdefault(kind, packet[at + 4:at + 4 + n])
        at += 4 + n + (-n % 4)
    return struct.unpack_from("!H", packet)[0], out


def xor_address(ip, port):
    raw = struct.unpack("!I", socket.inet_aton(ip))[0]
    return struct.pack("!BBHI", 0, 1, port ^ (COOKIE >> 16), raw ^ COOKIE)


def read_address(v):
    _, _, port, raw = struct.unpack("!BBHI", v[:8])
    return socket.inet_ntoa(struct.pack("!I", raw ^ COOKIE)), port ^ (COOKIE >> 16)


class Place:
    def __init__(self, server, user, password):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.connect(server)
        _, a = self.ask(message(ALLOCATE, attr(0x19, b"\x11\0\0\0")))
        self.auth = attr(0x06, user.encode()) + attr(0x14, a[0x14]) + attr(0x15, a[0x15])
        self.key = hashlib.md5(b":".join([user.encode(), a[0x14], password.encode()])).digest()
        kind, a = self.ask(message(ALLOCATE, attr(0x19, b"\x11\0\0\0") + self.auth, self.key))
        if kind != 0x103:
            sys.exit("FAILED: no place, error %r" % a.get(9))
        self.address = read_address(a[0x16])

    def ask(self, m):
        self.sock.settimeout(1)
        for _ in range(5):
            self.sock.send(m)
            try:
                return parse(self.sock.recv(4096))
            except socket.timeout:
                pass
        sys.exit("FAILED: the relay doesn't answer")

    def permit(self, other):
        kind, a = self.ask(message(PERMIT, attr(0x12, xor_address(*other.address)) + self.auth, self.key))
        if kind != 0x108:
            sys.exit("FAILED: not allowed to reach the other place, error %r" % a.get(9))

    def send(self, other, data):
        self.sock.send(message(SEND, attr(0x12, xor_address(*other.address)) + attr(0x13, data)))


def main():
    request = urllib.request.Request(sys.argv[1] + "/relay", data=b"-", method="POST", headers={"User-Agent": "SameRoom"})
    servers = json.load(urllib.request.urlopen(request, timeout=15))["iceServers"]
    server = next(s for s in servers if s.get("username"))
    url = next(u for u in server["urls"] if u.startswith("turn:") and "transport=tcp" not in u)
    host, _, port = url[5:].split("?")[0].partition(":")
    where = (socket.gethostbyname(host), int(port or 3478))
    a, b = (Place(where, server["username"], server["credential"]) for _ in range(2))
    a.permit(b)
    b.permit(a)
    total, got, delays = 3000, set(), []
    b.sock.setblocking(False)

    def collect():
        while True:
            try:
                kind, attrs = parse(b.sock.recv(4096))
            except BlockingIOError:
                return
            if kind == DATA and 0x13 in attrs:
                n, t = struct.unpack_from("!Id", attrs[0x13])
                got.add(n)
                delays.append(time.perf_counter() - t)

    start = time.perf_counter()
    for n in range(total):   # 300 a second, about what the backing track needs
        a.send(b, struct.pack("!Id", n, time.perf_counter()) + bytes(1000))
        while time.perf_counter() < start + (n + 1) / 300:
            collect()
            time.sleep(0.0005)
    end = time.perf_counter() + 1
    while time.perf_counter() < end:
        collect()
        time.sleep(0.005)
    delays.sort()
    print("%d of %d packets arrived, typical delay %.0f ms" % (len(got), total, 1000 * delays[len(delays) // 2]) if delays else "nothing arrived")
    ok = len(got) > total * 0.97
    print("PASSED" if ok else "FAILED")
    sys.exit(not ok)


main()
