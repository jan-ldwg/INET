// SPDX-License-Identifier: GPL-2.0
#include <linux/bpf.h>
#include <linux/if_ether.h>
#include <linux/in.h>
#include <linux/ip.h>
#include <linux/ipv6.h>
#include <linux/udp.h>

#include <bpf/bpf_endian.h>
#include <bpf/bpf_helpers.h>

#ifndef NULL
#define NULL ((void *)0)
#endif

/* run.sh defines V6_IFINDEX and V4_IFINDEX after creating the interfaces. */

#define IP_DF 0x4000
#define IP_MF 0x2000
#define IP_OFFSET 0x1fff
#define HEADER_GROWTH ((int)(sizeof(struct ipv6hdr) - sizeof(struct iphdr)))

static const unsigned char TRANSLATOR_MAC[ETH_ALEN] = {0x02, 0, 0, 0, 0x64, 0x01};
static const unsigned char V6_HOST_MAC[ETH_ALEN] = {0x02, 0, 0, 0, 0x64, 0x06};
static const unsigned char V4_HOST_MAC[ETH_ALEN] = {0x02, 0, 0, 0, 0x64, 0x04};

/* Well-known NAT64 prefix 64:ff9b::/96 (RFC 6052), as three 32-bit words. */
#define NAT64_PREFIX0 bpf_htonl(0x0064ff9b)
/* The IPv6 host 2001:db8::1 appears to IPv4 hosts as 192.0.2.1. */
#define V6_CLIENT0 bpf_htonl(0x20010db8)
#define V6_CLIENT3 bpf_htonl(1)
#define V4_CLIENT bpf_htonl(0xc0000201)

static __always_inline __u8 ipv6_traffic_class(const struct ipv6hdr *ipv6)
{
    return ipv6->priority << 4 | ipv6->flow_lbl[0] >> 4;
}

/*
 * Return the IPv6 header if the frame is Ethernet + IPv6 + UDP and all three
 * headers lie inside the packet. Return NULL for anything else.
 */
static __always_inline struct ipv6hdr *parse_ipv6_udp(struct xdp_md *ctx)
{
    /* BEGIN STUDENT SOLUTION: parse_ipv6_udp */
    /* TODO: Return the IPv6 header if the frame is Ethernet + IPv6 + UDP.
     * Check that all three headers lie before ctx->data_end. */
    (void)ctx;
    return NULL;
    /* END STUDENT SOLUTION: parse_ipv6_udp */
}

/*
 * Replace the IPv6 header with an IPv4 header (RFC 7915, section 5.1).
 * The caller has checked that the Ethernet, IPv6 and UDP headers are in the
 * packet. Set every IPv4 field except the checksum, which the caller computes
 * afterwards together with the UDP checksum. Return 0 on success.
 */
static __always_inline int translate_6to4(struct xdp_md *ctx, __be32 ipv4_src)
{
    /* BEGIN STUDENT SOLUTION: translate_6to4 */
    /* TODO: Build the IPv4 header from the IPv6 header, remove 20 bytes with
     * bpf_xdp_adjust_head(), and write the Ethernet and IPv4 headers. */
    (void)ctx;
    (void)ipv4_src;
    return -1;
    /* END STUDENT SOLUTION: translate_6to4 */
}

/* Replace the IPv4 header with an IPv6 header (RFC 7915, section 4.1). */
static __always_inline int translate_4to6(struct xdp_md *ctx, const struct in6_addr *ipv6_dst)
{
    void *data = (void *)(long)ctx->data;
    void *end = (void *)(long)ctx->data_end;
    struct ethhdr *old_eth = data;
    struct iphdr *ipv4 = (void *)(old_eth + 1);
    if ((void *)(ipv4 + 1) > end)
        return -1;

    struct ethhdr eth;
    __builtin_memcpy(&eth, old_eth, sizeof(eth));
    eth.h_proto = bpf_htons(ETH_P_IPV6);
    struct ipv6hdr ipv6 = {
        .version = 6,
        .priority = ipv4->tos >> 4,
        .flow_lbl = {(__u8)(ipv4->tos << 4), 0, 0},
        .payload_len = bpf_htons(bpf_ntohs(ipv4->tot_len) - sizeof(struct iphdr)),
        .nexthdr = ipv4->protocol,
        .hop_limit = ipv4->ttl - 1,
        .saddr.in6_u.u6_addr32 = {NAT64_PREFIX0, 0, 0, ipv4->saddr},
        .daddr = *ipv6_dst,
    };

    if (bpf_xdp_adjust_head(ctx, -HEADER_GROWTH) != 0)
        return -1;
    data = (void *)(long)ctx->data;
    end = (void *)(long)ctx->data_end;
    struct ethhdr *new_eth = data;
    struct ipv6hdr *new_ipv6 = (void *)(new_eth + 1);
    if ((void *)(new_ipv6 + 1) > end)
        return -1;
    __builtin_memcpy(new_eth, &eth, sizeof(eth));
    __builtin_memcpy(new_ipv6, &ipv6, sizeof(ipv6));
    return 0;
}

static __always_inline __u16 fold(__s64 sum)
{
    __u32 folded = (__u32)sum;
    folded = (folded & 0xffff) + (folded >> 16);
    folded = (folded & 0xffff) + (folded >> 16);
    return (__u16)folded;
}

