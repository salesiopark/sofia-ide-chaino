/* An image is one 256-byte header, aligned SFC, then compact JSON.
   Only immutable, CRC-checked XIP ranges are ever published to Core 1. */
static const uint8_t *module_sfc;
static size_t module_size, module_api_size;
static uint32_t module_hash;
static int g_module_ref, g_module_binding;

void rp_module_probe(uint32_t host_hash) {
    const uint8_t *p = rp_hal_flash_xip_ptr(RP_MODULE_OFFSET);
    if (!p || memcmp(p, "CHMOD001", 8) != 0) return;
    uint32_t sz = rp_get_u32(p+8), api = rp_get_u32(p+24);
    if (rp_crc32(p, 48) != rp_get_u32(p+48) ||
        sz < 20 || sz > 80u * 1024u || api == 0 || api > RP_PROTO_MAX_PAYLOAD ||
        256u + sz + api > RP_CFG_A_OFFSET - RP_MODULE_OFFSET ||
        strncmp((const char *)p+32, CH_BOARD_NAME, 16) ||
        rp_get_u32(p+20) != host_hash || rp_get_u32(p+256+8) != host_hash ||
        memcmp(p+256, "\033Sfc", 4) || rp_get_u16(p+260) != RP_SFC_FORMAT_VER ||
        rp_crc32(p+256, sz) != rp_get_u32(p+12) ||
        rp_crc32(p+256+sz, api) != rp_get_u32(p+28)) return;
    module_sfc = p+256;
    module_size = sz;
    module_api_size = api;
    module_hash = rp_get_u32(p+16);
}

const uint8_t *rp_module_data(size_t *len) {
    *len = module_size;
    return module_sfc;
}
const uint8_t *rp_module_api(size_t *len) {
    *len = module_api_size;
    return module_sfc ? module_sfc + module_size : (const uint8_t *)"";
}
uint32_t rp_module_id(void) { return module_hash; }
void rp_module_binding(int enable) { g_module_binding = enable; }

static void rp_bind_module(sf_Call *c) {
    if (!g_module_binding || g_module_ref) sf_error(c, "module is not being loaded");
    int ref = sf_ref(sf_state(c), sf_arg(c, 0));
    if (ref == 0) sf_error(c, "out of memory");
    g_module_ref = ref;
    g_module_binding = 0;
}

/* Leaves a JSON string or an error on the host stack. */
int rp_module_invoke(sf_State *S, uint8_t op, const char *data, size_t len) {
    if (!g_module_ref || sf_push(S, sf_getref(S, g_module_ref)) != SF_OK ||
        sf_pushnum(S, op) != SF_OK || sf_pushlstr(S, data, len) != SF_OK)
        return SF_EBAD;
    return sf_pcall(S, 2);
}

static void rp_module_call(sf_Call *c) {
    if (rp_is_slave()) sf_error(c, "module client requires Master mode");
    int addr = check_i2c_addr(c, 0, sf_int(c, 0), 1);
    int64_t id = sf_int(c, 1), op = sf_int(c, 2);
    size_t len = sf_strlen(c, 3);
    const char *data = sf_str(c, 3);
    if (id < 0 || id > UINT32_MAX || op < 0 || op > 255)
        sf_error(c, "invalid module call");
    if (addr == 0) {
        if (!module_sfc || module_hash != (uint32_t)id)
            sf_error(c, "local module unavailable or API mismatch");
        if (!g_module_ref) {
            if (g_module_binding) sf_error(c, "recursive module initialization");
            g_module_binding = 1;
            int erc = sf_runembedded(c, module_sfc, module_size);
            g_module_binding = 0;
            if (erc != SF_OK) sf_errorpass(c);
            if (!g_module_ref) sf_error(c, "embedded module did not bind dispatcher");
        }
        sf_State *S = sf_state(c);
        int base = sf_gettop(S);
        int rc = rp_module_invoke(S, (uint8_t)op, data, len);
        if (rc == SF_ERROR) {
            sf_settop(S, base);
            sf_errorpass(c);
        }
        if (rc != SF_OK) {
            sf_settop(S, base);
            sf_error(c, "module dispatch failed");
        }
        sf_ret(c, sf_at(S, -1));
        sf_settop(S, base);
        return;
    }
    if (remote_find_idx((uint8_t)addr) < 0) sf_error(c, "remote session is not open");
    if (len > CH_PAYLOAD_MAX-5) sf_error(c, "module request exceeds 43 bytes");
    uint8_t req[CH_PAYLOAD_MAX];
    rp_put_u32(req, (uint32_t)id);
    req[4] = (uint8_t)op;
    memcpy(req+5, data, len);
    ch_Frame resp;
    rpc_or_error(c, (uint8_t)addr, CH_OP_MODULE_CALL, req, (uint8_t)(len+5), &resp, 450u);
    sf_retlstr(c, (const char *)resp.payload, resp.len);
}
