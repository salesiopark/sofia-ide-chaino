/* Core 0 owns the service VM. A session never shares references with its successor. */
static sf_State *service_vm;
int rp_is_slave(void) { return g_board_role == CH_ROLE_SLAVE; }

void rp_module_request_stop(void) {
    if (service_vm) sf_request_stop(service_vm);
}

void chaino_module_reset(void) {
    if (!service_vm) return;
    sf_State *S = service_vm;
    service_vm = NULL;
    vm_set_active(NULL);
    char warning[128] = {0};
    if (!sf_isoom(S) && rp_host_run_exit_hooks(S, warning, sizeof warning))
        send_error(RP_ERR_LOCAL_CLEANUP, warning, strlen(warning));
    sf_close(S);
    rp_host_reset();
    g_last_mem_used = 0;
}

int chaino_module_request(const ch_Frame *req, ch_Frame *resp, char *err, size_t cap) {
    size_t n;
    const uint8_t *image = rp_module_data(&n);
    if (!image) {
        snprintf(err, cap, "no compatible custom module");
        return -1;
    }
    if (req->op == CH_OP_MODULE_API) {
        size_t size;
        const uint8_t *api = rp_module_api(&size);
        unsigned offset = req->len == 2 ? rp_get_u16(req->payload) : 0;
        if (offset >= size) { snprintf(err, cap, "bad API offset"); return -1; }
        size_t take = size-offset > CH_PAYLOAD_MAX-2 ? CH_PAYLOAD_MAX-2 : size-offset;
        rp_put_u16(resp->payload, (uint16_t)size);
        memcpy(resp->payload+2, api+offset, take);
        resp->len = (uint8_t)(take+2);
        return 0;
    }
    if (req->len < 5 || rp_get_u32(req->payload) != rp_module_id()) {
        snprintf(err, cap, "module API mismatch");
        return -1;
    }
    uint8_t op = req->payload[4];
    int fresh = service_vm == NULL;
    if (fresh) {
        if (op != 0) { snprintf(err, cap, "module must be opened first"); return -1; }
        rp_pool_init(&g_vm_pool, g_vm_arena, sizeof g_vm_arena);
        service_vm = sf_newstate(rp_alloc_cb, &g_vm_pool);
        if (!service_vm || rp_host_register(service_vm) != SF_OK) {
            snprintf(err, cap, "module VM registration failed");
            chaino_module_reset();
            return -1;
        }
        sf_setwrite(service_vm, vm_write_cb, NULL);
    }
    sf_State *S = service_vm;
    vm_set_active(S);
    int rc = SF_OK;
    /* Bounded well below the lease. Same monotonic stop checks as exit hooks. */
    rp_hal_begin_exit_hooks(S, 200u);
    if (fresh) {
        rp_module_binding(1);
        rc = sf_runbytecode(S, image, n);
        rp_module_binding(0);
    }
    if (rc == SF_OK && !g_rp_stop_flag)
        rc = rp_module_invoke(S, op, (const char *)req->payload+5, req->len-5);
    int stopped = rp_hal_stop_requested() || sf_stopped(S) || g_rp_stop_flag;
    rp_hal_end_exit_hooks();
    vm_set_active(NULL);
    size_t len = 0;
    const char *s = rc == SF_OK ? sf_tostring(sf_at(S, -1), &len) : NULL;
    int result = -1;
    if (stopped) snprintf(err, cap, "module stopped or timed out");
    else if (!s) {
        const char *msg = rc == SF_ERROR ? sf_errormsg(S, &len) : NULL;
        snprintf(err, cap, "%s", msg ? msg : "module call failed");
    } else if (len > CH_PAYLOAD_MAX) snprintf(err, cap, "module response exceeds 48 bytes");
    else {
        memcpy(resp->payload, s, len);
        resp->len = (uint8_t)len;
        result = 0;
    }
    sf_settop(S, 0);
    sample_usage(S);
    if (stopped || sf_isoom(S)) {
        chaino_slave_reset_session();
        return -2; /* Tell chaino_proto.c that entire Slave session was reset */
    }
    if ((fresh && result) || op == 255) chaino_module_reset();
    return result;
}
