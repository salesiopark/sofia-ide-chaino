/* Shared inter-core state, INFO snapshots and command admission. */
/* Dedicated 176 KB VM arena in SRAM */
static uint8_t g_vm_arena[RP_VM_POOL_BYTES] __attribute__((aligned(8)));
static rp_Pool g_vm_pool;

/* Pre-cached read-only hostlist & hash */
static char g_hostlist_cache[RP_HOSTLIST_CAP];
static size_t g_hostlist_len = 0;
static uint32_t g_host_api_hash = 0;
static char g_board_id[17];

static volatile uint32_t g_stop_requested_ms = 0;
static volatile uint32_t g_stop_epoch = 0;
static volatile uint32_t g_run_start_epoch = 0;
static volatile uint8_t g_run_has_epoch = 0;
static volatile uint8_t g_run_pending = 0;
static volatile uint8_t g_board_state = RP_STATE_IDLE;
static volatile int8_t g_active_slot = -1;
static volatile uint32_t g_last_mem_used = 0;
static volatile uint32_t g_last_mem_peak = 0;
static sf_State *volatile g_active_vm = NULL;
static void vm_set_active(sf_State *S) {
    uint32_t irq = vm_enter();
    g_active_vm = S;
    if (S != NULL && (g_rp_stop_flag || (g_run_has_epoch && g_stop_epoch != g_run_start_epoch))) {
        g_rp_stop_flag = 1;
        sf_request_stop(S);
    }
    vm_leave(irq);
}

static void vm_trigger_stop_locked(int force_flag) {
    uint32_t irq = vm_enter();
    g_stop_epoch++;
    if (force_flag || g_board_state == RP_STATE_RUNNING || g_run_pending) {
        if (!g_rp_stop_flag) g_stop_requested_ms = platform_ms();
        g_rp_stop_flag = 1;
        if (g_active_vm != NULL)
            sf_request_stop(g_active_vm);
    }
    vm_leave(irq);
}

static void vm_clear_stop_idle_locked(void) {
    uint32_t irq = vm_enter();
    if (!platform_eof() && (!g_run_pending || (g_run_has_epoch && g_stop_epoch == g_run_start_epoch))) {
        g_rp_stop_flag = 0;
    }
    vm_leave(irq);
}

static rp_TxRing g_stdout_ring;
static rp_CmdQueue g_cmd_queue;
static rp_UploadCtx g_upload;

static volatile uint32_t g_cleanup_started_ms;
static volatile uint32_t g_usb_tx_errors;
static volatile uint32_t g_post_errors;
/* INFO extension 0x08: eight LE32 counters, two LE16 stack watermarks,
   PWM/PIO masks, PIO words, reason, 30 pin owners, local/remote warning counts. */
static uint8_t g_diag[72];
static uint32_t g_diag_at;

/* Only Core 0 traverses live VM / driver structures. Core 1 copies a published sample. */
static void sample_usage(sf_State *S) {
    uint8_t d[sizeof g_diag] = {0};
    if (S) {
        g_last_mem_used = (uint32_t)sf_memused(S);
        g_last_mem_peak = (uint32_t)g_vm_pool.peak;
        rp_put_u32(d, g_last_mem_used);
        rp_put_u32(d + 4, g_last_mem_peak);
        rp_put_u32(d + 8, (uint32_t)rp_pool_largest_free(&g_vm_pool));
    }
    rp_put_u32(d + 12, rp_hal_pin_event_drops());
    for (unsigned i = 0; i < 2; ++i) {
        rp_UartErrors e = {0};
        rp_hal_uart_get_errors(i, &e, 0);
        rp_put_u32(d + 16 + 4*i, e.overflow + e.overrun);
    }
    rp_put_u16(d + 32, platform_stack_used(0));
    chaino_dev_usage(d + 40, d + 36, d + 37, d + 38);
    uint32_t key = vm_enter();
    memcpy(g_diag, d, sizeof d);
    vm_leave(key);
}

void rp_runtime_sample(sf_State *S) {
    uint32_t now = platform_ms();
    if (now - g_diag_at < 250u) return;
    g_diag_at = now;
    sample_usage(S);
}
static size_t append_tlv_str(uint8_t *buf, size_t pos, size_t cap, uint8_t tag, const char *s) {
    size_t n = strlen(s);
    if (pos + 2u + n > cap) return pos;
    buf[pos++] = tag;
    buf[pos++] = (uint8_t)n;
    memcpy(buf + pos, s, n);
    return pos + n;
}

static size_t append_tlv_u8(uint8_t *buf, size_t pos, size_t cap, uint8_t tag, uint8_t v) {
    if (pos + 3u > cap) return pos;
    buf[pos++] = tag;
    buf[pos++] = 1u;
    buf[pos++] = v;
    return pos;
}

