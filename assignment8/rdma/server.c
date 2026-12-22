#include "common.h"

int main(int argc, char **argv)
{
    if (argc != 2)
        fail("Usage: server <local IPv4 address>");

    static uint8_t store[FILE_COUNT][FILE_SIZE];
    for (unsigned int slot = 0; slot < FILE_COUNT; ++slot)
        fill_file(store[slot], slot);

    struct rdma_cm_id *listener = create_endpoint(argv[1], RAI_PASSIVE);
    check_call(rdma_listen(listener, 1), "rdma_listen");
    printf("Server listening on %s:%s\n", argv[1], PORT);
    fflush(stdout);

    struct rdma_cm_id *connection;
    check_call(rdma_get_request(listener, &connection), "rdma_get_request");

    struct control_buffers control = {0};
    struct ibv_mr *store_mr = rdma_reg_read(connection, store, sizeof(store));
    if (!store_mr)
        check_call(-1, "register file store");
    struct ibv_mr *control_mr = rdma_reg_msgs(connection, &control, sizeof(control));
    if (!control_mr)
        check_call(-1, "register server control buffers");

    check_call(rdma_post_recv(connection, NULL, &control.rx, sizeof(control.rx), control_mr),
               "post done receive");
    check_call(rdma_accept(connection, NULL), "rdma_accept");

    control.region = (struct remote_region){
        .address = htobe64((uintptr_t)store),
        .rkey = htobe32(store_mr->rkey),
        .file_count = htobe32(FILE_COUNT),
    };
    send_control(connection, &control.region, sizeof(control.region), control_mr);
    printf("Server: published %d files of %d bytes\n", FILE_COUNT, FILE_SIZE);

    /* RDMA READs complete without the server's CPU. Only this message arrives. */
    receive_control(connection, sizeof(control.rx));
    if (control.rx != FILES_DONE)
        fail("Server: expected a files-done message");
    puts("Server: client is done, no read request reached the server application");

    rdma_disconnect(connection);
    rdma_dereg_mr(control_mr);
    rdma_dereg_mr(store_mr);
    rdma_destroy_ep(connection);
    rdma_destroy_ep(listener);
    return EXIT_SUCCESS;
}
