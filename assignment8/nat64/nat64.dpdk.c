#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_ip6.h>
#include <rte_mbuf.h>
#include <rte_udp.h>

#define BURST_SIZE 32
#define QUEUE_SIZE 64

enum translator_port { V6_PORT, V4_PORT, PORT_COUNT };

static const struct rte_ether_addr TRANSLATOR_MAC = {{0x02, 0, 0, 0, 0x64, 0x01}};
static const struct rte_ether_addr V6_HOST_MAC = {{0x02, 0, 0, 0, 0x64, 0x06}};
static const struct rte_ether_addr V4_HOST_MAC = {{0x02, 0, 0, 0, 0x64, 0x04}};

/* Well-known NAT64 prefix 64:ff9b::/96 (RFC 6052). */
static const uint8_t NAT64_PREFIX[12] = {0x00, 0x64, 0xff, 0x9b};
/* The IPv6 host 2001:db8::1 appears to IPv4 hosts as 192.0.2.1. */
static const struct rte_ipv6_addr V6_CLIENT = RTE_IPV6(0x2001, 0x0db8, 0, 0, 0, 0, 0, 1);
static const rte_be32_t V4_CLIENT = RTE_BE32(RTE_IPV4(192, 0, 2, 1));

#define IPV6_FRAME (sizeof(struct rte_ether_hdr) + sizeof(struct rte_ipv6_hdr))
#define IPV4_FRAME (sizeof(struct rte_ether_hdr) + sizeof(struct rte_ipv4_hdr))
#define HEADER_GROWTH (sizeof(struct rte_ipv6_hdr) - sizeof(struct rte_ipv4_hdr))

static volatile sig_atomic_t stopping;

static void stop(int signal_number)
{
    (void)signal_number;
    stopping = 1;
}

static uint8_t ipv6_traffic_class(const struct rte_ipv6_hdr *ipv6)
{
    return (uint8_t)(rte_be_to_cpu_32(ipv6->vtc_flow) >> 20);
}

/*
 * Return the IPv6 header if the frame is Ethernet + IPv6 + UDP and all three
 * headers lie in the first segment. Return NULL for anything else.
 */
static const struct rte_ipv6_hdr *parse_ipv6_udp(const struct rte_mbuf *packet)
{
    /* BEGIN STUDENT SOLUTION: parse_ipv6_udp */
    /* TODO: Return the IPv6 header if the frame is Ethernet + IPv6 + UDP.
     * Check that all three headers lie in the first segment. */
    (void)packet;
    return NULL;
    /* END STUDENT SOLUTION: parse_ipv6_udp */
}

/*
 * Replace the IPv6 header with an IPv4 header (RFC 7915, section 5.1).
 * The caller has checked that the Ethernet, IPv6 and UDP headers are in the
 * first segment. Set every IPv4 field except the checksum, which the caller
 * computes afterwards together with the UDP checksum. Return 0 on success.
 */
static int translate_6to4(struct rte_mbuf *packet, rte_be32_t ipv4_src)
{
    /* BEGIN STUDENT SOLUTION: translate_6to4 */
    /* TODO: Build the IPv4 header from the IPv6 header, remove 20 bytes with
     * rte_pktmbuf_adj(), and write the Ethernet and IPv4 headers. */
    (void)packet;
    (void)ipv4_src;
    return -1;
    /* END STUDENT SOLUTION: translate_6to4 */
}

/* Replace the IPv4 header with an IPv6 header (RFC 7915, section 4.1). */
static int translate_4to6(struct rte_mbuf *packet, const struct rte_ipv6_addr *ipv6_dst)
{
    const struct rte_ether_hdr *old_ethernet = rte_pktmbuf_mtod(packet, const void *);
    const struct rte_ipv4_hdr *ipv4 = (const void *)(old_ethernet + 1);
    struct rte_ether_hdr ethernet = *old_ethernet;
    struct rte_ipv6_hdr ipv6 = {
        .vtc_flow = rte_cpu_to_be_32(6u << 28 | (uint32_t)ipv4->type_of_service << 20),
        .payload_len = rte_cpu_to_be_16(rte_be_to_cpu_16(ipv4->total_length) -
                                        sizeof(struct rte_ipv4_hdr)),
        .proto = ipv4->next_proto_id,
        .hop_limits = ipv4->time_to_live - 1,
        .dst_addr = *ipv6_dst,
    };
    memcpy(ipv6.src_addr.a, NAT64_PREFIX, sizeof(NAT64_PREFIX));
    memcpy(&ipv6.src_addr.a[12], &ipv4->src_addr, sizeof(ipv4->src_addr));
    ethernet.ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV6);

    struct rte_ether_hdr *start = (void *)rte_pktmbuf_prepend(packet, HEADER_GROWTH);
    if (start == NULL)
        return -1;
    memcpy(start, &ethernet, sizeof(ethernet));
    memcpy(start + 1, &ipv6, sizeof(ipv6));
    return 0;
}

/* Both translations change the UDP pseudo-header, so recompute the checksums. */
static void finish_ipv4(struct rte_mbuf *packet)
{
    struct rte_ipv4_hdr *ipv4 = rte_pktmbuf_mtod_offset(packet, void *, sizeof(struct rte_ether_hdr));
    struct rte_udp_hdr *udp = (void *)(ipv4 + 1);
    ipv4->hdr_checksum = 0;
    ipv4->hdr_checksum = rte_ipv4_cksum(ipv4);
    udp->dgram_cksum = 0;
    udp->dgram_cksum = rte_ipv4_udptcp_cksum(ipv4, udp);
}

