import time

from scapy.all import ICMPv6EchoRequest, IP, IPv6, AsyncSniffer, Ether, Raw, UDP, sendp

TRANSLATOR = "02:00:00:00:64:01"
V6_HOST = "02:00:00:00:64:06"
V4_HOST = "02:00:00:00:64:04"

V6_CLIENT = "2001:db8::1"  # Mapped to 192.0.2.1 for the IPv4 side.
V4_CLIENT = "192.0.2.1"
V4_SERVER = "198.51.100.2"
V4_SERVER_AS_V6 = "64:ff9b::c633:6402"  # 64:ff9b::198.51.100.2


def payload(case_id):
    return Raw(bytes([case_id]) * 40)


def from_v6(case_id, src=V6_CLIENT, dst=V4_SERVER_AS_V6, hlim=64, l4=None):
    l4 = UDP(sport=40000, dport=53) if l4 is None else l4
    return (Ether(src=V6_HOST, dst=TRANSLATOR) /
            IPv6(src=src, dst=dst, hlim=hlim, tc=0x20) / l4 / payload(case_id))


def from_v4(case_id, src=V4_SERVER, dst=V4_CLIENT, ttl=64):
    return (Ether(src=V4_HOST, dst=TRANSLATOR) /
            IP(src=src, dst=dst, ttl=ttl, tos=0x20, id=7) /
            UDP(sport=53, dport=40000) / payload(case_id))


def wrong_ether_type(case_id):
    frame = from_v6(case_id)
    frame.type = 0x88B5
    return frame


def truncated_v6(case_id):
    """Announces UDP but ends 1 byte before the end of the UDP header."""
    return (Ether(src=V6_HOST, dst=TRANSLATOR) /
            IPv6(src=V6_CLIENT, dst=V4_SERVER_AS_V6, nh=17, plen=7) / marker(case_id))


def marker(case_id):
    return Raw(bytes([case_id]) * 7)


def belongs_to(packet, case_id):
    """Every frame sent for a case carries a run of its case number."""
    return bytes([case_id]) * 5 in bytes(packet)


# Expected output frames. Scapy fills in lengths and both checksums.
def to_v4(case_id):
    return (Ether(src=TRANSLATOR, dst=V4_HOST) /
            IP(src=V4_CLIENT, dst=V4_SERVER, ttl=63, tos=0x20, id=0, flags="DF") /
            UDP(sport=40000, dport=53) / payload(case_id))


def to_v6(case_id):
    return (Ether(src=TRANSLATOR, dst=V6_HOST) /
            IPv6(src=V4_SERVER_AS_V6, dst=V6_CLIENT, hlim=63, tc=0x20) /
            UDP(sport=53, dport=40000) / payload(case_id))


# Label, ingress, frame to send, expected (egress, frame) or None for a drop.
CASES = [
    ("IPv6 UDP is translated to IPv4", "h6", from_v6, ("h4", to_v4)),
    ("IPv4 UDP is translated to IPv6", "h4", from_v4, ("h6", to_v6)),
    ("hop limit 1 is dropped", "h6", lambda i: from_v6(i, hlim=1), None),
    ("destination outside 64:ff9b::/96 is dropped", "h6",
     lambda i: from_v6(i, dst="2001:db8::99"), None),
    ("unmapped IPv6 source is dropped", "h6", lambda i: from_v6(i, src="2001:db8::2"), None),
    ("ICMPv6 is not translated", "h6", lambda i: from_v6(i, l4=ICMPv6EchoRequest()), None),
    ("IPv6 packet behind another EtherType is dropped", "h6", wrong_ether_type, None),
    ("IPv6 frame too short for a UDP header is dropped", "h6", truncated_v6, None),
    ("TTL 1 is dropped", "h4", lambda i: from_v4(i, ttl=1), None),
    ("unmapped IPv4 destination is dropped", "h4",
     lambda i: from_v4(i, dst="192.0.2.99"), None),
]


def main():
    sniffer = AsyncSniffer(iface=["h6", "h4"], filter="inbound")
    sniffer.start()
    time.sleep(0.5)
    for case_id, (_, ingress, build, _) in enumerate(CASES, 1):
        sendp(build(case_id), iface=ingress, verbose=False)
        time.sleep(0.05)
    time.sleep(0.5)
    captured = sniffer.stop()

    failures = 0
    claimed = set()
    for case_id, (label, _, _, expected) in enumerate(CASES, 1):
        # The headers may be rewritten, so look for the case's bytes anywhere.
        observed = [packet for packet in captured if belongs_to(packet, case_id)]
        claimed.update(id(packet) for packet in observed)
        want = [] if expected is None else [(expected[0], bytes(expected[1](case_id)))]
        got = [(packet.sniffed_on, bytes(packet)) for packet in observed]
        matched = got == want
        print(f"{'PASS' if matched else 'FAIL'} {label}")
        if not matched:
            failures += 1
            print(f"     captured on {[interface for interface, _ in got]}")
            if want and len(got) == 1:
                for line in field_differences(Ether(want[0][1]), Ether(got[0][1])):
                    print(f"     {line}")

    unknown = [packet for packet in captured if id(packet) not in claimed]
    print(f"{'PASS' if not unknown else 'FAIL'} no other frames are sent")
    for packet in unknown:
        failures += 1
        print(f"     unexpected on {packet.sniffed_on}: {packet.summary()}")
    return int(failures != 0)


def field_differences(expected, observed):
    """List the header fields that differ, layer by layer."""
    lines = []
    while expected and expected.name != "Raw":
        if observed is None or observed.name != expected.name:
            return lines + [f"expected a {expected.name} header, got "
                            f"{'nothing' if observed is None else observed.name}"]
        for field in expected.fields_desc:
            want = expected.getfieldval(field.name)
            have = observed.getfieldval(field.name)
            if want != have:
                lines.append(f"{expected.name}.{field.name}: expected {want!r}, got {have!r}")
        expected, observed = expected.payload, observed.payload or None
    return lines


if __name__ == "__main__":
    raise SystemExit(main())
