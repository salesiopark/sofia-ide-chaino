//! COBS (Consistent Overhead Byte Stuffing) & CRC32 frame codec matching firmware/rp_proto.h.

pub fn cobs_encode(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(data.len() + data.len() / 254 + 2);
    let mut code_idx = 0usize;
    out.push(0);
    let mut code: u8 = 1;

    for &b in data {
        if b == 0 {
            out[code_idx] = code;
            code = 1;
            code_idx = out.len();
            out.push(0);
        } else {
            out.push(b);
            code += 1;
            if code == 0xFF {
                out[code_idx] = code;
                code = 1;
                code_idx = out.len();
                out.push(0);
            }
        }
    }
    out[code_idx] = code;
    out
}

pub fn cobs_decode(data: &[u8]) -> Result<Vec<u8>, String> {
    if data.is_empty() {
        return Err("empty COBS frame".into());
    }
    let mut out = Vec::with_capacity(data.len());
    let mut i = 0usize;
    let n = data.len();

    while i < n {
        let code = data[i];
        i += 1;
        if code == 0 || i + (code as usize - 1) > n {
            return Err("malformed COBS frame".into());
        }
        let span = code as usize - 1;
        out.extend_from_slice(&data[i..i + span]);
        i += span;
        if code < 0xFF && i < n {
            out.push(0);
        }
    }
    Ok(out)
}

pub fn encode_frame(pkt_type: u8, seq: u8, payload: &[u8]) -> Vec<u8> {
    let plen = payload.len() as u16;
    let mut raw = Vec::with_capacity(8 + payload.len());
    raw.push(pkt_type);
    raw.push(seq);
    raw.extend_from_slice(&plen.to_le_bytes());
    raw.extend_from_slice(payload);
    let crc = crc32fast::hash(&raw);
    raw.extend_from_slice(&crc.to_le_bytes());

    let mut framed = cobs_encode(&raw);
    framed.push(0x00);
    framed
}

pub fn decode_frame(cobs_bytes: &[u8]) -> Result<(u8, u8, Vec<u8>), String> {
    let raw = cobs_decode(cobs_bytes)?;
    if raw.len() < 8 {
        return Err("short frame".into());
    }
    let pkt_type = raw[0];
    let seq = raw[1];
    let plen = u16::from_le_bytes([raw[2], raw[3]]) as usize;
    if plen + 8 != raw.len() {
        return Err("frame length mismatch".into());
    }
    let got_crc = u32::from_le_bytes([
        raw[4 + plen],
        raw[5 + plen],
        raw[6 + plen],
        raw[7 + plen],
    ]);
    let calc_crc = crc32fast::hash(&raw[..4 + plen]);
    if got_crc != calc_crc {
        return Err(format!(
            "frame CRC mismatch (got 0x{:08X}, calc 0x{:08X})",
            got_crc, calc_crc
        ));
    }
    Ok((pkt_type, seq, raw[4..4 + plen].to_vec()))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cobs_roundtrip_edge_cases() {
        let cases: Vec<Vec<u8>> = vec![
            vec![],
            vec![0],
            vec![0, 0, 0],
            vec![1, 2, 3],
            vec![0, 1, 0, 2, 0],
            (1u8..=254).collect(),
            vec![0xAA; 300],
            vec![0x00; 260],
        ];
        for src in cases {
            let enc = cobs_encode(&src);
            assert!(!enc.contains(&0), "COBS output must never contain 0x00");
            let dec = cobs_decode(&enc).unwrap();
            assert_eq!(dec, src);
        }
    }

    #[test]
    fn frame_roundtrip_and_crc_check() {
        let payload = b"hello\x00chaino\x00world";
        let framed = encode_frame(0x01, 42, payload);
        assert_eq!(*framed.last().unwrap(), 0x00);
        let body = &framed[..framed.len() - 1];
        let (pt, seq, pl) = decode_frame(body).unwrap();
        assert_eq!(pt, 0x01);
        assert_eq!(seq, 42);
        assert_eq!(pl, payload);

        // Corrupt a byte -> must fail CRC or length
        let mut corrupted = body.to_vec();
        corrupted[2] ^= 0x01;
        assert!(decode_frame(&corrupted).is_err());
    }
}