/*
 * The UDP pseudo-header holds the length and protocol in both IP versions, so
 * only the addresses change. Replace their contribution to the UDP checksum.
 */
static __always_inline __sum16 udp_checksum_update(__sum16 check, __be32 *old_addresses,
                                                   __u32 old_size, __be32 *new_addresses,
                                                   __u32 new_size)
{
    __u16 updated = ~fold(bpf_csum_diff(old_addresses, old_size, new_addresses, new_size,
                                        (__u16)~check));
    return updated ? updated : 0xffff;
}

static __always_inline int set_next_hop(struct xdp_md *ctx, const unsigned char *next_hop)
{
    struct ethhdr *eth = (void *)(long)ctx->data;
    if ((void *)(eth + 1) > (void *)(long)ctx->data_end)
        return -1;
    __builtin_memcpy(eth->h_source, TRANSLATOR_MAC, ETH_ALEN);
    __builtin_memcpy(eth->h_dest, next_hop, ETH_ALEN);
    return 0;
}

static __always_inline int from_v6_host(struct xdp_md *ctx)
{
    struct ipv6hdr *ipv6 = parse_ipv6_udp(ctx);
    if (ipv6 == NULL || ipv6->hop_limit <= 1)
        return XDP_DROP;

    __be32 *dst = ipv6->daddr.in6_u.u6_addr32;
    __be32 *src = ipv6->saddr.in6_u.u6_addr32;
    if (dst[0] != NAT64_PREFIX0 || dst[1] != 0 || dst[2] != 0 ||
        src[0] != V6_CLIENT0 || src[1] != 0 || src[2] != 0 || src[3] != V6_CLIENT3)
        return XDP_DROP;

    /* Keep what the checksum update needs from the IPv6 header. */
    struct in6_addr old_addresses[2];
    __builtin_memcpy(old_addresses, &ipv6->saddr, sizeof(old_addresses));

    if (translate_6to4(ctx, V4_CLIENT) != 0)
        return XDP_DROP;

    void *end = (void *)(long)ctx->data_end;
    struct ethhdr *eth = (void *)(long)ctx->data;
    struct iphdr *ipv4 = (void *)(eth + 1);
    struct udphdr *udp = (void *)(ipv4 + 1);
    if ((void *)(udp + 1) > end)
        return XDP_DROP;
    __be32 new_addresses[2] = {ipv4->saddr, ipv4->daddr};
    udp->check = udp_checksum_update(udp->check, (__be32 *)old_addresses,
                                     sizeof(old_addresses), new_addresses,
                                     sizeof(new_addresses));
    ipv4->check = 0;
    ipv4->check = ~fold(bpf_csum_diff(0, 0, (__be32 *)ipv4, sizeof(*ipv4), 0));

    if (set_next_hop(ctx, V4_HOST_MAC) != 0)
        return XDP_DROP;
    return bpf_redirect(V4_IFINDEX, 0);
}

static __always_inline int from_v4_host(struct xdp_md *ctx)
{
    void *end = (void *)(long)ctx->data_end;
    struct ethhdr *eth = (void *)(long)ctx->data;
    struct iphdr *ipv4 = (void *)(eth + 1);
    struct udphdr *udp = (void *)(ipv4 + 1);
    if ((void *)(udp + 1) > end || eth->h_proto != bpf_htons(ETH_P_IP) ||
        ipv4->version != 4 || ipv4->ihl != 5 ||
        (ipv4->frag_off & bpf_htons(IP_MF | IP_OFFSET)) != 0 ||
        ipv4->protocol != IPPROTO_UDP || ipv4->ttl <= 1 || ipv4->daddr != V4_CLIENT)
        return XDP_DROP;

    __be32 old_addresses[2] = {ipv4->saddr, ipv4->daddr};
    struct in6_addr client = {.in6_u.u6_addr32 = {V6_CLIENT0, 0, 0, V6_CLIENT3}};
    if (translate_4to6(ctx, &client) != 0)
        return XDP_DROP;

    end = (void *)(long)ctx->data_end;
    eth = (void *)(long)ctx->data;
    struct ipv6hdr *ipv6 = (void *)(eth + 1);
    udp = (void *)(ipv6 + 1);
    if ((void *)(udp + 1) > end)
        return XDP_DROP;
    struct in6_addr new_addresses[2];
    __builtin_memcpy(new_addresses, &ipv6->saddr, sizeof(new_addresses));
    udp->check = udp_checksum_update(udp->check, old_addresses, sizeof(old_addresses),
                                     (__be32 *)new_addresses, sizeof(new_addresses));

    if (set_next_hop(ctx, V6_HOST_MAC) != 0)
        return XDP_DROP;
    return bpf_redirect(V6_IFINDEX, 0);
}

SEC("xdp")
int nat64(struct xdp_md *ctx)
{
    if (ctx->ingress_ifindex == V6_IFINDEX)
        return from_v6_host(ctx);
    if (ctx->ingress_ifindex == V4_IFINDEX)
        return from_v4_host(ctx);
    return XDP_DROP;
}

char LICENSE[] SEC("license") = "GPL";
