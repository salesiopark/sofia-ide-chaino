# Chaino 호스트 (`import chaino`) 최종 설계서 (RP2040 전용 v1)

- 확정일: 2026-12-12
- 검토: `@claude` + `@codex` + `@agy`
- 대상 하드웨어: **RP2040 전용** (`hana` 프로필: `waveshare_rp2040_zero` 기반 Chaino_Hana v1 / `pico` 프로필: 일반 Pico)

## 1. 클래스 상속 계층 (`import chaino as ch`)

- **모듈 상수:** `OUT(0)`, `IN(1)`, `IN_PULL_UP(2)`, `IN_PULL_DOWN(3)`, `GRB(10)`, `RGB(11)`, `GRBW(12)`, `RGBW(13)`
- **모듈 함수:** `sleep(ms)`, `poll()`, `millis()`, `micros()`, `memUsed()`, `note(name)`, `scan()`
- **`ch.Chaino([addr])` (공통 기반 클래스):**
  - `addr` 생략/`0` = 로컬 마스터, `0x08..0x77` = I²C 체인 슬레이브.
  - 공통 메서드: `getAddr()`, `setAddr(newAddr)`, `isLocal()`, `who()`, `getVersion()`, `ping()`, `tempC()`, `close()`.
  - 향후 추가되는 모든 확장 모듈 클래스(`Oled`, `Motor`, `Sensor` 등)는 `parent = "chaino.Chaino"`를 상속합니다.
- **`ch.Hana([addr])` (`parent = "chaino.Chaino"`):**
  - RP2040 범용 I/O 팩토리: `Pin(pin [, mode [, value]])`, `Adc(pin)`, `Pwm(pin [, freq])`, `Neopixel(pin, count [, order])`, `Tone(pin)`.
  - 장치 객체 생성 시 첫 번째 인자로 `board` 객체를 명시 전달해 전역 대상 변수 없이 OOM/STOP 안전성을 보장합니다.

## 2. 보드 프로필 & Flash 배치

- **`hana` (`sofia-chaino-hana.uf2`):** 사용자 GPIO `0,1,4,5,6,7,14,15,16,26,27,28,29` (`0x3C01C0F3u`), ADC `GP26..29`, 예약 `GP2/3`(I²C1)·`GP8`(M/S 스위치), 상태 NeoPixel `GP16`(대기 시 마스터 빨강 / 슬레이브 초록).
- **`pico` (`sofia-chaino-pico.uf2`):** 사용자 GPIO `0..22, 26..28` (`0x1C7FFFFFu`), ADC `GP26..28`.
- **Flash 2 MiB:**
  - `0x000000..0x17DFFF`: 펌웨어
  - `0x17E000..0x17EFFF`: 설정 섹터 A (4 KiB, `RP_CFG_MAGIC`, `gen`, `i2c_addr`, CRC-32)
  - `0x17F000..0x17FFFF`: 설정 섹터 B (4 KiB, 전원 차단 이중화)
  - `0x180000..0x1BFFFF`: 프로그램 Slot A (256 KiB)
  - `0x1C0000..0x1FFFFF`: 프로그램 Slot B (256 KiB)

## 3. I²C 바이너리 프로토콜 v1 (`I2C1`, 기본 100 kHz)

- **고정 64바이트 프레임:** `[0xC1][ver=1][op][status][session_id:4][seq:4][len:1][flags:1][payload:48][crc16:2]` (little-endian, CRC-16/CCITT-FALSE `0x29B1`).
- **세션 기반 최대 1회 실행:** 슬레이브는 `{session_id, seq, 요청, 응답}` 캐시 유지. 중복 요청은 재실행 없이 캐시 응답 반환, 내용 불일치 시 `SEQ_CONFLICT`, 슬레이브 재부팅 시 세션 만료 반환.
- **타임아웃·복구:** 전체 마감 60 ms(100 kHz) / 20 ms(400 kHz), 요청 최대 3회, `BUSY` 재조회 1~2 ms, 장애 시 9클럭 오픈드레인 버스 복구 최대 1회(주소 NACK 제외).
- **공통 `chaino_dev` 계층:** 로컬 실행과 슬레이브 서비스 루프가 동일한 `chaino_dev_*` 함수를 실행합니다.


