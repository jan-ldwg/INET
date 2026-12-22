#include <errno.h>

#include "common.h"

/* The files this client fetches, all at once. */
#define FETCH_COUNT 3
static const char *const WANTED[FETCH_COUNT] = {"logo.png", "style.css", "data.json"};

/*
 * Copy one file from the server's store into a registered local buffer.
 * The store holds FILE_COUNT files of FILE_SIZE bytes, back to back, starting
 * at store_address. request_id identifies this request in its completion.
 */
static void post_file_read(struct rdma_cm_id *connection, struct ibv_mr *downloads,
                           void *destination, uint64_t store_address, uint32_t store_rkey,
                           unsigned int slot, uint64_t request_id)
{
    /* BEGIN STUDENT SOLUTION */
    /* TODO: Post one signaled RDMA READ for the file in this slot. */
    (void)connection;
    (void)downloads;
    (void)destination;
    (void)store_address;
    (void)store_rkey;
    (void)slot;
    (void)request_id;
    fail("Implement post_file_read in client.c");
    /* END STUDENT SOLUTION */
}

int main(int argc, char **argv)
{
    if (argc != 2)
        fail("Usage: client <server IPv4 address>");

    static uint8_t downloads[FETCH_COUNT][FILE_SIZE];
    struct control_buffers control = {0};
    struct rdma_cm_id *connection = create_endpoint(argv[1], 0);

    /* The NIC writes into this buffer, so it needs local write access. */
    struct ibv_mr *downloads_mr = rdma_reg_msgs(connection, downloads, sizeof(downloads));
    if (!downloads_mr)
        check_call(-1, "register download buffers");
    struct ibv_mr *control_mr = rdma_reg_msgs(connection, &control, sizeof(control));
    if (!control_mr)
        check_call(-1, "register client control buffers");

    check_call(rdma_post_recv(connection, NULL, &control.region,
                              sizeof(control.region), control_mr), "post region receive");
    check_call(rdma_connect(connection, NULL), "rdma_connect");
    receive_control(connection, sizeof(control.region));
    if (be32toh(control.region.file_count) != FILE_COUNT)
        fail("Server advertised an unexpected number of files");
    uint64_t store_address = be64toh(control.region.address);
    uint32_t store_rkey = be32toh(control.region.rkey);

    /* Issue every request before waiting for any of them. */
    for (unsigned int i = 0; i < FETCH_COUNT; ++i) {
        unsigned int slot = file_slot(WANTED[i]);
        post_file_read(connection, downloads_mr, downloads[i], store_address, store_rkey,
                       slot, i);
        printf("Client: requested %s (slot %u)\n", WANTED[i], slot);
    }

    int status = EXIT_SUCCESS;
    int done[FETCH_COUNT] = {0};
    for (unsigned int received = 0; received < FETCH_COUNT; ++received) {
        struct ibv_wc completion = wait_completion(connection, IBV_WC_RDMA_READ);
        uint64_t i = completion.wr_id;
        if (i >= FETCH_COUNT || done[i])
            fail("Completion with an unexpected request ID");
        done[i] = 1;

        uint8_t expected[FILE_SIZE];
        fill_file(expected, file_slot(WANTED[i]));
        if (memcmp(downloads[i], expected, FILE_SIZE) == 0) {
            printf("Client: received %s (%d bytes)\n", WANTED[i], FILE_SIZE);
        } else {
            printf("Client: %s has the wrong contents\n", WANTED[i]);
            status = EXIT_FAILURE;
        }
    }

    /* The reads did not involve the server's CPU, so tell it when we are done. */
    control.tx = FILES_DONE;
    send_control(connection, &control.tx, sizeof(control.tx), control_mr);

    rdma_disconnect(connection);
    rdma_dereg_mr(control_mr);
    rdma_dereg_mr(downloads_mr);
    rdma_destroy_ep(connection);
    return status;
}
