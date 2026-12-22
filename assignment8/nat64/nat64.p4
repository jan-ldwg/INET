#include <core.p4>
#include <v1model.p4>

const bit<16> TYPE_IPV4 = 0x0800;
const bit<16> TYPE_IPV6 = 0x86dd;
const bit<8> PROTO_UDP = 17;

const bit<9> V6_PORT = 1;
const bit<9> V4_PORT = 2;
const bit<48> TRANSLATOR_MAC = 0x020000006401;
const bit<48> V6_HOST_MAC = 0x020000006406;
const bit<48> V4_HOST_MAC = 0x020000006404;

/* Well-known NAT64 prefix 64:ff9b::/96 (RFC 6052). */
const bit<96> NAT64_PREFIX = 0x0064ff9b0000000000000000;

header ethernet_t {
    bit<48> dst;
    bit<48> src;
    bit<16> ether_type;
}

header ipv6_t {
    bit<4> version;
    bit<8> traffic_class;
    bit<20> flow_label;
    bit<16> payload_len;
    bit<8> next_hdr;
    bit<8> hop_limit;
    bit<128> src;
    bit<128> dst;
}

header ipv4_t {
    bit<4> version;
    bit<4> ihl;
    bit<8> diffserv;
    bit<16> total_len;
    bit<16> identification;
    bit<3> flags;
    bit<13> frag_offset;
    bit<8> ttl;
    bit<8> protocol;
    bit<16> checksum;
    bit<32> src;
    bit<32> dst;
}

header udp_t {
    bit<16> src_port;
    bit<16> dst_port;
    bit<16> length;
    bit<16> checksum;
}

struct headers_t {
    ethernet_t ethernet;
    ipv6_t ipv6;
    ipv4_t ipv4;
    udp_t udp;
}

struct metadata_t {}

parser Parse(packet_in packet, out headers_t hdr, inout metadata_t meta,
             inout standard_metadata_t stdmeta) {
    state start {
        packet.extract(hdr.ethernet);
        transition select(hdr.ethernet.ether_type) {
            TYPE_IPV6: parse_ipv6;
            TYPE_IPV4: parse_ipv4;
            default: accept;
        }
    }

    /* Extract the IPv6 header and continue to parse_udp for UDP only. */
    state parse_ipv6 {
        /* BEGIN STUDENT SOLUTION: parse_ipv6 */
        /* TODO: Extract the IPv6 header. Continue to parse_udp for UDP,
         * accept anything else. */
        transition accept;
        /* END STUDENT SOLUTION: parse_ipv6 */
    }

    /* Only option-free, unfragmented IPv4 packets reach the UDP header. */
    state parse_ipv4 {
        packet.extract(hdr.ipv4);
        transition select(hdr.ipv4.ihl, hdr.ipv4.flags[0:0], hdr.ipv4.frag_offset,
                          hdr.ipv4.protocol) {
            (5, 0, 0, PROTO_UDP): parse_udp;
            default: accept;
        }
    }

    state parse_udp {
        packet.extract(hdr.udp);
        transition accept;
    }
}

control Verify(inout headers_t hdr, inout metadata_t meta) {
    apply {}
}