## v0.3.1 안정성 패치 반영 (BUG-01~08, N1~N9, D1~D2)
- **BUG-01 / N1 / N3:** `rp_host_reset_ex()`는 로컬 하드웨어(`chaino_dev_reset`)를 먼저 해제한 뒤, STOP 플래그를 무시하고 `rp_hal_delay_ms_raw()`를 사용하는 `chaino_master_rpc_cleanup()`으로 활성 원격 노드에 `SESSION_END`를 전송합니다(노드당 60 ms, 전체 300 ms). `run_slot()`은 정리 완료 후에 최종 `STATUS`를 송신하고 `g_rp_stop_flag`를 해제합니다.
- **BUG-02:** `sofia-ide/core/runcore.js`의 `Runner.stop()`은 호스트에 `stop: { stdinLine: '\u0003', waitMs: 3000 }`이 선언된 경우 먼저 stdin으로 `\u0003\n`을 전달해 `chaino.py`가 보드에 `PKT_STOP`을 보내고 정리 완료 후 종료하도록 기다린 뒤, 시간 초과 시에만 `killTree()`로 폴백합니다.
- **BUG-03:** `chaino_master_scan()`은 실제 기록 수(`<= max_nodes`)를 반환하고 전체 발견 수는 별도 출력 인자로 제공합니다. `ch.scan()`은 `chaino_master_scan_addrs()`(최대 112개)를 사용해 잘림을 방지합니다.
- **BUG-04:** VM 실행(`RP_STATE_RUNNING`) 중 Core 1은 `CHAIN_SCAN`/`CHAIN_SET_ADDR`/`ERASE_SLOT`에 즉시 `BUSY` NACK(0xFB)을 반환하며, `RP_PKT_RUN`은 ACK 전에 상태를 `RUNNING`으로 전환합니다.
- **BUG-05:** `chaino.py`는 패킷 생성 전 `target ∈ {0} ∪ [0x08..0x77]`, `new_addr ∈ [0x08..0x77]`을 검증하고, 펌웨어도 이중 검사합니다.
- **BUG-06:** `chaino_master_rpc()` 반환 코드를 6종으로 세분화하고, 원격 5개 장치의 `close()`는 `OK` 또는 `SESSION_EXPIRED`일 때만 닫힘 전환하며 통신 실패 시 객체를 열린 채 유지하고 재시도를 안내합니다.
- **BUG-07:** Pico 프로필 마스크를 `0x1C7FFFF3u`로 변경해 GP2/GP3을 I²C1 체인 전용으로 예약합니다.
- **BUG-08:** `INFO` TLV `0x06`은 부팅 중 실제 활성 주소(`active_addr`), `0x07`은 Flash Config A/B 저장 주소(`saved_addr`, `rp_cfg_save_addr()` 단일 소스 관리)를 분리 보고합니다.
- **N2 / D1 / D2:** 슬레이브는 `session_id == 0` 시스템 op에 중복 제거 캐시를 적용하지 않으며 장치 op(`>= 0x10`)는 `session_id == 0`을 거부합니다. `Chaino.close()`는 v0.3.1에서 핸들만 닫으며(v0.4에서 세션 분리 검토), 마스터 부팅 시 `chaino_master_cleanup_all_slaves()` 및 스캔은 먼저 64B 읽기 전용 패시브 프로브(매직 `0xC1`·버전·CRC-16 검증)로 Chaino v1 슬레이브를 판별한 뒤에만 쓰기를 수행해 비-Chaino I²C 주변장치의 레지스터/EEPROM 손상을 원천 방지합니다.
- **BUG-09~13 (2차 재검증 보완):**
  - **BUG-09 / BUG-10:** Core 1이 `RP_PKT_RUN` 수신 즉시 `g_run_pending = 1`과 `g_run_start_epoch = g_stop_epoch`를 원자적으로 기록해 `RUN` 직후 연속 도착한 `STOP`이 `run_slot()` 진입 시 유실되지 않으며, `RUN` 직후 도착한 `CHAIN_SET_ADDR`/`CHAIN_SCAN`/`ERASE_SLOT`/중복 `RUN`도 대기 시점부터 즉시 `BUSY` NACK(0xFB)으로 거절됩니다.
  - **BUG-11:** `monitor_until_idle()`은 요청 `seq`가 일치하는 `PKT_ACK(PKT_STOP)`과 최종 `STATUS`를 모두 확인하며, 누락/시간 초과/NACK 시 오류 메시지 출력 후 비정상 종료 코드(`1`)를 반환합니다. `sofia-ide`의 `runcore.js`/`renderer.js`는 그레이스풀 정지 실패 시 오류와 복구 안내를 출력 패널에 표시합니다.
  - **BUG-12:** `UPLOAD_BEGIN`은 실행 중/대기 중일 때만 정지 플래그를 올리고, `UPLOAD_BEGIN` 처리·실패·`UPLOAD_COMMIT`·`STOP` 취소 모든 경로에서 정지 플래그를 복원합니다. USB `RP_PKT_CHAIN_RESULT` 말미에 전체 발견 수를 포함해 32대 초과 시 CLI와 IDE 상태 모달에 잘림 안내를 표시합니다.
  - **BUG-13:** 슬레이브 `chaino_slave_poll()`은 장치 op(`>= 0x10`)의 활성 세션 유효성을 중복 캐시 조회보다 먼저 검사하며, `SESSION_BEGIN`/`SESSION_END`/`chaino_slave_reset_session()`에서 이전 세션 캐시를 즉시 무효화합니다.
  - **BUG-14:** 원격 슬레이브 `SESSION_END` 정리 실패 시 전용 오류 코드 `RP_ERR_CLEANUP(6)`을 전송하고, `chaino.py`는 마스터 VM 정지 성공과 원격 정리 실패를 구분하는 전용 종료 코드 `EXIT_CLEANUP_WARN(3)`을 반환합니다. `monitor_until_idle()`, 명시적 `client.stop()`, 재실행(`UPLOAD_BEGIN`) 및 IDE `Runner.stop()`(`partial: true`) / `renderer.js` 경로 모두에서 실패 노드 주소와 원격 출력 유지 가능성을 사용자에게 표시합니다.

