/* Shared Core 0 command dispatch. Only platform_bootsel and transport are platform-specific. */
static void handle_command(const rp_Frame *cmd) {
    if (g_board_role == CH_ROLE_SLAVE) {
        if (cmd->type == RP_PKT_UPLOAD_BEGIN || cmd->type == RP_PKT_UPLOAD_CHUNK ||
            cmd->type == RP_PKT_UPLOAD_COMMIT || cmd->type == RP_PKT_RUN ||
            cmd->type == RP_PKT_ERASE_SLOT || cmd->type == RP_PKT_CHAIN_SCAN) {
            send_nack(cmd->type, cmd->seq, 0x10u,
                      "board is in SLAVE mode; switch M/S to M and reset");
            return;
        }
    }

    switch (cmd->type) {
    case RP_PKT_STOP:
        vm_clear_stop_idle_locked();
        if (g_board_role == CH_ROLE_SLAVE) {
            chaino_slave_reset_session();
            chaino_oled_flush(rp_hal_micros());
        } else if (g_board_state != RP_STATE_SAFE) {
            /* Policy: SAFE mode is cleared only by an explicit valid RUN (or reboot),
               never by STOP, so board state and Amber status LED stay consistent. */
            g_board_state = RP_STATE_IDLE;
        }
        send_ack(RP_PKT_STOP, cmd->seq, 0);
        break;

    case RP_PKT_UPLOAD_BEGIN: {
        uint32_t sfc_size, sfc_crc;
        uint16_t sfc_ver, flags;
        int rc;
        vm_clear_stop_idle_locked();
        if (cmd->len < 12) {
            send_nack(RP_PKT_UPLOAD_BEGIN, cmd->seq, 1, "bad payload length");
            break;
        }
        sfc_size = rp_get_u32(cmd->payload + 0);
        sfc_crc  = rp_get_u32(cmd->payload + 4);
        sfc_ver  = rp_get_u16(cmd->payload + 8);
        flags    = rp_get_u16(cmd->payload + 10);
        if (sfc_size > RP_MAX_LOADABLE_SFC) {
            send_nack(RP_PKT_UPLOAD_BEGIN, cmd->seq, 2, "sfc exceeds max_loadable_sfc_bytes");
            break;
        }
        rc = rp_upload_begin(&g_upload, sfc_size, sfc_crc, sfc_ver, flags, g_host_api_hash);
        if (rc != 0)
            send_nack(RP_PKT_UPLOAD_BEGIN, cmd->seq, (uint8_t)(-rc), "upload begin rejected");
        else
            send_ack(RP_PKT_UPLOAD_BEGIN, cmd->seq, (uint8_t)g_upload.target_slot);
        break;
    }

    case RP_PKT_UPLOAD_CHUNK: {
        uint32_t off;
        int rc;
        if (cmd->len < 4) {
            vm_clear_stop_idle_locked();
            send_nack(RP_PKT_UPLOAD_CHUNK, cmd->seq, 1, "short chunk");
            break;
        }
        off = rp_get_u32(cmd->payload + 0);
        rc = rp_upload_chunk(&g_upload, off, cmd->payload + 4, (size_t)(cmd->len - 4u));
        if (rc != 0) {
            vm_clear_stop_idle_locked();
            send_nack(RP_PKT_UPLOAD_CHUNK, cmd->seq, (uint8_t)(-rc), "chunk write failed");
        } else {
            send_ack(RP_PKT_UPLOAD_CHUNK, cmd->seq, 0);
        }
        break;
    }

    case RP_PKT_UPLOAD_COMMIT: {
        rp_SlotInfo info;
        int rc = rp_upload_commit(&g_upload, &info);
        vm_clear_stop_idle_locked();
        if (rc != 0) {
            send_nack(RP_PKT_UPLOAD_COMMIT, cmd->seq, (uint8_t)(-rc), "commit/CRC verify failed");
        } else {
            g_active_slot = (int8_t)info.slot_index;
            send_ack(RP_PKT_UPLOAD_COMMIT, cmd->seq, (uint8_t)info.slot_index);
        }
        break;
    }

    case RP_PKT_RUN: {
        rp_SlotInfo slot;
        int8_t req = (cmd->len >= 1) ? (int8_t)cmd->payload[0] : -1;
        int ok = (req == 0 || req == 1)
                 ? rp_flash_validate_slot(req, g_host_api_hash, &slot)
                 : rp_flash_find_best_slot(g_host_api_hash, &slot);
        if (!ok) {
            uint32_t key = vm_enter();
            g_run_pending = 0;
            g_run_has_epoch = 0;
            vm_leave(key);
            send_nack(RP_PKT_RUN, cmd->seq, 1, "no valid bytecode slot");
            break;
        }
        g_board_state = RP_STATE_LOADING;
        send_ack(RP_PKT_RUN, cmd->seq, (uint8_t)slot.slot_index);
        run_slot(&slot);
        break;
    }

    case RP_PKT_ERASE_SLOT: {
        int8_t req = (cmd->len >= 1) ? (int8_t)cmd->payload[0] : -1;
        int rc = 0;
        if (req == -1) {
            rc |= rp_flash_erase_slot(0);
            rc |= rp_flash_erase_slot(1);
        } else {
            rc = rp_flash_erase_slot(req);
        }
        if (rc != 0)
            send_nack(RP_PKT_ERASE_SLOT, cmd->seq, 1, "erase failed");
        else
            send_ack(RP_PKT_ERASE_SLOT, cmd->seq, 0);
        break;
    }

    case RP_PKT_MODULE_API: {
        /* Read-only discovery: never start or replace a device session. */
        if (g_board_role == CH_ROLE_SLAVE || cmd->len != 1 ||
            cmd->payload[0] < CH_I2C_ADDR_MIN || cmd->payload[0] > CH_I2C_ADDR_MAX) {
            send_nack(cmd->type, cmd->seq, 1, "invalid module target");
            break;
        }
        uint8_t data[RP_PROTO_MAX_PAYLOAD], off[2];
        unsigned total = 0, pos = 0;
        char err[96] = {0};
        do {
            ch_Frame resp;
            rp_put_u16(off, (uint16_t)pos);
            if (chaino_master_rpc(cmd->payload[0], CH_OP_MODULE_API, 0, off, 2,
                                  &resp, 100u, err, sizeof err) || resp.len <= 2) break;
            unsigned n = rp_get_u16(resp.payload);
            if ((pos && n != total) || n > sizeof data || pos + resp.len-2 > n) break;
            total = n;
            memcpy(data+pos, resp.payload+2, resp.len-2);
            pos += resp.len-2;
        } while (pos < total);
        if (total && pos == total) core0_post_frame(cmd->type, cmd->seq, data, (uint16_t)total);
        else send_nack(cmd->type, cmd->seq, 2, err[0] ? err : "module API unavailable");
        break;
    }
    case RP_PKT_CHAIN_SCAN: {
        ch_ScanNode nodes[CH_SCAN_MAX_NODES];
        int total = 0;
        int n = chaino_master_scan(nodes, (int)CH_SCAN_MAX_NODES, &total);
        uint8_t p[RP_PROTO_MAX_PAYLOAD];
        size_t pos = 1;
        uint8_t emitted = 0;
        for (int i = 0; i < n; i++) {
            size_t wlen = strlen(nodes[i].who);
            if (wlen > 31u) wlen = 31u;
            if (pos + 2u + wlen + 1u > sizeof(p)) break;
            p[pos++] = nodes[i].addr;
            p[pos++] = (uint8_t)wlen;
            memcpy(p + pos, nodes[i].who, wlen);
            pos += wlen;
            emitted++;
        }
        p[0] = emitted;
        p[pos++] = (uint8_t)(total > 255 ? 255 : total);
        core0_post_frame(RP_PKT_CHAIN_RESULT, cmd->seq, p, (uint16_t)pos);
        break;
    }

    case RP_PKT_CHAIN_SET_ADDR: {
        if (cmd->len < 2) {
            send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 1, "bad payload length");
            break;
        }
        uint8_t target = cmd->payload[0];
        uint8_t new_addr = cmd->payload[1];
        if (new_addr < CH_I2C_ADDR_MIN || new_addr > CH_I2C_ADDR_MAX) {
            send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 2, "address out of range (0x08..0x77)");
            break;
        }
        if (target == 0u) {
            if (rp_cfg_save_addr(new_addr) != 0) {
                send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 3, "flash config save failed");
            } else {
                /* BUG-08: active g_chain_addr remains unchanged until reboot; TLV 0x07 reports saved addr */
                send_ack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, new_addr);
            }
        } else {
            if (target < CH_I2C_ADDR_MIN || target > CH_I2C_ADDR_MAX) {
                send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 2,
                          "target address out of range (0 or 0x08..0x77)");
                break;
            }
            if (g_board_role == CH_ROLE_SLAVE) {
                send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 0x10u,
                          "slave can only set its own address (target=0)");
                break;
            }
            uint8_t pl[1] = { new_addr };
            ch_Frame resp;
            char err[128];
            if (chaino_master_rpc(target, CH_OP_SET_ADDR, 0u, pl, 1, &resp, 500u,
                                  err, sizeof(err)) != 0) {
                send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 4, err);
            } else {
                send_ack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, new_addr);
            }
        }
        break;
    }

    case RP_PKT_BOOTSEL:
        platform_bootsel(cmd->seq);
        break;
    default:
        send_nack(cmd->type, cmd->seq, 0xFFu, "unknown command");
        break;
    }
}