control Translate(inout headers_t hdr, inout metadata_t meta,
                  inout standard_metadata_t stdmeta) {
    /* Replace the IPv6 header with an IPv4 header (RFC 7915, section 5.1). */
    action translate_6to4(bit<32> ipv4_src) {
        /* BEGIN STUDENT SOLUTION: translate_6to4 */
        /* TODO: Replace the IPv6 header with an IPv4 header. */
        /* END STUDENT SOLUTION: translate_6to4 */
    }

    /* Replace the IPv4 header with an IPv6 header (RFC 7915, section 4.1). */
    action translate_4to6(bit<128> ipv6_dst) {
        hdr.ipv6.setValid();
        hdr.ipv6.version = 6;
        hdr.ipv6.traffic_class = hdr.ipv4.diffserv;
        hdr.ipv6.flow_label = 0;
        hdr.ipv6.payload_len = hdr.ipv4.total_len - 20;
        hdr.ipv6.next_hdr = hdr.ipv4.protocol;
        hdr.ipv6.hop_limit = hdr.ipv4.ttl - 1;
        hdr.ipv6.src = NAT64_PREFIX ++ hdr.ipv4.src;
        hdr.ipv6.dst = ipv6_dst;
        hdr.ethernet.ether_type = TYPE_IPV6;
        hdr.ipv4.setInvalid();
    }

    /* The IPv6 host 2001:db8::1 appears to IPv4 hosts as 192.0.2.1. */
    table v6_sources {
        key = { hdr.ipv6.src: exact; }
        actions = { translate_6to4; NoAction; }
        const default_action = NoAction();
        const entries = {
            0x20010db8000000000000000000000001: translate_6to4(0xc0000201);
        }
    }

    table v4_destinations {
        key = { hdr.ipv4.dst: exact; }
        actions = { translate_4to6; NoAction; }
        const default_action = NoAction();
        const entries = {
            0xc0000201: translate_4to6(0x20010db8000000000000000000000001);
        }
    }

    apply {
        bit<9> egress = 0;
        bit<48> next_hop = 0;

        if (stdmeta.parser_error != error.NoError || !hdr.udp.isValid()) {
            /* Only UDP is translated. */
        } else if (stdmeta.ingress_port == V6_PORT && hdr.ipv6.isValid() &&
                   hdr.ipv6.dst[127:32] == NAT64_PREFIX && hdr.ipv6.hop_limit > 1) {
            if (v6_sources.apply().hit) {
                egress = V4_PORT;
                next_hop = V4_HOST_MAC;
            }
        } else if (stdmeta.ingress_port == V4_PORT && hdr.ipv4.isValid() &&
                   hdr.ipv4.ttl > 1) {
            if (v4_destinations.apply().hit) {
                egress = V6_PORT;
                next_hop = V6_HOST_MAC;
            }
        }

        if (egress == 0) {
            mark_to_drop(stdmeta);
        } else {
            stdmeta.egress_spec = egress;
            hdr.ethernet.src = TRANSLATOR_MAC;
            hdr.ethernet.dst = next_hop;
        }
    }
}

control TranslatorEgress(inout headers_t hdr, inout metadata_t meta,
               inout standard_metadata_t stdmeta) {
    apply {}
}

/* Both translations change the UDP pseudo-header, so the UDP checksum is recomputed. */
control Compute(inout headers_t hdr, inout metadata_t meta) {
    apply {
        update_checksum(hdr.ipv4.isValid(), {
            hdr.ipv4.version, hdr.ipv4.ihl, hdr.ipv4.diffserv, hdr.ipv4.total_len,
            hdr.ipv4.identification, hdr.ipv4.flags, hdr.ipv4.frag_offset,
            hdr.ipv4.ttl, hdr.ipv4.protocol, hdr.ipv4.src, hdr.ipv4.dst
        }, hdr.ipv4.checksum, HashAlgorithm.csum16);

        update_checksum_with_payload(hdr.ipv4.isValid() && hdr.udp.isValid(), {
            hdr.ipv4.src, hdr.ipv4.dst, 8w0, hdr.ipv4.protocol, hdr.udp.length,
            hdr.udp.src_port, hdr.udp.dst_port, hdr.udp.length
        }, hdr.udp.checksum, HashAlgorithm.csum16);

        update_checksum_with_payload(hdr.ipv6.isValid() && hdr.udp.isValid(), {
            hdr.ipv6.src, hdr.ipv6.dst, 16w0, hdr.udp.length, 24w0, hdr.ipv6.next_hdr,
            hdr.udp.src_port, hdr.udp.dst_port, hdr.udp.length
        }, hdr.udp.checksum, HashAlgorithm.csum16);
    }
}

control Deparse(packet_out packet, in headers_t hdr) {
    apply {
        packet.emit(hdr.ethernet);
        packet.emit(hdr.ipv6);
        packet.emit(hdr.ipv4);
        packet.emit(hdr.udp);
    }
}

V1Switch(Parse(), Verify(), Translate(), TranslatorEgress(), Compute(), Deparse()) main;