## v0.5.0 실행 수명과 호환성

- 실기와 PC는 `rp_session.inc`의 명령 수신 및 INFO, `rp_command.inc`의 Core 0 명령 처리, `rp_runtime.inc`의 실행·정리 절차를 공유합니다. 각 플랫폼이 잠금, 입출력, 시간, 워치독을 제공합니다.
- `LOADING(6) → RUNNING(1) → STOPPING(7) → IDLE/OOM/ERROR` 순으로 진행합니다. 종료 중에는 새 RUN, 스캔, 주소 변경, 슬롯 삭제에 BUSY를 반환합니다. 최종 STATUS보다 앞서 표준 출력 큐를 비웁니다.
- 사용자 훅과 드라이버 훅은 각각 32개, 각 150 ms입니다. 이후 로컬 장치를 해제하고 원격 SESSION_END를 전송합니다. 오류 코드 6은 원격 정리 실패, 7은 종료 훅 실패나 시간 초과를 뜻합니다.
- Chaino 빌드에서만 `SF_LOOP_SERVICE`를 사용합니다. 반복 경계 256번마다 중단 요청을 확인하고, 약 1 ms 간격으로 OLED와 최대 4개의 GPIO 이벤트를 처리합니다. 재진입을 막기 위해 콜백 안이나 종료 훅에서는 새 GPIO 콜백을 호출하지 않습니다. 콜백이 VM 프레임 배열을 늘릴 수 있어 호출 뒤 실행 프레임을 다시 읽습니다.
- 하트비트는 Core 0에서 처리합니다. `SESSION_BEGIN`의 flags 비트 0을 양쪽에서 확인한 경우에만 500 ms 간격 하트비트와 2초 만료가 동작합니다. 하트비트는 장치 요청의 중복 제거 캐시를 덮어쓰지 않습니다.
- 확장 INFO의 TLV 0x08은 72바이트입니다. 앞 32바이트는 VM 사용량, 풀 최대 사용량, 최대 연속 여유 공간, GPIO·UART0·UART1 누락, 출력 누락 바이트, 전송 오류(각 LE32)입니다. 이어 두 코어의 스택 사용량(각 LE16), PWM·PIO1 마스크, 사용한 명령어 수, 종료 사유, GPIO 소유자 30개, 로컬·원격 경고 수(각 1바이트)를 보냅니다. 기존 HELLO의 응답 형식은 유지합니다.
- `chaino.onDeviceExit` 추가로 호스트 API 해시가 `0x6168239F`로 바뀌었습니다. 보드를 업데이트한 뒤 기존 소스를 다시 컴파일하고 업로드하세요.
