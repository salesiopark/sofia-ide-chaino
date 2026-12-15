# Chaino I²C 마스터–슬레이브 통신 프로토콜 규격 (v1 / v2)

> **적용 범위** · Chaino RP2040 펌웨어 v0.6.0 (`CH_PROTO_VER = 1`, 협상 확장 `CH_PROTO_VER_2 = 2`) 기준 마스터와 슬레이브 보드 간의 I²C1 바이너리 RPC 프로토콜 전체 규격이다. PC 시뮬레이터의 가상 I²C 버스도 동일한 v1/v2 프레임, 상태 기계 및 통계 계측을 사용한다.

| 읽는 목적 | 찾아볼 절 |
|---|---|
| 하드웨어 배선·주소·풀업 규칙 확인 | [1. 물리 계층 및 버스 구성](#1-물리-계층-및-버스-구성) |
| 패킷 바이트 레이아웃·CRC·상태 코드 확인 | [2. 64바이트 고정 프레임 구조](#2-64바이트-고정-프레임-구조) |
| 요청/응답 시퀀스·슬레이브 IRQ 메일박스 이해 | [3. 트랜잭션 흐름과 슬레이브 IRQ 메일박스](#3-트랜잭션-흐름과-슬레이브-irq-메일박스) |
| 세션·임대(Lease)·하트비트·중복 방지 이해 | [4. 세션, 임대(Lease) 및 중복 실행 방지](#4-세션-임대lease-및-중복-실행-방지) |
| 타임아웃·재시도·9-클럭 버스 복구 정책 확인 | [5. 오류 처리, 재시도 및 버스 복구](#5-오류-처리-재시도-및-버스-복구) |
| 모든 명령어(OpCode `0x01`~`0x71`) 바이트 명세 | [6. OpCode 상세 레퍼런스](#6-opcode-상세-레퍼런스) |
| 실제 메서드 호출(`oled.Rect(10, 20)`) 바이트 단위 추적 | [7. 실전 통신 예제: `oled.Rect(10, 20)` 호출 절차](#7-실전-통신-예제-oledrect10-20-호출-절차) |
| v1 → v2 개선·최적화 내역 및 정량 성능 비교 | [8. v1 → v2 프로토콜 개선·최적화 내역](#8-v1--v2-프로토콜-개선최적화-내역) |

---

## 1. 물리 계층 및 버스 구성

Chaino 보드 간 체인 통신은 RP2040의 **`i2c1` 컨트롤러**를 전용으로 사용한다. 사용자 스크립트가 여는 `I2c(sda, scl)` 클래스는 `i2c0`에 매핑되므로 체인 버스와 하드웨어 수준에서 완전히 분리된다.

| 항목 | 규격 | 비고 |
|---|---|---|
| 컨트롤러 | RP2040 `i2c1` | 사용자 `I2c` (`i2c0`)와 분리 |
| 핀 배치 | `GP2` = SDA, `GP3` = SCL | 모든 프로필(`hana`, `oled`, `pico`)에서 체인 전용 예약 |
| 기본 클럭 | `400,000 Hz` (`400 kHz`, Fast-mode) | `100 kHz` 폴백 시 기본 타임아웃 자동 확장 (`20 ms` → `60 ms`) |
| 풀업 저항 | **Master**: 내부 풀업 ON (+ 보드 4.7 kΩ 외부 풀업)<br>**Slave**: 내부 풀업 OFF | 슬레이브 다수 연결 시 합성 풀업 저항 과다 감소 방지 |
| 7비트 I²C 주소 | `0x08` ~ `0x77` (112개) | 예약 주소(`0x00..0x07`, `0x78..0x7F`) 거부. 기본값 `0x40` |
| 주소 영구 저장 | Flash Config A/B (`0x17E000`, `0x17F000`) | `CH_OP_SET_ADDR` 또는 USB `RP_PKT_CHAIN_SET_ADDR`로 갱신, 재부팅 후 반영 |
| 역할 선택 (M/S) | `GP8` 스위치 (`LOW` = Master, `HIGH` = Slave) | 부팅 시 1회 판정(`hana`, `oled`). 일반 `pico`는 항상 Master |
| 동시 추적 노드 | 마스터당 활성 세션 최대 **16대** | `CH_MAX_REMOTE_NODES = 16` |
| 체인 스캔 상한 | 스크립트 `scan()`: 최대 **112대** (`0x08..0x77`)<br>USB 스캔(`RP_PKT_CHAIN_SCAN`): 최대 **32대** | USB 응답 페이로드 상한(`CH_SCAN_MAX_NODES = 32`) 초과 시 전체 발견 수 별도 통지 |

---

## 2. 프레임 구조 (v1 64B 고정 & v2 32B/64B 이중 고정)

요청(Master → Slave)과 응답(Slave → Master) 모두 동일한 14바이트 헤더 + 페이로드 + 2바이트 CRC-16 레이아웃을 사용한다. 모든 다중 바이트 정수 및 IEEE 754 부동소수점(`f32`, `f64`)은 **리틀엔디언(Little-Endian)**이다.

- **v1 (`proto_ver = 1`)**: 탐색(`WHO`, `PING`), 세션 시작(`SESSION_BEGIN`), 주소 변경(`SET_ADDR`), 구형 노드 호환에 사용하며 항상 **64바이트 고정**이다.
- **v2 (`proto_ver = 2`, `SESSION_BEGIN`의 `CH_FLAG_V2_DUAL = 0x02` 협상)**: 협상된 활성 세션에서는 OpCode에 따라 **32B SHORT**(`Pin`/`Adc`/`Pwm`/`Tone`/`HeartBeat`/`OLED_OBJ_NEW` 등, 페이로드 16 B → 왕복 전송량 **-49%**) 또는 **64B LONG**(`NEO_SHOW_PACK`, `OLED_OBJ_XFORM/STYLE/MOTION/DATA/GET`, `MODULE_CALL`, 페이로드 48 B) 프레임을 사용하며, **CRC-16에 목적지 I²C 주소(1 B)를 추가로 반영**해 주소 비트 오류로 인한 다른 노드의 오실행을 원천 차단한다.

### 2.1 와이어 레이아웃 (`CH_FRAME_SHORT = 32` / `CH_FRAME_SIZE = 64`)

| 바이트 오프셋 | 크기 | 필드 | 설명 |
|---|---:|---|---|
| `[0]` | 1 B | `magic` | 프로토콜 매직 바이트 `0xC1` (`CH_FRAME_MAGIC`) |
| `[1]` | 1 B | `proto_ver` | `1` (`CH_PROTO_VER`, 64 B) 또는 `2` (`CH_PROTO_VER_2`, 32 B/64 B + 주소 CRC) |
| `[2]` | 1 B | `op` | 명령어 코드 (`CH_OP_*`, `0x01`~`0x71`) |
| `[3]` | 1 B | `status` | 요청에서는 항상 `0`. 응답에서는 상태 코드 (`CH_ST_*`) |
| `[4..7]` | 4 B | `session_id` | `uint32_t` LE. **원격 노드별 독립** 세션 식별자 (`get_rand_32()` 기반, `0` = 비세션 시스템 명령) |
| `[8..11]` | 4 B | `seq` | `uint32_t` LE. 마스터가 요청마다 단조 증가(`1..0xFFFFFFFF`, 0 건너뜀) |
| `[12]` | 1 B | `payload_len` | 유효 페이로드 바이트 수 (`0`~`16` SHORT / `0`~`48` LONG) |
| `[13]` | 1 B | `flags` | 기능 협상 비트마스크 (`0x01` = `CH_FLAG_LEASE`, `0x02` = `CH_FLAG_V2_DUAL`) |
| `[14..N-3]` | 16 B / 48 B | `payload` | 명령별 페이로드. 미사용 영역은 항상 `0x00` 패딩 |
| `[N-2..N-1]` | 2 B | `crc16` | `uint16_t` LE. **CRC-16/CCITT-FALSE** (`v1`: `[0..61]`, `v2`: `[0..N-3]` + 목적지 I²C 주소 `1 B`) |

```text
 0      1          2    3        4..7         8..11     12   13      14..N-3 (16B/48B)   N-2..N-1
+------+----------+----+--------+------------+---------+----+-------+-------------------+--------+
| 0xC1 | ver=1|2  | op | status | session_id |   seq   |len | flags | payload (0-pad)   | crc16  |
+------+----------+----+--------+------------+---------+----+-------+-------------------+--------+
|<----------------------------- CRC-16 대상 (+ v2는 목적지 addr 1B) ------------------->|
```

### 2.2 CRC-16/CCITT-FALSE 규격 (4비트 니블 LUT)

- **다항식**: `0x1021` (MSB-first, 비반전) · **초기값**: `0xFFFF` · **최종 XOR**: `0x0000`
- **표준 검증 벡터**: `chaino_crc16("123456789", 9) == 0x29B1`
- **구현 최적화**: 32바이트 ROM 4비트 니블 LUT(`k_crc16_nibble[16]`)로 프레임당 반복 횟수를 75% 단축(496 → 124회).
- **v2 목적지 주소 보호**: `chaino_crc16_addr(buf, N-2, addr)`는 프레임 본문 뒤에 7비트 I²C 목적지 주소 1바이트를 추가 입력해 CRC를 산출한다(와이어 추가 바이트 0 B).
- **디코더 검증 순서**: 길이(`32` 또는 `64`) → `raw[0] == 0xC1` → `raw[1] ∈ {1, 2}` (불일치 시 `-3` → `CH_ST_UNSUPPORTED_VER`) → `payload_len <= max_payload` → `crc16` 일치(불일치 시 `-2`).

### 2.3 응답 상태 코드 (`status`, 바이트 `[3]`)

| 코드 | 이름 | 의미 및 마스터 처리 |
|---:|---|---|
| `0` | `CH_ST_OK` | 정상 완료. `payload[0..len-1]`에 결과 데이터 수록 |
| `1` | `CH_ST_ERR` | 슬레이브 실행/인자 오류. `payload[0..len-1]`에 UTF-8 오류 메시지(SHORT 최대 16 B / LONG 최대 48 B) |
| `2` | `CH_ST_BUSY` | 슬레이브 Core 0이 장기 작업(`SET_ADDR`, `MODULE_CALL`, `SESSION_*`) 처리 중. 적응형 µs 백오프 후 재읽기 |
| `3` | `CH_ST_BAD_FRAME` | 슬레이브가 수신한 요청의 길이/매직/CRC/주소 CRC 불량. 마스터가 동일 `seq`로 재전송 |
| `4` | `CH_ST_NO_REQ` | 부팅 직후 또는 임대 만료 직후 아직 처리된 요청 없음 |
| `5` | `CH_ST_SEQ_CONFLICT` | 동일 `(session_id, seq)`로 다른 내용의 요청 프레임이 재도착. 즉시 오류 반환 |
| `6` | `CH_ST_SESSION_EXPIRED` | 세션 불일치(슬레이브 재부팅·임대 만료·모듈 타임아웃/OOM 세션 초기화). 마스터 즉시 만료 처리 |
| `7` | `CH_ST_RECEIVED` | **ISR이 완전한 32B/64B 프레임을 수신 완료**(부팅 시 미리 인코딩한 상수 프레임). 마스터는 적응형 µs 백오프(`100→200→400→800→1000 µs`) 후 재읽기 |
| `8` | `CH_ST_UNSUPPORTED_VER` | 슬레이브가 지원하지 않는 `proto_ver`. 마스터는 재시도 없이 즉시 오류 반환 |

### 2.4 마스터 내부 RPC 반환 코드 (`chaino_master_rpc`)

| 코드 | 이름 | 의미 |
|---:|---|---|
| `0` | `CH_RPC_OK` | `CH_ST_OK` 수신 완료 |
| `-1` | `CH_RPC_ERR_COMM` | 주소 범위 오류, NACK(노드 부재), 부분 전송, 타임아웃(결과 불확실 구분), CRC/버스 오류, `BUS_STUCK` |
| `-2` | `CH_RPC_ERR_STOPPED` | 실행 중 호스트 STOP 요청으로 중단 (`ignore_stop == 0`일 때) |
| `-3` | `CH_RPC_ERR_SESSION_EXPIRED` | 슬레이브가 `CH_ST_SESSION_EXPIRED` 반환 |
| `-4` | `CH_RPC_ERR_REMOTE` | 슬레이브가 `CH_ST_ERR`(또는 미지의 상태 코드) 반환 |
| `-5` | `CH_RPC_ERR_SEQ_CONFLICT` | 슬레이브가 `CH_ST_SEQ_CONFLICT` 반환 |
| `-6` | `CH_RPC_ERR_UNSUPPORTED_VER` | 프로토콜 버전 불일치 (재시도 없이 즉시 실패) |
| `-7` | `CH_RPC_ERR_BUS_CONFLICT` | `ARB_LOST` 감지 (버스 충돌 / 이중 Master) |

---

## 3. 트랜잭션 흐름과 슬레이브 IRQ 메일박스

### 3.1 2단계 Write → Read 폴링 트랜잭션

Chaino는 I²C 클럭 스트레칭(Clock Stretching)으로 버스가 장시간 묶이는 위험을 없애기 위해 **Write 64B(요청 투하)**와 **Read 64B(응답 폴링)**를 별도 I²C 트랜잭션으로 분리한다.

```text
Master (Core 0)                           Slave (I2C1 IRQ)              Slave (Core 0 루프)
     │                                           │                              │
     │──── I2C Write 64B (req, seq=N) ──────────▶│ RX FIFO 적재                  │
     │                                           │ 64B 완성 → rx_ready 복사      │
     │                                           │ __dmb(); g_slv_rx_flag = 1    │
     │                                           │                              │
     │                                           │              poll_rx() ◀─────┤
     │                                           │                              │ 검증·캐시 확인
     │                                           │◀──── set_tx(BUSY, seq=N) ────┤
     │                                           │                              │
     │──── I2C Read 64B ────────────────────────▶│ tx_bufs[active] 스냅샷 송신   │ 장치/Flash/VM
     │◀─── [status=BUSY, seq=N] ─────────────────│                              │ 작업 실행 중...
     │  (1 ms 대기)                              │                              │
     │                                           │◀──── set_tx(OK, seq=N) ──────┤ 완료 & 캐시 저장
     │──── I2C Read 64B ────────────────────────▶│ 새 스냅샷 송신                │
     │◀─── [status=OK, seq=N, payload] ──────────│                              │
```

### 3.2 RP2040 슬레이브 Raw I2C1 IRQ 메일박스

Pico SDK의 기본 `pico_i2c_slave` 핸들러는 STOP/FINISH 이벤트 순서 이슈가 있고 일반 마스터 API는 `tx_abrt_source`를 숨기므로, Chaino는 `I2C1` 레지스터와 `I2C1_IRQ`를 직접 제어한다([rp_hal_pico.c](../sofia-host-chaino/hosts/chaino/firmware/rp_hal_pico.c#L630-L920)).

- **슬레이브 하드웨어 설정**: `IC_ACK_GENERAL_CALL = 0`(주소 `0x00` 브로드캐스트 비활성), `STOP_DET_IFADDRESSED = 1`(자기 주소가 호출된 트랜잭션에서만 `STOP_DET` 발생).
- **엄격한 4단계 IRQ 처리 순서**:
  1. **`TX_ABRT` 선처리**: `clr_tx_abrt`를 먼저 해제하고 TX 커서 초기화(RP2040 Datasheet §4.3.10.1.3).
  2. **`RX_FULL` 드레인**: `FIRST_DATA_BYTE`로 프레임 시작을 정렬하고 수신 길이 및 64B 초과(`overflow`)를 정확히 기록.
  3. **`STOP_DET` / `RESTART_DET` 확정 (RD_REQ보다 선행)**:
     - 정확히 `32 B` 또는 `64 B`인 경우에만 `g_slv_rx_ready`로 복사하고, **부팅 시 미리 인코딩한 상수 `CH_ST_RECEIVED` 프레임**(`v1_64`, `v2_32`, `v2_64` 중 일치 항목)을 TX 버퍼에 즉시 게시(CPU/CRC 비용 0). 길이가 맞지 않으면 `-1`로 표시해 Core 0이 `CH_ST_BAD_FRAME`을 반환하도록 한다.
     - 이어서 `g_slv_tx_in_prog = 0`, `g_slv_tx_pos = 0`을 리셋해 직전 `STOP_DET`과 새 `RD_REQ`가 겹쳐도 첫 바이트가 중복 송신되지 않도록 보장한다.
  4. **`RD_REQ` 일괄 TX FIFO 공급**: 첫 요청 시 활성 버퍼(`32 B` 또는 `64 B`)를 스냅샷에 복사하고, 16단계 DW_apb_i2c TX FIFO에 **최대 8바이트씩 일괄 적재**해 `RD_REQ` 인터럽트 횟수를 64회 → 4~8회로 대폭 축소한다.
- **`rp_hal_i2c_slave_set_tx(frame, len, require_idle)`**: 인터럽트 차단 하에 더블 버퍼를 교체하며, `require_idle != 0`일 때 이미 새 RX 프레임이 도착해 있으면(`g_slv_rx_flag != 0`) 이전 응답으로 ISR의 `RECEIVED` 표식을 덮어쓰지 않는다.
- **`chaino_slave_poll_busy()` 1슬롯 보류 버퍼**: `MODULE_CALL` 실행 중 도착한 `SESSION_END` 등의 프레임을 버리지 않고 보류 버퍼에 보관하며, 현재 세션의 `SESSION_END`이면 `rp_module_request_stop()`으로 실행 중인 모듈 VM을 즉시 중단시켜 STOP 정리 타임아웃을 방지한다.

---

## 4. 세션, 임대(Lease) 및 중복 실행 방지

### 4.1 세션 생명주기

- 마스터는 VM 실행(또는 `rp_host_reset_ex`)마다 `chaino_master_new_session()`으로 0이 아닌 32비트 `session_id`를 새로 발급한다.
- 원격 보드 객체(`Hana(0x41)`, `Oled(0x42)`, `Motor(0x43)` 등)를 해당 VM에서 처음 열 때 `CH_OP_SESSION_BEGIN(0x05)`을 전송한다.
  - 슬레이브는 기존 세션의 커스텀 모듈 VM, 장치(`Pin`/`Adc`/`Pwm`/`Tone`/`Neopixel`), OLED 상태, 중복 방지 캐시를 모두 초기화하고 `g_slave_active_session = req->session_id`로 설정한다.
  - 동일 VM 안에서 같은 주소의 보드 객체를 다시 열면 `SESSION_BEGIN` 대신 `CH_OP_PING`으로 연결만 확인한다.
- 프로그램 종료, 런타임 오류, `STOP`, 재업로드(`UPLOAD_BEGIN`), `BOOTSEL` 시 마스터는 로컬 하드웨어를 **먼저** 해제한 뒤, STOP 플래그의 영향을 받지 않는 `chaino_master_rpc_cleanup()`으로 활성 원격 노드들에 `CH_OP_SESSION_END(0x06)`을 전송한다(노드당 최대 60 ms, 전체 최대 300 ms).

### 4.2 임대(Lease) 및 하트비트 협상 (v0.5.0+)

마스터 전원 차단이나 I²C 케이블 단선처럼 `SESSION_END`를 보낼 수 없는 상황에서도 슬레이브 출력이 영구히 켜져 있지 않도록 임대 만료 메커니즘을 제공한다.

| 파라미터 | 값 | 설명 |
|---|---|---|
| 협상 플래그 | `CH_FLAG_LEASE = 0x01` | 마스터가 `SESSION_BEGIN` 요청의 `flags`에 설정; 지원 슬레이브가 응답 `flags`에 반향 |
| 하트비트 주기 | `CH_HEARTBEAT_MS = 500 ms` | 마지막 성공 통신 이후 유휴 상태가 500 ms 지속되면 전송 |
| 임대 만료 시간 | `CH_LEASE_MS = 2,000 ms` | 슬레이브가 2초 동안 유효한 하트비트나 성공 RPC를 받지 못하면 자율 정리 |

**동작 규칙:**

1. **구형 펌웨어 하위 호환**: 구형 마스터가 `CH_FLAG_LEASE` 없이 `SESSION_BEGIN`을 보내면 슬레이브는 `g_lease_deadline = 0`(무기한)으로 유지한다. 구형 슬레이브가 응답에 `CH_FLAG_LEASE`를 반향하지 않으면 마스터는 하트비트를 보내지 않는다.
2. **정상 RPC 시 하트비트 억제**: 같은 세션의 일반 RPC(`remote_rpc()`)가 **`CH_RPC_OK`**로 성공하고 해당 노드에 활성 임대(`heartbeat_due != 0`)가 있으면, 마스터는 다음 하트비트 기한을 **RPC 시작 시각 `t0 + 500 ms`**로 연장한다. 슬레이브 역시 `resp.status == CH_ST_OK`일 때 `g_lease_deadline = now + 2000 ms`로 갱신한다.
   - 오류 응답(`CH_RPC_ERR_REMOTE`, 통신 오류 등)은 기한을 미루지 않는다.
   - `CH_RPC_ERR_SESSION_EXPIRED`를 받으면 즉시 `heartbeat_due = 0`으로 비활성화하며, 이후 비세션 `PING`이 성공하더라도 임대를 자동 부활시키지 않는다.
3. **유휴·연산 루프·PIO 대기 중 하트비트 유지**:
   - `sleep()`, `poll()`, VM 루프 서비스(`rp_vm_loop_service`, 1 ms 주기), `I2c`/`Spi`/`Uart` 긴 대기에서 `rp_host_keepalive()`가 만기된 노드에 `CH_OP_HEARTBEAT(0x08)`(타임아웃 20 ms)를 보낸다.
   - `Pio.put()`/`putAll()`/`get()` 대기에서는 타이밍 민감 스트림(WS2812 등) 보호를 위해 `timeout_ms >= 500`이고 **마지막 워드 이후 50 ms 이상 연속 스톨**된 경우에만 호출당 1노드 라운드 로빈(`rp_host_keepalive_one()`)으로 전송한다.
4. **만료 시 자율 복구**: 슬레이브의 `chaino_slave_poll()`이 `now >= g_lease_deadline`을 감지하면 즉시 `chaino_slave_reset_session()`(커스텀 모듈 VM 종료 + 모든 핀/PWM/Tone/NeoPixel/OLED 해제 + 캐시 삭제)을 수행하고 `CH_ST_NO_REQ` 프레임을 게시한다.

### 4.3 세션 검증과 중복 실행 방지 (At-Most-Once)

`chaino_slave_poll()`은 수신한 프레임에 대해 **반드시 아래 순서**로 검증한다([chaino_proto.c](../sofia-host-chaino/hosts/chaino/firmware/chaino_proto.c#L926-L994)).

1. **프레임 디코드 실패** → `CH_ST_BAD_FRAME` 게시 후 반환.
2. **세션 유효성 검사 (캐시 조회보다 선행)**:
   - `req.op >= 0x10` 이고 `req.op != CH_OP_MODULE_API` 인 모든 장치·모듈 명령은 `req.session_id != 0 && req.session_id == g_slave_active_session`이어야 한다.
   - 불일치 시 즉시 `CH_ST_SESSION_EXPIRED` 반환. (만료된 세션이 직전 캐시 응답을 재사용하는 BUG-13 원천 차단.)
3. **하트비트 단축 경로 (`CH_OP_HEARTBEAT`)**:
   - 활성 세션+임대 유효 시 임대 연장 후 `CH_ST_OK`, 아니면 `CH_ST_SESSION_EXPIRED` 반환.
   - **중복 방지 캐시(`g_slave_last_req`/`resp`)를 덮어쓰지 않는다.**
4. **세션 단위 중복 방지 (`req.session_id != 0`)**:
   - 직전 완료된 `(g_slave_last_session, g_slave_last_seq)`와 일치할 때:
     - 64바이트 원문이 완전 일치(`memcmp == 0`) → `pin.toggle()` 등의 부작용을 **재실행하지 않고** `g_slave_last_resp` 재게시.
     - 64바이트 원문이 다름 → `CH_ST_SEQ_CONFLICT` 반환.
   - `session_id == 0`인 시스템 명령(`WHO`, `PING`, `SESSION_END`, USB `SET_ADDR`)은 멱등이므로 캐시 비교·저장 대상에서 제외한다(마스터 재부팅 후 `seq=1` 충돌 방지).
5. **실행 및 게시**:
   - 실행 전 `CH_ST_BUSY` 게시 → `slave_execute_op()` 실행 → `CH_ST_OK`이면 임대 연장 → 활성 세션 일치 시 캐시 갱신 → 최종 응답 프레임 게시.

### 4.4 읽기 전용 패시브 프로브 (비-Chaino 장치 보호)

마스터 부팅 정리(`chaino_master_cleanup_all_slaves`)와 체인 스캔(`chaino_master_scan`, `chaino_master_scan_addrs`)은 I²C 주소 `0x08..0x77`에 **단 1바이트도 쓰기 전에** 먼저 64바이트 **Read 전용 프로브**(`chaino_master_probe_passive`, 타임아웃 15 ms)를 수행한다.

- 응답 64바이트가 유효한 Chaino v1 프레임(`magic=0xC1`, `ver=1`, `len<=48`, CRC-16 일치)인 경우에만 Chaino 슬레이브로 판정한다.
- EEPROM, 일반 SSD1306 OLED, IMU 센서 등 비-Chaino I²C 장치는 프로브 단계에서 걸러져 **단 한 번의 Write도 발생하지 않는다**.
- 부팅 정리에서는 프로브 결과가 `status == CH_ST_NO_REQ && session_id == 0`인 깨끗한 슬레이브도 건너뛰고, 이전 세션 이력이 남은 슬레이브에만 `SESSION_END(session=0)`을 전송한다.

---

## 5. 오류 처리, 재시도 및 버스 복구

### 5.1 타임아웃 및 시도 횟수

| 호출 종류 | 기본 타임아웃 | 최대 Write 시도 | STOP 무시 | 비고 |
|---|---:|---:|:---:|---|
| 일반 RPC (`400 kHz`, 기본) | `20 ms` | 3회 | 아니오 | 단일 HAL I²C 전송당 최대 `250 ms` 캡 |
| 일반 RPC (`100 kHz` 폴백) | `60 ms` | 3회 | 아니오 | |
| `CH_OP_SET_ADDR` | `500 ms` | 3회 | 아니오 | Flash Config A/B 섹터 소거·기록 시간 포함 |
| `CH_OP_MODULE_CALL` | `450 ms` | 3회 | 아니오 | 슬레이브 VM 200 ms 상한 + 여유 |
| `CH_OP_MODULE_API` | `100 ms` | 3회 | 아니오 | 청크당 100 ms |
| `CH_OP_HEARTBEAT` | `20 ms` | 3회 | 아니오 | |
| 정리 전용 RPC (`cleanup`) | 최대 `60 ms` | 2회 | **예** | `rp_hal_delay_ms_raw()` 사용 |
| 스캔 `CH_OP_WHO` / 부팅 `SESSION_END` | `30 ms` / `20 ms` | 1회 | 아니오 / **예** | 패시브 프로브 통과 주소에만 전송 |

### 5.2 재읽기(Re-Read) vs 재전송(Retransmit) 분리 (단일 데드라인 + 상태 분류표)

Write 완료 후 빠른 명령은 `80~200 µs`의 짧은 여유 대기를 두고 첫 Read를 시작하며, 응답 상태에 따라 아래 표대로 동작한다([chaino_proto.c](../sofia-host-chaino/hosts/chaino/firmware/chaino_proto.c#L260-L470)).

| Read/Write 단계 상황 | 동작 | 이유 |
|---|---|---|
| `CH_ST_RECEIVED` 또는 `CH_ST_BUSY` | 적응형 µs 백오프(`100→200→400→800→1000 µs`) 후 **재읽기** | ISR이 요청을 정상 수신해 Core 0이 처리 중 |
| `CH_ST_NO_REQ` 또는 `(op, session_id, seq)` 불일치 | 최대 3회(재전송 와이어 여유 시간 예약) **재읽기**, 초과 시 **재전송** | 구형 v1 슬레이브 직전 응답 대비; 기본 타임아웃 안에 재전송이 반드시 도달하도록 보장 |
| 응답 CRC/프레임 디코드 실패 | 즉시 **재읽기** (최대 4회), 초과 시 재전송 | Read 구간 노이즈일 뿐 요청은 정상 수신되었을 가능성 |
| `CH_ST_BAD_FRAME` | 즉시 동일 `seq`로 **재전송** | 슬레이브가 요청 프레임 자체를 손상으로 거부 |
| `CH_ST_UNSUPPORTED_VER` / `CH_I2C_ERR_ARB_LOST` | 재시도 없이 **즉시 실패** | 프로토콜 버전 불일치 또는 이중 Master 버스 충돌(`ARB_LOST`) |
| `CH_I2C_ERR_NACK` (Write) / `CH_I2C_ERR_PARTIAL` | 주소 NACK은 복구 없이 재시도; 부분 전송·버스 오류는 복구(1회) 후 재시도 | 주소 NACK(미전달)과 Write ACK 후 응답 타임아웃(`operation result uncertain`)을 명확히 구분 |
| 중복 I²C 주소 감지 (`scan` / 노드 열기) | `WHO`/`SESSION_BEGIN` 직후 고유 16B 보드 ID를 반환하는 `PING` 검증 | 동일 기종 보드 2대의 wired-AND 충돌을 즉시 CRC 오류로 검출 |

### 5.3 NXP UM10204 §3.1.16 9-클럭 버스 복구

- **발동 조건**: Write 또는 Read에서 `CH_I2C_ERR_TIMEOUT` 또는 `CH_I2C_ERR_BUS` 발생 시 RPC당 최대 1회 수행. **주소 NACK(`CH_I2C_ERR_NACK`)에서는 절대 발동하지 않는다.**
- **복구 절차** ([rp_hal_pico.c](../sofia-host-chaino/hosts/chaino/firmware/rp_hal_pico.c#L648-L688)):
  1. `i2c_deinit(i2c1)` 후 `GP2`(SDA), `GP3`(SCL)을 입력 + 내부 풀업(오픈드레인)으로 전환.
  2. SCL이 HIGH로 풀릴 때까지 최대 **2 ms** 대기 (20 µs 간격). 안 풀리면 `BUS_STUCK` 실패 반환.
  3. SDA가 LOW인 동안 SCL을 오픈드레인 출력 LOW(6 µs) → 입력 HIGH(6 µs)로 **최대 9회** 클럭 펄스 송출.
  4. **STOP 조건** 생성: SDA LOW(6 µs) → SCL HIGH(6 µs) → SDA HIGH(6 µs).
  5. SDA와 SCL이 모두 HIGH인지 확인 후 `rp_hal_i2c_master_init()`으로 `i2c1` 재초기화.

---

## 6. OpCode 상세 레퍼런스

모든 다중 바이트 필드는 **리틀엔디언(LE)**이며, `CH_ST_ERR` 시 응답 페이로드는 항상 최대 48바이트의 UTF-8 오류 문자열이다.

### 6.1 시스템 · 세션 · 탐색 (`0x01` ~ `0x08`)

> 세션 0 허용 (단, `SESSION_BEGIN`은 `session_id != 0` 필수, `HEARTBEAT`는 활성 세션 필수).

| OpCode | 이름 | 요청 페이로드 | 응답 페이로드 (`CH_ST_OK`) | 설명 |
|---|---|---|---|---|
| `0x01` | `CH_OP_PING` | 없음 (`0 B`) | `board_id[16]` (`16 B`, ASCII) | 보드 생존 확인 및 고유 16자리 보드 ID 반환 |
| `0x02` | `CH_OP_WHO` | 없음 (`0 B`) | UTF-8 보드명 (예: `"Chaino_Hana"`, `"Chaino_Oled"`, `"Chaino_Pico"`) | 보드 프로필 식별자 반환 |
| `0x03` | `CH_OP_VERSION` | 없음 (`0 B`) | UTF-8 펌웨어 버전 (예: `"0.6.0"`, `"0.6.0-sim"`) | 슬레이브 펌웨어 버전 문자열 |
| `0x04` | `CH_OP_TEMP_C` | 없음 (`0 B`) | `temp_c` (`f64`, `8 B`) | RP2040 내장 온도 센서 섭씨 온도 |
| `0x05` | `CH_OP_SESSION_BEGIN` | 없음 (`0 B`)<br>`flags`: `0x01` = Lease 요청 | UTF-8 보드명 (`CH_WHO_NAME`)<br>`flags`: `0x01` = Lease 수락 | 새 세션 시작(`session_id != 0`). 기존 장치·모듈·캐시 전체 초기화 |
| `0x06` | `CH_OP_SESSION_END` | 없음 (`0 B`) | 없음 (`0 B`) | `session_id == 0` 또는 활성 세션 일치 시 모든 장치·모듈·캐시 초기화 |
| `0x07` | `CH_OP_SET_ADDR` | `[0] new_addr` (`u8`, `0x08..0x77`) | `[0] new_addr` (`u8`, `1 B`) | 슬레이브 Flash Config A/B에 새 I²C 주소 저장 (재부팅 후 적용) |
| `0x08` | `CH_OP_HEARTBEAT` | 없음 (`0 B`) | 없음 (`0 B`) | 활성 Lease를 `now + 2000 ms`로 연장. 중복 방지 캐시를 덮어쓰지 않음 |

---

### 6.2 디지털 핀 Pin (`0x10` ~ `0x16`)

> 활성 세션 필수. 핀 모드 값: `0 = OUT`, `1 = IN`, `2 = IN_PULL_UP`, `3 = IN_PULL_DOWN`.

| OpCode | 이름 | 요청 페이로드 | 응답 페이로드 | 설명 |
|---|---|---|---|---|
| `0x10` | `CH_OP_PIN_OPEN` | `[0] pin` (`u8`)<br>`[1] mode` (`u8`, `0..3`)<br>`[2] init_out` (`u8`, `0/1`) | 없음 (`0 B`) | GPIO 핀 점유 및 초기 모드·출력 설정 |
| `0x11` | `CH_OP_PIN_READ` | `[0] pin` (`u8`) | `[0] level` (`u8`, `0/1`) | 현재 핀 논리 레벨 읽기 |
| `0x12` | `CH_OP_PIN_WRITE` | `[0] pin` (`u8`)<br>`[1] level` (`u8`, `0/1`) | 없음 (`0 B`) | 출력 핀 레벨 쓰기 |
| `0x13` | `CH_OP_PIN_TOGGLE` | `[0] pin` (`u8`) | 없음 (`0 B`) | 출력 핀 반전 (중복 방지 캐시로 재시도 시 이중 반전 차단) |
| `0x14` | `CH_OP_PIN_SET_MODE` | `[0] pin` (`u8`)<br>`[1] mode` (`u8`, `0..3`)<br>`[2] init_out` (`u8`, `0/1`)<br>`[3] has_init_out` (`u8`, `0/1`) | 없음 (`0 B`) | 런타임 핀 방향·풀업/풀다운 전환 (`setOutput`/`setInput`) |
| `0x15` | `CH_OP_PIN_GET_MODE` | `[0] pin` (`u8`) | `[0] mode` (`u8`, `0..3`) | 현재 핀 모드 코드 조회 |
| `0x16` | `CH_OP_PIN_CLOSE` | `[0] pin` (`u8`) | 없음 (`0 B`) | 핀 해제 및 입력 복귀 |

---

### 6.3 아날로그 입력 Adc (`0x20` ~ `0x22`)

> 활성 세션 필수. 허용 핀: `hana`/`oled` `GP26..29`, `pico` `GP26..28`.

| OpCode | 이름 | 요청 페이로드 | 응답 페이로드 | 설명 |
|---|---|---|---|---|
| `0x20` | `CH_OP_ADC_OPEN` | `[0] pin` (`u8`) | 없음 (`0 B`) | ADC 채널 점유 |
| `0x21` | `CH_OP_ADC_READ` | `[0] pin` (`u8`) | `[0..7] ratio` (`f64`, `0.0..1.0`) | 12비트 ADC 정규화 값 읽기 |
| `0x22` | `CH_OP_ADC_CLOSE` | `[0] pin` (`u8`) | 없음 (`0 B`) | ADC 핀 해제 |

---

### 6.4 PWM 출력 (`0x30` ~ `0x35`)

> 활성 세션 필수.

| OpCode | 이름 | 요청 페이로드 | 응답 페이로드 | 설명 |
|---|---|---|---|---|
| `0x30` | `CH_OP_PWM_OPEN` | `[0] pin` (`u8`)<br>`[1..8] freq_hz` (`f64`) | 없음 (`0 B`) | PWM 슬라이스 점유 및 초기 주파수 설정 |
| `0x31` | `CH_OP_PWM_SET_DUTY` | `[0] pin` (`u8`)<br>`[1..8] duty` (`f64`, `0.0..1.0`) | 없음 (`0 B`) | 듀티 비 설정 |
| `0x32` | `CH_OP_PWM_GET_DUTY` | `[0] pin` (`u8`) | `[0..7] duty` (`f64`) | 현재 듀티 비 조회 |
| `0x33` | `CH_OP_PWM_SET_FREQ` | `[0] pin` (`u8`)<br>`[1..8] freq_hz` (`f64`) | 없음 (`0 B`) | 주파수 변경 |
| `0x34` | `CH_OP_PWM_GET_FREQ` | `[0] pin` (`u8`) | `[0..7] freq_hz` (`f64`) | 실제 설정된 주파수 조회 |
| `0x35` | `CH_OP_PWM_CLOSE` | `[0] pin` (`u8`) | 없음 (`0 B`) | PWM 출력 정지 및 핀 해제 |

---

### 6.5 톤/부저 Tone (`0x40` ~ `0x43`)

> 활성 세션 필수. 주파수 범위 `20.0 ~ 20,000.0 Hz`, 지속 시간 `1 ~ 86,400,000 ms`.

| OpCode | 이름 | 요청 페이로드 | 응답 페이로드 | 설명 |
|---|---|---|---|---|
| `0x40` | `CH_OP_TONE_OPEN` | `[0] pin` (`u8`) | 없음 (`0 B`) | Tone용 PWM 슬라이스 점유 |
| `0x41` | `CH_OP_TONE_PLAY` | `[0] pin` (`u8`)<br>`[1] has_ms` (`u8`, `0/1`)<br>`[2..5] duration_ms` (`u32`)<br>`[6..13] freq_hz` (`f64`) | 없음 (`0 B`) | 지정 주파수 재생 (`has_ms=1`이면 자동 종료 타이머 설정) |
| `0x42` | `CH_OP_TONE_STOP` | `[0] pin` (`u8`) | 없음 (`0 B`) | 재생 즉시 중단 (출력 LOW 보장) |
| `0x43` | `CH_OP_TONE_CLOSE` | `[0] pin` (`u8`) | 없음 (`0 B`) | Tone 정지 및 핀 해제 |

---

### 6.6 원격 NeoPixel (`0x50` ~ `0x52`)

> 활성 세션 필수. 1회 48B 페이로드 제약에 맞춰 원격은 **1 ~ 8 LED** (`CH_REMOTE_NEO_MAX = 8`) 지원. 색상 순서 코드: `10 = GRB`, `11 = RGB`, `12 = GRBW`, `13 = RGBW`.

| OpCode | 이름 | 요청 페이로드 | 응답 페이로드 | 설명 |
|---|---|---|---|---|
| `0x50` | `CH_OP_NEO_OPEN` | `[0] pin` (`u8`)<br>`[1..2] count` (`u16`, `1..8`)<br>`[3] order` (`u8`, `10..13`) | `[0] slot` (`u8`, `0..3`) | PIO0 상태머신 점유 및 인스턴스 슬롯 번호 반환 |
| `0x51` | `CH_OP_NEO_SHOW_PACK` | `[0] slot` (`u8`)<br>`[1] count` (`u8`, `1..8`)<br>`[2 .. 2+4*count-1]` 패킹된 32비트 픽셀 워드 배열 | 없음 (`0 B`) | 밝기·색상 순서 적용 완료된 워드를 전송·래치(300 µs) |
| `0x52` | `CH_OP_NEO_CLOSE` | `[0] slot` (`u8`) | 없음 (`0 B`) | 소등 후 PIO0 SM 및 핀 해제 |

---

### 6.7 OLED Retained-Mode 엔진 (`0x60` ~ `0x6C`)

> 활성 세션 필수. `CH_HAS_LOCAL_OLED == 1` (`Chaino_Oled` 프로필)에서만 지원하며, 비-OLED 슬레이브는 `CH_ST_ERR` (`unsupported op`) 반환.
> 색상 인코딩: `0 = OFF(검정)`, `1 = ON(흰색)`, `2 = NONE(투명/없음)`.
> 객체 종류(`kind`): `1=Rect`, `2=Circle`, `3=RoundRect`, `4=Polygon`, `5=Shape`, `6=Line`, `7=Text`, `8=DotMap`, `9=Group`.

| OpCode | 이름 | 요청 페이로드 | 응답 페이로드 | 설명 |
|---|---|---|---|---|
| `0x60` | `CH_OP_OLED_OPEN` | 없음 (`0 B`) | `[0..1] width` (`u16`, `128`), `[2..3] height` (`u16`, `64`), `[4] max_objs` (`48`), `[5] fps`, `[6] flags` (`7 B`) | OLED 엔진 활성화 및 기본 사양 반환 |
| `0x61` | `CH_OP_OLED_CLOSE` | 없음 (`0 B`) | 없음 (`0 B`) | 객체 정리 및 대기 배너 복귀 |
| `0x62` | `CH_OP_OLED_CONFIG` | `[0] mask` (`u8`, bit0=FPS, 1=BG, 2=CONTRAST, 3=INVERT, 4=ROT180, 5=POWER, 6=FREEZE)<br>`[1] fps`, `[2] bg`, `[3] contrast`, `[4] flags` (`5 B`) | `[0] fps`, `[1] bg`, `[2] contrast`, `[3] flags`, `[4] obj_count` (`5 B`) | 화면 설정 변경 및 현재 설정/객체 수 조회 (`mask=0`은 조회 전용) |
| `0x63` | `CH_OP_OLED_CLEAR` | 없음 (`0 B`) | 없음 (`0 B`) | 모든 디스플레이 객체 제거 |
| `0x64` | `CH_OP_OLED_FLUSH` | 없음 (`0 B`) | 없음 (`0 B`) | 즉시 프레임 렌더링 및 SPI0(4 MHz) 전송 |
| `0x65` | `CH_OP_OLED_OBJ_NEW` | `[0] kind` (`u8`), `[1] color` (`u8`), `[2..9] p0..p3` (`i16 × 4`) (`10 B`) | `[0..3] handle` (`u32`, 세대 번호 포함 32비트 핸들) (`4 B`) | 객체 생성 및 핸들 반환 |
| `0x66` | `CH_OP_OLED_OBJ_REMOVE` | `[0..3] handle` (`u32`) (`4 B`) | 없음 (`0 B`) | 객체 삭제 (그룹이면 하위 포함) |
| `0x67` | `CH_OP_OLED_OBJ_XFORM` | `[0..3] handle` (`u32`), `[4] mask` (`u8`: bit0=X,1=Y,2=AX,3=AY,4=ROT,5=SX,6=SY), `[5] pad`, `[6..33] vals[7]` (`f32 × 7`) (`34 B`) | 없음 (`0 B`) | 위치·앵커·회전·배율 갱신 |
| `0x68` | `CH_OP_OLED_OBJ_STYLE` | `[0..3] handle` (`u32`), `[4..5] mask` (`u16`), `[6] fill`, `[7] line_col`, `[8] line_w`, `[9] st_flags`(bit0=SHOWN,1=TO_FRONT,2=TO_BACK), `[10] font_id`, `[11] font_scale`, `[12] line_sp` (`i8`), `[13] pad`, `[14..21] p0..p3` (`i16 × 4`) (`22 B`) | 없음 (`0 B`) | 채우기·외곽선·표시·정렬·도형 기하·폰트 설정 |
| `0x69` | `CH_OP_OLED_OBJ_MOTION` | `[0..3] handle` (`u32`), `[4] mask` (`u8`: bit0=DX,1=DY,2=DROT,3=STOP_MOVE,4=BLINK,5=STOP_BLK), `[5] pad`, `[6..9] dx`, `[10..13] dy`, `[14..17] drot`, `[18..21] blink_sec` (`f32 × 4`), `[22..25] blink_cnt` (`u32`) (`26 B`) | 없음 (`0 B`) | 슬레이브 자율 애니메이션(이동·회전·깜빡임) 설정 |
| `0x6A` | `CH_OP_OLED_OBJ_DATA` | `[0..3] handle` (`u32`), `[4] tx_id` (`u8`), `[5] subop` (`1=TEXT`, `2=POINTS`, `3=DOTMAP_ROWS`, `4=DOTMAP_POINT`, `5=DOTMAP_CLEAR`), `[6] flags` (`bit0 = MORE`), `[7..8] offset` (`u16`), `[9] dlen` (`u8`, `0..38`), `[10..10+dlen-1] data` | 없음 (`0 B`) | 텍스트(최대 63B)·다각형 꼭짓점(최대 12점)·도트맵(최대 32×32 @ 2bpp = 256B)을 최대 38B 청크로 분할 전송 |
| `0x6B` | `CH_OP_OLED_OBJ_GET` | `[0..3] handle` (`u32`), `[4] query` (`0=XFORM`, `1=STYLE`, `2=MOTION`, `3=DOTPOINT`, `4=TEXT`, `5=POINTS`), `[5..6] arg0` (`i16`), `[7..8] arg1` (`i16`) (`9 B`) | 쿼리별 직렬화 데이터 (최대 `48 B`) | 객체 속성·도트·텍스트/꼭짓점 청크 조회 |
| `0x6C` | `CH_OP_OLED_GROUP_OP` | `[0..3] group_handle` (`u32`), `[4] subop` (`0=ADD`, `1=CLEAR`), `[5..8] child_handle` (`u32`) (`9 B`) | 없음 (`0 B`) | 그룹 자식 추가/비우기 (최대 중첩 깊이 4) |

---

### 6.8 사용자 정의 커스텀 모듈 RPC (`0x70` ~ `0x71`, v0.6.0)

Flash `0x140000` 모듈 영역(`CHMOD001` 헤더 + `init.sfc` + compact JSON API)이 설치된 Custom Firmware 슬레이브에서 동작한다([rp_module.inc](../sofia-host-chaino/hosts/chaino/firmware/rp_module.inc), [rp_module_service.inc](../sofia-host-chaino/hosts/chaino/firmware/rp_module_service.inc)).

| OpCode | 이름 | 세션 규칙 | 요청 페이로드 | 응답 페이로드 (`CH_ST_OK`) |
|---|---|---|---|---|
| `0x70` | `CH_OP_MODULE_CALL` | 활성 세션 필수 | `[0..3] api_hash` (`u32` LE, API 지문)<br>`[4] method_op` (`u8`: `0`=open, `1..32`=공개 메서드, `255`=close)<br>`[5..47] json_args` (UTF-8 JSON 배열 문자열, 최대 **43 B**) | UTF-8 JSON 배열 직렬화 반환값 (0개 반환 시 `0 B`, 1개 이상 `[v0, v1, ...]`, 최대 **48 B** — Sofia 다중 반환 `return a, b` 지원) |
| `0x71` | `CH_OP_MODULE_API` | **세션 0 허용** (읽기 전용 디스커버리) | 선택 `[0..1] offset` (`u16` LE; 생략 시 `0`) | `[0..1] total_len` (`u16` LE, 최대 512 B)<br>`[2..47] chunk` (compact JSON API 조각, 최대 **46 B**) |

**커스텀 모듈 서비스 실행 규칙 (Slave Core 0):**

1. **API 지문 검증**: `CH_OP_MODULE_CALL`의 `[0..3] api_hash`가 슬레이브 내장 `CHMOD001`의 `module_hash`와 다르면 즉시 `CH_ST_ERR` (`"module API mismatch"`).
2. **서비스 VM 생명주기**:
   - 첫 호출은 반드시 `method_op = 0`(open)이어야 한다. 이때 176 KiB VM 풀에 `service_vm`을 생성하고 내장 `init.sfc`를 실행해 `ch.bindModule(_dispatch)`로 디스패처를 등록한 뒤 `op = 0`을 호출한다.
   - `method_op = 255`(close) 완료, 최초 open 실패, 세션 종료(`SESSION_END`), 임대 만료 시 `chaino_module_reset()`이 `onExit`/`onDeviceExit` 훅을 실행하고 `service_vm` 및 로컬 하드웨어를 완전히 정리한다.
3. **200 ms 실행 상한 및 재진입 금지**:
   - 각 `CH_OP_MODULE_CALL`은 `rp_hal_begin_exit_hooks(S, 200u)`로 **200 ms** 시간 예산 안에 강제 제한된다(임대 만료 2,000 ms보다 충분히 짧음).
   - 사용자 메서드 실행 도중 VM의 주기적 서비스 지점(`rp_vm_loop_service` → `rp_host_keepalive`)에서는 `chaino_slave_poll_busy()`가 실행된다. 이 함수는 **`CH_OP_HEARTBEAT`만 즉시 임대 연장 후 `CH_ST_OK`로 응답**하고, 그 외 모든 새 I²C 요청은 재진입하지 않고 `CH_ST_BUSY`를 반환한다(직전 중복 방지 캐시 보존).
   - 200 ms 타임아웃, USB `STOP`, 또는 `sf_isoom(S)` 발생 시 `CH_ST_ERR`를 응답한 뒤 즉시 `chaino_slave_reset_session()`으로 세션을 무효화하고 서비스 VM을 파기해 다음 새 세션에서 깨끗하게 복구한다.
4. **Slave 역할 제한**: Slave 서비스 VM 안에서 `scan()`, 원격 보드 객체(`Hana(0x41)` 등), `moduleCall()` 등 Master 전용 API를 호출하면 런타임 오류(`"requires Master mode"`)로 거부된다.

---

## 7. 실전 통신 예제: `oled.Rect(10, 20)` 호출 절차

마스터가 I²C 주소 `0x41`의 OLED 슬레이브(`Chaino_Oled`)에 아래 코드를 실행했을 때, I²C1(`400 kHz`) 와이어 위에서 실제로 오가는 절차와 64바이트 프레임 내용이다.

```lua
import chaino (Oled)

let oled = Oled(0x41)       -- 사전 준비: SESSION_BEGIN(0x05) + OLED_OPEN(0x60)
let r = oled.Rect(10, 20)   -- 핵심 호출: OLED_OBJ_NEW(0x65)
```

### 7.1 사전 준비 (`let oled = Oled(0x41)`)

해당 VM 실행에서 `0x41`과 처음 통신할 때 두 번의 RPC가 먼저 완료된다(이미 열려 있으면 생략).

| 순서 | OpCode | 요청 요약 | 응답 요약 |
|---:|---|---|---|
| ① | `0x05` `SESSION_BEGIN` | `session_id = 0x12345678`, `seq = 1`, `flags = 0x01` (Lease 요청) | `status = OK`, `flags = 0x01` (Lease 수락), payload = `"Chaino_Oled"` |
| ② | `0x60` `OLED_OPEN` | `session_id = 0x12345678`, `seq = 2`, `len = 0` | `status = OK`, payload `7 B`: `128×64`, `max_objs=48`, `fps=30`, `POWER=1` |

### 7.2 `oled.Rect(10, 20)` 실행의 7단계

1. **Master 호스트 바인딩 (`ch_rect_init` → `oled_obj_create_common`)**:
   - 인자 검증: `w = 10` (`0..256`), `h = 20` (`0..256`), 3번째 인자 `color` 생략 → 기본값 `CH_OLED_COL_ON (1 = 흰색)`.
   - Master 로컬 레지스트리 슬롯(`ridx = 0`)과 GC 루트(`sf_ref`)를 예약하고 10바이트 페이로드를 리틀엔디언으로 패킹한다:
     - `pl[0] = 0x01` (`CH_OLED_KIND_RECT`), `pl[1] = 0x01` (`CH_OLED_COL_ON`)
     - `pl[2..3] = 0A 00` (`p0 = 10`), `pl[4..5] = 14 00` (`p1 = 20`), `pl[6..9] = 00 00 00 00` (`p2 = 0, p3 = 0`)
2. **64바이트 요청 프레임 인코딩 (`chaino_frame_encode`)**:
   - `op = 0x65` (`CH_OP_OLED_OBJ_NEW`), `session_id = 0x12345678`, `seq = 3`, `len = 10`, 미사용 `[24..61]`은 `0x00` 패딩, `[0..61]`의 CRC-16/CCITT-FALSE = **`0xD030`** (`30 D0` LE).
3. **I²C1 Write 64B (`400 kHz`, 주소 `0x41`, 기본 타임아웃 `20 ms`)**:
   - Master가 `START → 0x82 (0x41<<1 | W) → 64바이트 → STOP` 전송(약 1.5 ms 소요).
   - Slave의 `I2C1_IRQ`가 `FIRST_DATA_BYTE`로 `rx_pos = 0`을 맞추고 64바이트를 모두 받으면 `g_slv_rx_ready`로 복사 → `__dmb()` → `g_slv_rx_flag = 1`.
4. **Slave Core 0 검증 · `BUSY` 게시 · 사각형 객체 생성**:
   - `chaino_slave_poll()`이 `poll_rx()`로 프레임을 꺼내 CRC-16(`0xD030`) 검증 → 활성 세션 `0x12345678` 일치 확인 → 신규 `seq = 3` 확인 → 실행 직전 `CH_ST_BUSY (0x02)` 프레임 게시.
   - `chaino_oled_obj_new(kind=1, color=1, p0=10, p1=20, 0, 0)` 실행:
     - 정적 객체 풀 `g_objs[0]` 할당 (`slot = 0`, `gen24 = 1`)
     - 기본 위치 화면 중앙 `(x=64, y=32)`, 앵커 `(0.5, 0.5)`, 배율 `(1.0, 1.0)`, 채우기 `ON(1)` 설정
     - 32비트 핸들 발급: `handle = (gen24 << 8) | slot = 0x00000100`
     - **`g_dirty = 1`만 마킹** (이 시점에 SPI0 화면 전송을 기다리지 않으므로 I²C 응답이 수백 µs 내에 끝남).
   - `g_lease_deadline = now + 2000 ms` 연장, 중복 방지 캐시에 `(seq=3 요청/응답 64B)` 저장.
5. **64바이트 응답 프레임 게시 (`rp_hal_i2c_slave_set_tx`)**:
   - `op = 0x65`, `status = 0x00` (`CH_ST_OK`), `session_id = 0x12345678`, `seq = 3`, `len = 4`, `payload[0..3] = 00 01 00 00` (`0x00000100` LE), CRC-16 = **`0xA33E`** (`3E A3` LE).
   - 비활성 TX 버퍼에 기록 → `__dmb()` → `g_slv_tx_active` 원자 교체.
6. **I²C1 Read 64B 폴링 & Master 객체 완성**:
   - Master가 `START → 0x83 (0x41<<1 | R) → 64바이트 → STOP` 수신 (`CH_ST_BUSY`가 오면 1 ms 대기 후 재읽기).
   - CRC-16(`0xA33E`) 및 `(op=0x65, session_id, seq=3, status=OK)` 검증 후 `handle = 0x00000100` 추출.
   - Master의 `remote_note_rpc()`가 다음 하트비트 기한을 `t0 + 500 ms`로 연장(중복 하트비트 억제).
   - SofiaScript에 `Rect` 객체 `r` 반환 (`r` 내부에 `addr = 0x41`, `handle = 0x00000100` 보관). 이후 `r.setXY(30, 40)` 등을 호출하면 이 32비트 핸들을 실어 `CH_OP_OLED_OBJ_XFORM (0x67)`으로 전송한다.
7. **Slave 자율 화면 렌더링 (I²C 트랜잭션 이후 비동기 수행)**:
   - 다음 30 FPS 틱(최대 33.3 ms 이내)에 Slave Core 0의 `chaino_oled_service()`가 `g_dirty == 1`을 감지해 128×64 프레임버퍼에 10×20 흰색 사각형을 그리고, 변경된 페이지(Page 2~5)만 **SPI0 (4 MHz)**로 SH1106 패널에 전송한다. 즉시 표시가 필요하면 `oled.flush()`(`CH_OP_OLED_FLUSH = 0x64`)를 호출한다.

### 7.3 실제 64바이트 와이어 덤프 (HEX)

| 구분 | 오프셋 `[0..13]` 헤더 (14 B) | `[14..]` 페이로드 + 0 패딩 (48 B) | `[62..63]` CRC-16 (LE) |
|---|---|---|---|
| **요청 (`0x65`)** | `C1 01 65 00` `78 56 34 12` `03 00 00 00` `0A 00` | `01 01 0A 00 14 00 00 00 00 00` + `00 × 38` | `30 D0` (`0xD030`) |
| **응답 (`OK`)** | `C1 01 65 00` `78 56 34 12` `03 00 00 00` `04 00` | `00 01 00 00` (`handle=0x00000100`) + `00 × 44` | `3E A3` (`0xA33E`) |

---

## 8. v1 → v2 프로토콜 개선·최적화 내역

Chaino I²C1 프로토콜은 세 가지 핵심 철학—**(1) 오류는 반드시 검출/수정**, **(2) 전송속도는 가능한 빠르게**, **(3) 통신순서와 패킷구조는 최대한 단순하게**—에 따라 1·2·3단계로 고도화되었다. 모든 v1 개선은 와이어 하위 호환을 유지하며, v2 확장(`CH_FLAG_V2_DUAL`)은 `SESSION_BEGIN` 협상을 통해 신·구 펌웨어가 안전하게 공존한다.

### 8.1 철학별 주요 변경 사항

#### ① 오류 검출 · 수정 강화 (철학 1)

| 개선 항목 | 기존 v1의 한계 | v1/v2 개선 구현 |
|---|---|---|
| **목적지 I²C 주소 CRC 보호 + 노드별 독립 세션** | 모든 원격 노드가 동일 `session_id`를 공유하고 CRC에 I²C 주소가 빠져 주소 1비트 오류 시 다른 보드가 명령을 오실행할 위험 | 원격 노드마다 `get_rand_32()` 기반 독립 `session_id` 발급 + **v2 CRC-16에 목적지 주소 1B 추가 반영**(와이어 오버헤드 0 B) |
| **동일 기종 중복 주소(`0x40`) 검출** | `WHO`/`SESSION_BEGIN` 응답(`CH_WHO_NAME`)이 동일해 보드 2대가 같은 주소에 꽂혀도 wired-AND가 CRC를 통과 | `scan` 및 노드 열기 시 고유 16B 보드 ID를 반환하는 **`PING` 교차 검증** 추가 → 충돌 시 즉시 `"duplicate I2C address"` 보고 |
| **Slave IRQ 4단계 순서 & 정확 길이 검증** | `RX → RD_REQ → TX_ABRT → STOP_DET` 순서라 이전 `STOP_DET`과 새 `RD_REQ`가 겹치면 첫 바이트 중복 송신; 65B+ 초과 프레임 허용 | **`TX_ABRT → RX_FULL → STOP/RESTART → RD_REQ`** 순으로 재배치 + 정확히 `32B`/`64B`만 수락(초과·미달 시 `CH_ST_BAD_FRAME`) |
| **ISR 상수 `CH_ST_RECEIVED` 게시** | `BAD_FRAME`(`seq=0`) 잔여 응답을 새 요청 실패로 오인하고, 12회 stale 재시도가 기본 20 ms 타임아웃 안에 도달 불가 | ISR이 수신 완료 즉시 사전 인코딩된 **`RECEIVED` 상수 프레임** 게시 + 재전송 와이어 시간을 예약하는 단일 데드라인 루프 |
| **`MODULE_CALL` 중 `SESSION_END` 보류 버퍼** | `chaino_slave_poll_busy()`가 `SESSION_END`를 소비·폐기해 STOP 시 최대 2초 출력 유지 및 `REMOTE_CLEANUP_FAILED` 발생 | 1슬롯 보류 버퍼에 보관하고 현재 세션 `SESSION_END` 수신 시 **`rp_module_request_stop()`으로 모듈 VM 즉시 중단** |
| **버스 충돌(`ARB_LOST`) & 부분 전송 분리** | Pico SDK가 `ARB_LOST`를 주소 NACK과 동일하게 반환해 이중 Master 충돌을 `"노드 없음"`으로 오분류 | 직접 `tx_abrt_source` 판별로 `ARB_LOST`(이중 Master), `PARTIAL`(중간 데이터 NACK), `NACK`(미전달) 구분 + 복구 실패 시 `g_master_ready = 0` |
| **하드웨어 레지스터 · 버전 · 세션 리셋 통지** | General Call(`0x00`) 활성, 타 슬레이브 STOP IRQ 유입, 모듈 타임아웃 시 세션 초기화 미통지, 버전 불일치 시 노이즈 재시도 | `IC_ACK_GENERAL_CALL = 0`, `STOP_DET_IFADDRESSED = 1`, `CH_ST_UNSUPPORTED_VER`(즉시 실패), 모듈 타임아웃/OOM 시 `CH_ST_SESSION_EXPIRED` 반환 |
| **Custom RPC 다중 반환 API 지문 구분** | 다중 반환 지원 후 응답 JSON이 `10` → `[10]`으로 바뀌었으나 `fingerprint()` 프로토콜 상수가 `1`로 동일 | `chaino_compile.py`의 `MODULE_RPC_PROTOCOL = 2` 반영으로 구/신 Custom UF2 혼용 원천 차단 |

#### ② 전송속도 및 처리량 최적화 (철학 2)

| 최적화 항목 | 개선 효과 |
|---|---|
| **공식 UF2 3종 기본 클럭 `400 kHz` 적용** | 100 kHz 대비 와이어 전송 시간 **4배 단축** (`11.70 ms` → `2.93 ms` / 64B 왕복). Hana·Pico·OLED UF2 3종 모두 `400,000 Hz` 반영 |
| **v2 32B/64B 이중 고정 프레임 (`CH_FLAG_V2_DUAL`)** | `Pin`·`Adc`·`Pwm`·`Tone`·`HeartBeat`·`OLED_OBJ_NEW` 등 소형 명령을 **32B SHORT**로 전송 → 400 kHz 왕복 **`2.93 ms` → `1.49 ms` (-49.2%)**. Suite 33 84-RPC 실측 전송량 `11,264 B` → **`5,888 B` (-47.7%)** |
| **Write 후 짧은 여유(`80~200 µs`) + 적응형 µs 백오프** | 첫 Read에서 stale/`BUSY` 64B를 읽고 `1 ms` 고정 대기하는 낭비(`+2.46 ms`) 제거. `100 → 200 → 400 → 800 → 1000 µs` 단계 대기 |
| **빠른 명령 `BUSY` 인코딩 생략 + 4비트 CRC-16 LUT** | ISR `RECEIVED`로 빠른 명령의 `BUSY` 인코딩·CRC 제거(Slave CRC 3회→2회) + 32B ROM 니블 LUT로 CRC 반복 **-75%**(496→124회) |
| **Slave TX FIFO 8B 일괄 공급 (`RD_REQ`)** | 16단계 DW_apb_i2c TX FIFO에 `RD_REQ`당 최대 8바이트씩 적재 → 프레임당 `RD_REQ` 인터럽트 **64회 → 4~8회(-87~94%)** |

#### ③ 통신순서·패킷구조 단순성 & 하위 호환 (철학 3)

- **Write → Read 단일 왕복 구조 유지**: 완전 가변 길이 Read의 2단계 길이 조회 복잡도를 피하고, OpCode별 고정 크기(`32 B` 또는 `64 B`)로 단순함과 속도를 동시에 확보했다.
- **마스터 재시도 상태 기계 단순화**: 얽혀 있던 다중 카운터를 **단일 마감 시간 + 4가지 상태 분류표**(`RECEIVED`/`BUSY` 대기, Read CRC 즉시 재읽기, `BAD_FRAME`/NACK 동일 `seq` 재전송, `ERR`/`SESSION_EXPIRED`/`SEQ_CONFLICT`/`UNSUPPORTED_VER`/`ARB_LOST` 즉시 실패)로 정리했다.
- **무중단 양방향 하위 호환**: 탐색(`WHO`/`PING`), `SESSION_BEGIN`, `SET_ADDR`은 항상 v1 64B를 유지한다. 구형 v1 Master ↔ v2 Slave 및 v2 Master ↔ 구형 v1 Slave 모두 자동으로 v1 64B 모드로 폴백한다.

### 8.2 검증 요약 (시뮬레이터 33/33 & RP2040 UF2 3종)

- **PC 시뮬레이터 회귀 + 고장 주입 ([tests.py](../sofia-host-chaino/hosts/chaino/tests.py) Suite 1~33)**: 33 / 33 전체 통과
  - Suite 33 실측: Pin 84회 RPC 왕복 전송량 `11,264 B`(v1) → `5,888 B`(v2, **-47.7%**), `first_read_ok = 88/88`
  - 1비트 주소 글리치 차단, 동일 기종 중복 주소(`PING`) 검출, `ARB_LOST`, 손상 Write 재전송, `MODULE_CALL` 중 STOP(`SESSION_END` 정리 경고 0건), v1↔v2 양방향 폴백 검증 완료
- **RP2040 공식 UF2 3종 (ARM GCC 경고 0건, `400 kHz` 바이너리 확인)**:
  - `sofia-chaino-hana.uf2` (275,488 B) · `sofia-chaino-pico.uf2` (279,388 B) · `sofia-chaino-oled.uf2` (289,552 B)

---

## 9. PC 시뮬레이터 가상 I²C 버스 및 관련 소스

PC 시뮬레이터(`sim_chaino`, `sim_chaino_hana`, `sim_chaino_oled`)는 `--i2c-bus tcp://127.0.0.1:<port>` 옵션으로 Python `VirtualI2CBus`에 연결되며, 실제 RP2040과 동일한 v1/v2 프레임·CRC-16·상태 기계·재시도·중복 방지·임대/하트비트·텔레메트리(`ch_I2cStats`)·커스텀 모듈 RPC 코드를 그대로 실행한다.

| 역할 | 소스 파일 |
|---|---|
| 프로토콜 상수·프레임·OpCode 정의 | [chaino_proto.h](../sofia-host-chaino/hosts/chaino/firmware/chaino_proto.h) |
| Master RPC·패시브 프로브·Slave 서비스 루프 | [chaino_proto.c](../sofia-host-chaino/hosts/chaino/firmware/chaino_proto.c) |
| RP2040 I²C1 HAL·9-클럭 복구·Raw IRQ 메일박스 | [rp_hal_pico.c](../sofia-host-chaino/hosts/chaino/firmware/rp_hal_pico.c) |
| 보드 핀·주소·상수 정의 | [rp_hal.h](../sofia-host-chaino/hosts/chaino/firmware/rp_hal.h) |
| 마스터 세션·하트비트·원격 장치 호스트 바인딩 | [rp_host.c](../sofia-host-chaino/hosts/chaino/firmware/rp_host.c) |
| OLED Retained-Mode 상수 및 원격 래퍼 | [chaino_oled_engine.h](../sofia-host-chaino/hosts/chaino/firmware/chaino_oled_engine.h), [rp_host_oled.inc](../sofia-host-chaino/hosts/chaino/firmware/rp_host_oled.inc) |
| v0.6.0 커스텀 모듈 로더 및 Slave 서비스 VM | [rp_module.inc](../sofia-host-chaino/hosts/chaino/firmware/rp_module.inc), [rp_module_service.inc](../sofia-host-chaino/hosts/chaino/firmware/rp_module_service.inc) |
| 플랫폼 전체 설계 문서 | [chaino플랫폼.md](./chaino플랫폼.md) |