static void finish_ipv6(struct rte_mbuf *packet)
{
    struct rte_ipv6_hdr *ipv6 = rte_pktmbuf_mtod_offset(packet, void *, sizeof(struct rte_ether_hdr));
    struct rte_udp_hdr *udp = (void *)(ipv6 + 1);
    udp->dgram_cksum = 0;
    udp->dgram_cksum = rte_ipv6_udptcp_cksum(ipv6, udp);
}

static void set_next_hop(struct rte_mbuf *packet, const struct rte_ether_addr *next_hop)
{
    struct rte_ether_hdr *ethernet = rte_pktmbuf_mtod(packet, void *);
    ethernet->src_addr = TRANSLATOR_MAC;
    ethernet->dst_addr = *next_hop;
}

static bool from_v6_host(struct rte_mbuf *packet)
{
    const struct rte_ipv6_hdr *ipv6 = parse_ipv6_udp(packet);
    if (ipv6 == NULL || ipv6->hop_limits <= 1 ||
        memcmp(ipv6->dst_addr.a, NAT64_PREFIX, sizeof(NAT64_PREFIX)) != 0 ||
        !rte_ipv6_addr_eq(&ipv6->src_addr, &V6_CLIENT))
        return false;

    if (translate_6to4(packet, V4_CLIENT) != 0)
        return false;
    finish_ipv4(packet);
    set_next_hop(packet, &V4_HOST_MAC);
    return true;
}

static bool from_v4_host(struct rte_mbuf *packet)
{
    const struct rte_ether_hdr *ethernet = rte_pktmbuf_mtod(packet, const void *);
    const struct rte_ipv4_hdr *ipv4 = (const void *)(ethernet + 1);
    if (rte_pktmbuf_data_len(packet) < IPV4_FRAME + sizeof(struct rte_udp_hdr) ||
        ethernet->ether_type != rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4) ||
        ipv4->version_ihl != RTE_IPV4_VHL_DEF ||
        (ipv4->fragment_offset &
         rte_cpu_to_be_16(RTE_IPV4_HDR_MF_FLAG | RTE_IPV4_HDR_OFFSET_MASK)) != 0 ||
        ipv4->next_proto_id != IPPROTO_UDP || ipv4->time_to_live <= 1 ||
        ipv4->dst_addr != V4_CLIENT)
        return false;

    if (translate_4to6(packet, &V6_CLIENT) != 0)
        return false;
    finish_ipv6(packet);
    set_next_hop(packet, &V6_HOST_MAC);
    return true;
}

static void check_port(int result, const char *operation)
{
    if (result < 0)
        rte_exit(EXIT_FAILURE, "%s: %s\n", operation, rte_strerror(-result));
}

static void start_port(uint16_t port, struct rte_mempool *pool, unsigned int socket)
{
    struct rte_eth_conf config = {0};
    check_port(rte_eth_dev_configure(port, 1, 1, &config), "configure port");
    check_port(rte_eth_rx_queue_setup(port, 0, QUEUE_SIZE, socket, NULL, pool), "set up RX queue");
    check_port(rte_eth_tx_queue_setup(port, 0, QUEUE_SIZE, socket, NULL), "set up TX queue");
    check_port(rte_eth_dev_start(port), "start port");
}

int main(int argc, char **argv)
{
    if (rte_eal_init(argc, argv) < 0)
        return EXIT_FAILURE;

    unsigned int socket = rte_socket_id();
    struct rte_mempool *pool = rte_pktmbuf_pool_create(
        "nat64_buffers", 511, 0, 0, RTE_MBUF_DEFAULT_BUF_SIZE, socket);
    if (pool == NULL)
        rte_exit(EXIT_FAILURE, "create packet pool: %s\n", rte_strerror(rte_errno));

    const char *port_names[PORT_COUNT] = {[V6_PORT] = "net_pcap0", [V4_PORT] = "net_pcap1"};
    uint16_t ports[PORT_COUNT];
    for (enum translator_port port = V6_PORT; port < PORT_COUNT; ++port) {
        check_port(rte_eth_dev_get_port_by_name(port_names[port], &ports[port]), port_names[port]);
        start_port(ports[port], pool, socket);
    }

    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    puts("DPDK NAT64 ready");
    fflush(stdout);

    while (!stopping) {
        for (enum translator_port ingress = V6_PORT; ingress < PORT_COUNT; ++ingress) {
            enum translator_port egress = ingress == V6_PORT ? V4_PORT : V6_PORT;
            struct rte_mbuf *received[BURST_SIZE];
            struct rte_mbuf *outgoing[BURST_SIZE];
            uint16_t queued = 0;
            uint16_t count = rte_eth_rx_burst(ports[ingress], 0, received, BURST_SIZE);

            for (uint16_t i = 0; i < count; ++i) {
                struct rte_mbuf *packet = received[i];
                bool translated = ingress == V6_PORT ? from_v6_host(packet) : from_v4_host(packet);
                if (translated)
                    outgoing[queued++] = packet;
                else
                    rte_pktmbuf_free(packet);
            }
            uint16_t sent = queued ? rte_eth_tx_burst(ports[egress], 0, outgoing, queued) : 0;
            for (uint16_t i = sent; i < queued; ++i)
                rte_pktmbuf_free(outgoing[i]);
        }
    }

    for (enum translator_port port = V6_PORT; port < PORT_COUNT; ++port) {
        check_port(rte_eth_dev_stop(ports[port]), "stop port");
        check_port(rte_eth_dev_close(ports[port]), "close port");
    }
    rte_mempool_free(pool);
    rte_eal_cleanup();
    return EXIT_SUCCESS;
}
