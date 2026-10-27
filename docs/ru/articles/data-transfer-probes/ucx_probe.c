#include <ucp/api/ucp.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

static void finish(ucp_worker_h a, ucp_worker_h b, void* r) {
    assert(!UCS_PTR_IS_ERR(r));
    if (!r) return;
    const time_t end = time(NULL) + 10;
    while (ucp_request_check_status(r) == UCS_INPROGRESS) {
        ucp_worker_progress(a);
        ucp_worker_progress(b);
        assert(time(NULL) < end);
    }
    assert(ucp_request_check_status(r) == UCS_OK);
    ucp_request_free(r);
}
int main(void) {
    ucp_config_t* config;
    assert(ucp_config_read(NULL, NULL, &config) == UCS_OK);
    ucp_params_t params = {.field_mask = UCP_PARAM_FIELD_FEATURES, .features = UCP_FEATURE_TAG};
    ucp_context_h context;
    assert(ucp_init(&params, config, &context) == UCS_OK);
    ucp_config_release(config);
    ucp_worker_params_t wp = {.field_mask = UCP_WORKER_PARAM_FIELD_THREAD_MODE, .thread_mode = UCS_THREAD_MODE_SINGLE};
    ucp_worker_h sender, receiver;
    assert(ucp_worker_create(context, &wp, &sender) == UCS_OK);
    assert(ucp_worker_create(context, &wp, &receiver) == UCS_OK);
    ucp_address_t* address;
    size_t address_size;
    assert(ucp_worker_get_address(receiver, &address, &address_size) == UCS_OK);
    ucp_ep_params_t ep_params = {.field_mask = UCP_EP_PARAM_FIELD_REMOTE_ADDRESS, .address = address};
    ucp_ep_h ep;
    assert(ucp_ep_create(sender, &ep_params, &ep) == UCS_OK);
    ucp_worker_release_address(receiver, address);
    uint32_t source[8] = {0, 1, 2, 3, 4, 5, 6, 7}, target[8] = {0};
    const unsigned offsets[2] = {2, 6}, counts[2] = {2, 1};
    const ucp_request_param_t op = {0};
    for (unsigned i = 0; i < 2; ++i) {
        void* recv =
            ucp_tag_recv_nbx(receiver, target + offsets[i], counts[i] * sizeof(uint32_t), 42 + i, UINT64_MAX, &op);
        void* send = ucp_tag_send_nbx(ep, source + offsets[i], counts[i] * sizeof(uint32_t), 42 + i, &op);
        finish(sender, receiver, send);
        finish(sender, receiver, recv);
    }
    for (unsigned i = 0; i < 8; ++i) assert(target[i] == ((i == 2 || i == 3 || i == 6) ? i : 0));
    puts("PASS: two explicit ranges delivered between workers via selected transport");
    source[2] = 99;
    assert(target[2] == 2);
    puts("PASS: changing source does not automatically update receiver (no replica coherence)");
    finish(sender, receiver, ucp_ep_close_nbx(ep, &op));
    ucp_worker_destroy(sender);
    ucp_worker_destroy(receiver);
    ucp_cleanup(context);
    return 0;
}
