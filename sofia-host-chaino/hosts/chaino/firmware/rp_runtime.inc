static void send_ack(uint8_t req_type, uint8_t seq, uint8_t code) {
    uint8_t p[2] = { req_type, code };
    core0_post_frame(RP_PKT_ACK, seq, p, 2);
}

static void send_nack(uint8_t req_type, uint8_t seq, uint8_t code, const char *msg) {
    uint8_t p[160];
    size_t mlen = msg != NULL ? strlen(msg) : 0;
    if (mlen > sizeof(p) - 2)
        mlen = sizeof(p) - 2;
    p[0] = req_type;
    p[1] = code;
    if (mlen > 0)
        memcpy(p + 2, msg, mlen);
    core0_post_frame(RP_PKT_NACK, seq, p, (uint16_t)(2u + mlen));
}

static void send_status(uint8_t state, int8_t slot, const char *msg) {
    if (g_standalone_mode) return;
    uint8_t p[160];
    size_t mlen = msg != NULL ? strlen(msg) : 0;
    if (mlen > sizeof(p) - 10)
        mlen = sizeof(p) - 10;
    p[0] = state;
    p[1] = (uint8_t)slot;
    rp_put_u32(p + 2, g_last_mem_used);
    rp_put_u32(p + 6, g_last_mem_peak);
    if (mlen > 0)
        memcpy(p + 10, msg, mlen);
    core0_post_frame(RP_PKT_STATUS, 0, p, (uint16_t)(10u + mlen));
}

static void send_error(uint8_t kind, const char *msg, size_t mlen) {
    if (g_standalone_mode) {
        fprintf(stderr, "%.*s\n", (int)mlen, msg);
        return;
    }
    uint8_t p[RP_PROTO_MAX_PAYLOAD];
    if (mlen > sizeof(p) - 1)
        mlen = sizeof(p) - 1;
    p[0] = kind;
    if (mlen > 0 && msg != NULL)
        memcpy(p + 1, msg, mlen);
    core0_post_frame(RP_PKT_ERROR, 0, p, (uint16_t)(1u + mlen));
}

#include "rp_module_service.inc"

/* All VM outcomes, including setup failures, publish exactly one terminal STATUS. */
static int run_slot(const rp_SlotInfo *slot) {
    uint32_t key = vm_enter();
    g_rp_stop_flag = platform_eof() || (g_run_has_epoch && g_stop_epoch != g_run_start_epoch);
    g_active_slot = (int8_t)slot->slot_index;
    g_board_state = RP_STATE_LOADING;
    g_last_mem_used = g_last_mem_peak = 0;
    memset(g_diag, 0, sizeof g_diag);
    vm_leave(key);

    uint32_t start = platform_ms();
    platform_start();
    rp_host_reset();
    rp_pool_init(&g_vm_pool, g_vm_arena, sizeof g_vm_arena);
    sf_State *S = sf_newstate(rp_alloc_cb, &g_vm_pool);
    uint8_t kind = 0;
    int ran = 0, registration = SF_OK;
    char error[192] = {0}, warning[160] = {0};
    if (!S) {
        kind = RP_ERR_LOAD_OOM;
        strcpy(error, "failed to allocate VM state");
    } else if ((registration = rp_host_register(S)) != SF_OK) {
        kind = (registration == SF_EMEM || sf_isoom(S)) ? RP_ERR_LOAD_OOM : RP_ERR_RUNTIME;
        strcpy(error, "failed to register chaino host");
    } else {
        sf_setwrite(S, vm_write_cb, NULL);
        vm_set_active(S);
        g_board_state = RP_STATE_RUNNING;
        sample_usage(S);
        send_status(RP_STATE_RUNNING, g_active_slot, "running");
        ran = !g_rp_stop_flag;
        int rc = ran ? sf_runbytecode(S, slot->xip_body, slot->hdr.sfc_size) : SF_ERROR;
        if (rc != SF_OK) {
            if (!ran || sf_stopped(S)) {
                kind = RP_ERR_STOPPED;
                strcpy(error, "program stopped by host");
            } else {
                kind = sf_isoom(S) ? RP_ERR_LOAD_OOM : RP_ERR_RUNTIME;
                size_t n;
                const char *msg = sf_errormsg(S, &n);
                memcpy(error, msg, n < sizeof error ? n : sizeof error - 1);
            }
        }
    }

    vm_set_active(NULL);
    /* Publish cleanup start before RP_STATE_STOPPING so Core 1 (which reads
       state -> acquire -> g_cleanup_started_ms -> now) always sees now >= started.
       Worst-case cleanup budget is ~1.2s (150ms user + 150ms device hooks + 300ms
       remote SESSION_END + up to 3x200ms error posts) against the 1.5s RP_STOP_WDT_MS
       watchdog ceiling; do not add blocking work inside STOPPING. */
    g_cleanup_started_ms = platform_ms();
    __atomic_thread_fence(__ATOMIC_RELEASE);
    g_board_state = RP_STATE_STOPPING;
    sample_usage(S);
    unsigned issues = 0;
    if (S && ran && kind != RP_ERR_LOAD_OOM)
        issues = rp_host_run_exit_hooks(S, warning, sizeof warning);
    if (S) {
        g_last_mem_peak = (uint32_t)g_vm_pool.peak;
        sf_close(S);
    }
    char remote[128];
    int failures = rp_host_reset_ex(remote, sizeof remote);
    platform_finish(kind, platform_ms() - start);
    if (issues) send_error(RP_ERR_LOCAL_CLEANUP, warning, strlen(warning));
    if (failures) send_error(RP_ERR_CLEANUP, remote, strlen(remote));
    if (kind) send_error(kind, error, strlen(error));
    uint8_t state = kind == RP_ERR_LOAD_OOM ? RP_STATE_OOM :
                    kind == RP_ERR_RUNTIME ? RP_STATE_ERROR : RP_STATE_IDLE;
    const char *msg = !kind ? "finished" : kind == RP_ERR_STOPPED ? "stopped" : "error";
    key = vm_enter();
    rp_put_u32(g_diag + 4, g_last_mem_peak);
    g_diag[39] = kind;
    g_diag[70] = (uint8_t)issues;
    g_diag[71] = (uint8_t)failures;
    g_board_state = state;
    g_run_pending = g_run_has_epoch = 0;
    if (!platform_eof()) g_rp_stop_flag = 0;
    vm_leave(key);
    send_status(state, g_active_slot, msg);
    return kind ? 1 : (issues || failures ? 3 : 0);
}
