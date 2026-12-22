#ifndef WS09_RDMA_COMMON_H
#define WS09_RDMA_COMMON_H

#include <endian.h>
#include <netdb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rdma/rdma_cma.h>
#include <rdma/rdma_verbs.h>

#define PORT "7491"
#define FILE_SIZE 4096
#define FILE_COUNT 8

/* The server stores file i in slot i of one registered region. */
static const char *const FILE_NAMES[FILE_COUNT] = {
    "index.html", "style.css", "app.js", "logo.png",
    "font.woff2", "data.json", "favicon.ico", "robots.txt",
};

enum control_message {
    FILES_DONE = 1,
};

/* Sent by the server. Multi-byte fields use network byte order. */
struct remote_region {
    uint64_t address;
    uint32_t rkey;
    uint32_t file_count;
};

_Static_assert(sizeof(struct remote_region) == 16, "remote region message size");

struct control_buffers {
    struct remote_region region;
    uint8_t tx;
    uint8_t rx;
};

static inline void check_call(int result, const char *operation)
{
    if (result != 0) {
        perror(operation);
        exit(EXIT_FAILURE);
    }
}

static inline void fail(const char *message)
{
    fprintf(stderr, "%s\n", message);
    exit(EXIT_FAILURE);
}

static inline struct rdma_cm_id *create_endpoint(const char *address, int flags)
{
    struct rdma_addrinfo hints = {
        .ai_flags = flags,
        .ai_family = AF_INET,
        .ai_port_space = RDMA_PS_TCP,
        .ai_qp_type = IBV_QPT_RC,
    };
    struct ibv_qp_init_attr qp = {
        .qp_type = IBV_QPT_RC,
        .cap = {
            .max_send_wr = 8,
            .max_recv_wr = 1,
            .max_send_sge = 1,
            .max_recv_sge = 1,
        },
    };
    struct rdma_addrinfo *resolved;
    struct rdma_cm_id *endpoint;

    int result = rdma_getaddrinfo(address, PORT, &hints, &resolved);
    if (result != 0) {
        fprintf(stderr, "rdma_getaddrinfo: %s\n", gai_strerror(result));
        exit(EXIT_FAILURE);
    }
    check_call(rdma_create_ep(&endpoint, resolved, NULL, &qp), "rdma_create_ep");
    rdma_freeaddrinfo(resolved);
    return endpoint;
}

static inline struct ibv_wc wait_completion(struct rdma_cm_id *endpoint,
                                            enum ibv_wc_opcode opcode)
{
    struct ibv_wc completion;
    int result;

    do {
        result = opcode == IBV_WC_RECV
            ? rdma_get_recv_comp(endpoint, &completion)
            : rdma_get_send_comp(endpoint, &completion);
    } while (result == 0);

    if (result < 0)
        check_call(result, "read completion queue");
    if (completion.status != IBV_WC_SUCCESS) {
        fprintf(stderr, "RDMA completion: %s\n", ibv_wc_status_str(completion.status));
        exit(EXIT_FAILURE);
    }
    if (completion.opcode != opcode)
        fail("Unexpected completion opcode");
    return completion;
}

static inline void send_control(struct rdma_cm_id *endpoint, void *buffer,
                                size_t length, struct ibv_mr *mr)
{
    check_call(rdma_post_send(endpoint, NULL, buffer, length, mr, IBV_SEND_SIGNALED),
               "post control SEND");
    wait_completion(endpoint, IBV_WC_SEND);
}

static inline void receive_control(struct rdma_cm_id *endpoint, size_t length)
{
    struct ibv_wc completion = wait_completion(endpoint, IBV_WC_RECV);
    if (completion.byte_len != length)
        fail("Unexpected control message length");
}

/* Deterministic contents so the client can check what it read. */
static inline void fill_file(uint8_t file[FILE_SIZE], unsigned int slot)
{
    for (size_t i = 0; i < FILE_SIZE; ++i)
        file[i] = (uint8_t)(1 + 31 * slot + i % 251);
}

static inline unsigned int file_slot(const char *name)
{
    for (unsigned int slot = 0; slot < FILE_COUNT; ++slot) {
        if (strcmp(FILE_NAMES[slot], name) == 0)
            return slot;
    }
    fprintf(stderr, "Unknown file %s\n", name);
    exit(EXIT_FAILURE);
}

#endif