static void core1_send_info(uint8_t seq, uint8_t hello_flags) {
    uint8_t p[208];
    size_t vlen = strlen(RP_FW_VERSION);
    rp_put_u16(p + 0, RP_SFC_FORMAT_VER);
    p[2] = g_board_state;
    p[3] = (uint8_t)g_active_slot;
    rp_put_u32(p + 4, RP_VM_POOL_BYTES);
    rp_put_u32(p + 8, RP_MAX_LOADABLE_SFC);
    rp_put_u32(p + 12, RP_SLOT_MAX_SFC);
    rp_put_u32(p + 16, g_host_api_hash);
    rp_put_u32(p + 20, platform_fault(1));
    rp_put_u32(p + 24, platform_fault(2));
    memcpy(p + 28, g_board_id, 16);
    memcpy(p + 44, RP_FW_VERSION, vlen);
    size_t pos = 44u + vlen;

    if ((hello_flags & RP_HELLO_FLAG_INFO_EXT) != 0u && pos < sizeof(p)) {
        p[pos++] = 0x00u; /* NUL separator before TLV extensions */
        pos = append_tlv_str(p, pos, sizeof(p), 0x01u, "chaino");
        pos = append_tlv_str(p, pos, sizeof(p), 0x02u, "rp2040");
        pos = append_tlv_str(p, pos, sizeof(p), 0x03u, CH_BOARD_NAME);
        pos = append_tlv_u8(p, pos, sizeof(p),  0x04u, 2u);
        pos = append_tlv_u8(p, pos, sizeof(p),  0x05u, g_board_role);
        pos = append_tlv_u8(p, pos, sizeof(p),  0x06u, g_chain_addr);          /* active I2C addr */
        pos = append_tlv_u8(p, pos, sizeof(p),  0x07u, rp_cfg_get_saved_addr()); /* saved Flash addr */
        if (pos + 2u + sizeof g_diag > sizeof p) {
            core1_send_frame(RP_PKT_INFO, seq, p, (uint16_t)pos);
            return;
        }
        p[pos++] = 0x08u;
        p[pos++] = sizeof g_diag;
        uint32_t key = vm_enter();
        memcpy(p + pos, g_diag, sizeof g_diag);
        vm_leave(key);
        rp_put_u32(p + pos + 24, __atomic_load_n(&g_stdout_ring.dropped, __ATOMIC_RELAXED));
        rp_put_u32(p + pos + 28, g_usb_tx_errors + __atomic_load_n(&g_post_errors, __ATOMIC_RELAXED));
        rp_put_u16(p + pos + 34, platform_stack_used(1));
        pos += sizeof g_diag;
    }
    core1_send_frame(RP_PKT_INFO, seq, p, (uint16_t)pos);
}

/* STOP always signals immediately, even if no command slot remains. */
static void receive_command(const rp_Frame *f) {
    int run = f->type == RP_PKT_RUN && g_board_role != CH_ROLE_SLAVE;
    if (f->type == RP_PKT_HELLO) {
        core1_send_info(f->seq, f->len ? f->payload[0] : 0);
        return;
    }
    if (f->type == RP_PKT_GET_HOSTLIST) {
        core1_send_hostlist(f->seq);
        return;
    }
    if (f->type == RP_PKT_MODULE_API && f->len == 0) {
        size_t n;
        const uint8_t *api = rp_module_api(&n);
        core1_send_frame(RP_PKT_MODULE_API, f->seq, api, (uint16_t)n);
        return;
    }
    if (f->type == RP_PKT_STOP) vm_trigger_stop_locked(1);
    else if (f->type == RP_PKT_UPLOAD_BEGIN || f->type == RP_PKT_BOOTSEL)
        vm_trigger_stop_locked(0);

    uint32_t key = vm_enter();
    if ((g_run_pending || g_board_state == RP_STATE_RUNNING ||
         g_board_state == RP_STATE_STOPPING || g_board_state == RP_STATE_LOADING) &&
        (f->type == RP_PKT_CHAIN_SCAN || f->type == RP_PKT_CHAIN_SET_ADDR ||
         f->type == RP_PKT_MODULE_API || f->type == RP_PKT_ERASE_SLOT || f->type == RP_PKT_RUN)) {
        vm_leave(key);
        uint8_t busy[] = "  board is busy running a program; stop it first";
        busy[0] = f->type;
        busy[1] = 0xFBu;
        core1_send_frame(RP_PKT_NACK, f->seq, busy, sizeof busy - 1u);
        return;
    }
    if (run) {
        g_run_start_epoch = g_stop_epoch;
        g_run_has_epoch = g_run_pending = 1;
    }
    int ok = rp_cmdq_push(&g_cmd_queue, f);
    if (!ok && run) g_run_pending = g_run_has_epoch = 0;
    vm_leave(key);
    if (!ok) {
        uint8_t nack[2] = { f->type, 0xFEu };
        core1_send_frame(RP_PKT_NACK, f->seq, nack, 2);
    }
}
