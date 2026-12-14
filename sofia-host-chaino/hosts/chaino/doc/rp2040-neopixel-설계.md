# RP2040 호스트 `rp.led()` 제거 및 `rp.Neopixel` 상세 설계안 (확정 v1)

- 작성일: 2026-12-12
- 검증 이력: **Claude** (`!설계철학.md` · API 일관성 · 기본값 · 반영 모델 검토) + **Codex** (RP2040 PIO 5/5/9 파형 · SDK 1.5.1 기계어 · 리셋 래치 · VM 종료 순서 · SRAM 예산 검증)
- 대상 모듈: `import rp2040` (권장 별칭 `import rp2040 as rp`)

---

## 1. `rp.led()` 제거 및 보드 자원 정책

- **공개 API `rp.led(on)` 제거:** RP2040 보드마다 온보드 LED 구성이 상이(Pico GP25, Pico W CYW43, RP2040-Zero/YD-RP2040 등 온보드 NeoPixel)하므로 보드 종속 단일 함수 `rp.led()`를 제거합니다.
- **펌웨어 내부 상태 LED 유지:** `main.c`의 IDLE(800 ms) / SAFE(150 ms) / Flash 겹침(80 ms) 진단 점멸과 Pico W `CYW43` 초기화는 펌웨어 내부 기능으로 유지합니다.
- **공용 UF2 예약 핀 유지:** `RP_USER_GPIO_MASK = 0x1C7FFFFF` (`GP0..22`, `GP26..28`)을 유지해 단일 공용 `.uf2`에서 보드 내부 핀(`GP23/24/25/29`) 오조작을 방지합니다.
- **호환성:** `hostlist.txt`와 `host_api_hash`가 갱신되므로 펌웨어 업데이트 후 이전 자동 실행 슬롯은 재업로드가 필요합니다.

---

## 2. `rp.Neopixel` API 및 초기 기본값

### 2.1 모듈 상수 (기존 `OUT..IN_PULL_DOWN = 0..3`과 값 비겹침)
- `rp.GRB  = 10` *(기본값, 3바이트: WS2812B 등 대부분)*
- `rp.RGB  = 11` *(3바이트: WS2811 / 일부 온보드 NeoPixel)*
- `rp.GRBW = 12` *(4바이트: SK6812 RGBW)*
- `rp.RGBW = 13` *(4바이트: RGBW 스트립)*

### 2.2 생성자 및 기본값 (`set()` / `setBrightness()` 미호출 시)
```lua
rp.Neopixel(pin, count [, order])
```
- **시그니처:** `"ii|i"`
- `pin`: 허용 사용자 GPIO (`GP0..22`, `GP26..28`), 기존 `Pin`/`Adc`/`Pwm`/`Neopixel`과 소유권 충돌 시 오류.
- `count`: `1 .. 256` 정수 (필수).
- `order`: 생략/`nil` 시 **`rp.GRB`** (`10..13` 외 값은 오류).
- **초기 상태:**
  - 픽셀 버퍼: 모두 **`(0, 0, 0)`** (RGBW는 `(0, 0, 0, 0)`).
  - 밝기: **`1.0`** (숨은 스케일링 없음, `pixel`의 `alpha = 1`과 일치).
  - 생성 즉시 DIN을 LOW로 안정화하고 `300 us` 리셋 간격 확보 후 **소등 프레임 1회를 즉시 전송**하여 리셋·하드폴트 잔상을 제거합니다.

### 2.3 반영 모델 (안 A — 명시적 `show()` 배치 모델)
- MCU 호스트는 `pixel` 호스트와 별개이며, WS2812 시리얼 전송 특성상 여러 픽셀을 수정한 뒤 한 번에 반영해야 깜빡임(flicker)과 전송 지연을 막을 수 있습니다.
- `set()`, `fill()`, `setBrightness()`는 **버퍼만 갱신**하며, **`show()` 호출 시에만 PIO로 한 번에 전송**합니다.
  - 메서드 체이닝을 지원해 단발성 호출도 `np.fill(255, 0, 0).show()`, `np.setBrightness(0.2).show()`처럼 한 줄로 간결합니다.
  - 생성자(초기 소등)와 `close()`/`rp_host_reset()`(종료 소등)은 `show()` 호출 없이 즉시 소등 프레임을 전송합니다.

### 2.4 메서드 (8개)
| 메서드 | 시그니처 | 반환 | 규칙 |
|---|---|---|---|
| `set(index, r, g, b [, w])` | `"iiii\|i"` | `self` | 0-based `index` (`0..count-1`), 각 채널 `0..255` 정수. 3채널 모드에서 `w` 지정 시 오류, 4채널 모드에서 `w` 생략 시 `0`. 버퍼만 갱신 |
| `get(index)` | `"i"` | `list` | 원본 버퍼 `[r, g, b]` 또는 `[r, g, b, w]` 반환 (밝기 적용 전 원값) |
| `fill(r, g, b [, w])` | `"iii\|i"` | `self` | 모든 픽셀을 동일 색으로 설정 (`fill(0, 0, 0).show()`로 소등). 인자 검증을 먼저 수행해 오류 시 부분 변경 없음 |
| `setBrightness(ratio)` | `"n"` | `self` | `0.0 .. 1.0` (`±1e-9` 허용). 비파괴 스케일링(`(v * bright_u8 + 127) / 255`). 버퍼만 갱신 |
| `getBrightness()` | `""` | `num` | 현재 밝기 (`0.0 .. 1.0`, 기본값 `1.0`) |
| `getCount()` | `""` | `num` | 픽셀 수 (`1 .. 256`) |
| `show()` | `""` | `self` | 현재 버퍼에 밝기·색순서를 적용해 PIO로 즉시 전송 + 이전 프레임과 `300 us` LOW 래치 간격 보장 |
| `close()` | `""` | 없음 | 이전 프레임 래치 대기 → 전체 소등 프레임 전송 + 완료/300 us LOW 대기 → PIO SM·GPIO·슬롯·`self_ref` 반납 (멱등) |

---

## 3. RP2040 PIO 하드웨어 및 수명 안전성 설계

- **PIO 파형 (`5/5/9` @ 15.2 MHz, `hardware_pio`, `pioasm` 불필요):**
  - 4워드 기계어: `0x6821, 0x1423, 0x1400, 0xA442` (`side_set 1`, `wrap 0..3`, `shift_left`, `autopull`, `PIO_FIFO_JOIN_TX`).
  - `0` 비트: HIGH `329 ns` / LOW `921 ns`, `1` 비트: HIGH `658 ns` / LOW `592 ns` — WS2812B-V5/W(`T1L >= 580 ns`)와 SK6812 RGBW(`450..750 ns`) 규격을 모두 충족.
  - 전송 완료 보장: `TXEMPTY` 관측 후 OSR 최악 잔여 시간(`bpp == 4 ? 48 us : 38 us`) 대기 → `last_tx_end_us` 기록 → 다음 프레임/해제 시 `300 us` LOW 래치 보장.
- **정적 슬롯 풀 (`4 × 256 × 4 B = 4,096 B` `.bss`):**
  - 최대 동시 4 인스턴스(PIO0 4 SM, 프로그램 1회 로드 + refcount 공유).
  - VM 176 KB 풀을 침범하지 않으며, `sf_close(S)` 이후 호출되는 `rp_host_reset()`에서도 해제된 VM 포인터를 역참조하지 않고 정적 슬롯만으로 안전 소등·자원 반납을 1회만 수행합니다.
