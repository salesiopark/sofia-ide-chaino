# Chaino 멀티모듈 재편 및 1.3" SPI OLED (`oled`) 설계서

> 작성: 2026-12-14 (`@agy`) · 검토 완료: `@codex` (`#221` 보완사항 전부 반영)  
> 기준 저장소: `sofia-ide-chaino/sofia-host-chaino/hosts/chaino/`

---

## 1. 확정 요구사항

1. **`chaino` 호스트 내부 멀티모듈 분리**
   - `chaino`: 공통 체인 코어 (`Chaino` 베이스 클래스 + `scan`, `sleep`, `millis`, `micros`, `poll`, `memUsed`, `note`)
   - `rpp`: RP2040 / RP2350 MCU 칩 레벨 제어 (`Rp2040`, `Rp2350`, `Pin`, `Adc`, `Pwm`, `Neopixel`, `Tone`, GPIO/NeoPixel 상수)
   - `hana`: Chaino Hana 보드 모듈 (`Hana` 클래스 + 초보자 편의 상수 별칭)
   - `oled`: 1.3" SPI OLED 모듈 (`Oled`, `Display`, `Shape`, `Rect`, `Circle`, `RoundRect`, `Polygon`, `Line`, `Text`, `DotMap`, `Group`)
2. **OLED 렌더링 모델**
   - `sofia-host-pixel`([pixel모듈-명세.md](../../../../../sofia-host-pixel/docs/pixel%EB%AA%A8%EB%93%88-%EB%AA%85%EC%84%B8.md))과 동일한 **Retained-Mode(Display 객체 유지)** API.
   - OLED 모듈 펌웨어 내부에서 **고정 FPS(기본 30 FPS, `1..60` 설정)**로 자동 갱신 (`clear()`/`show()` 수동 루프 불필요).
   - 공통 부모 클래스 이름: **`oled.Display`** (`isObj(o, oled.Display)` 가능, 직접 생성은 런타임 오류).
3. **1.3" SPI OLED 하드웨어 사양 (확정 핀맵)**
   - 컨트롤러: **SH1106** (`128×64`, 내부 RAM 132열 → `col_offset = 2`). 빌드 옵션 `CH_OLED_SSD1306=1`로 `col_offset = 0` 전환 지원.
   - RP2040 SPI0 고정 핀 (기존 `GP2/3` I²C1, `GP8` M/S 스위치, `GP16` 상태 NeoPixel과 충돌 없음):
     - `SCK = GP6`, `MOSI = GP7`, `CS = GP5`, `DC = GP4`, `RST = GP14`
     - **SPI 클록 기본값: 4 MHz** (SH1106 데이터시트 `VDD1=2.4~3.5V` 규격 최소 주기 250ns 준수; 128B 페이지 ~256µs, 전체 1024B ~2.05ms로 30/60FPS 충분).
   - **전용 보드 프로필(`CH_BOARD_OLED`)**: `rp_hal.h`에 `CH_BOARD_HANA` / `CH_BOARD_OLED` / `CH_BOARD_PICO` 3분기 명시. `who() = "Chaino_Oled"`, `CH_HAS_MS_SWITCH = 1`, `GP4~7`·`GP14`는 일반 GPIO/PWM/Tone 점유 금지 예약. 대기 화면에 실제 활성 I²C 주소(Flash 저장값 또는 기본값 `0x40`) 표시.

---

## 2. 멀티모듈 아키텍처 및 SofiaScript 바인딩 규칙

### 2.1 클래스 상속 및 C 데이터 레이아웃

SofiaScript C API([sofia.h](../../../../../sofia-script/2-c/include/sofia.h#L103-L106))는 한 호스트에 다수 `sf_module` 등록과 모듈 간 상속(`parent = "chaino.Chaino"`, `parent = "rpp.Rp2040"`)을 지원한다. 단, `sf_api.c` 규칙상 **자식 클래스의 `datasize`는 `0`(부모 크기 유지)이거나 부모 `datasize` 이상이어야 하며, 선두 필드는 부모 C struct와 동일**해야 한다.

```text
chaino.Chaino              (C data: ch_BoardData { magic, state, addr, board_kind, session_seq })
 ├── rpp.Rp2040            (datasize=0, parent="chaino.Chaino")
 │    └── hana.Hana        (datasize=0, parent="rpp.Rp2040")
 ├── rpp.Rp2350            (datasize=0, parent="chaino.Chaino") -- Phase 1: 클래스/API 등록, RP2040 로컬은 미지원 오류; 실제 RP2350 HAL은 별도 단계
 └── oled.Oled             (datasize=0, parent="chaino.Chaino", 보드별 OLED 객체 레지스트리 인덱스 보유)

rpp.Pin / Adc / Pwm / Neopixel / Tone   (parent=NULL, 독립 장치 C data; extract_board_arg에서 board_kind GPIO 기능 검증)

oled.Display               (C data: ch_OledObjData { magic, state, addr, handle_u32, board_slot, kind, self_ref, board_ref })
 ├── oled.Shape            (datasize=0, parent="oled.Display")
 │    ├── oled.Rect        (datasize=0, parent="oled.Shape")
 │    ├── oled.Circle      (datasize=0, parent="oled.Shape")
 │    ├── oled.RoundRect   (datasize=0, parent="oled.Shape")
 │    ├── oled.Polygon     (datasize=0, parent="oled.Shape")
 │    └── oled.Line        (datasize=0, parent="oled.Shape")
 ├── oled.Text             (datasize=0, parent="oled.Display")
 ├── oled.DotMap           (datasize=0, parent="oled.Display")
 └── oled.Group            (datasize=0, parent="oled.Display"; 자식 참조·부모 링크는 보드별 정적 객체 레지스트리에서 관리)
```

### 2.2 `hostlist.txt` 단일화 및 버퍼 한도

- 모든 Chaino 보드 펌웨어(`Chaino_Hana`, `Chaino_Pico`/`Rp2040`, `Chaino_Oled`, 추후 `Chaino_Rp2350`)가 **동일한 `rp_regs.h`를 공유하여 같은 `hostlist.txt`와 같은 `host_api_hash`**를 유지한다.
- **`RP_HOSTLIST_CAP` 공통 상수화 (`rp_host.h`에 `8192u` 정의)**: `main.c`와 `sim_rp2040.c` 양쪽의 4096B 상수를 모두 제거하고 `rp_host.h` 단일 상수를 참조한다. (`RP_PKT_HOSTLIST_CHUNK`의 `offset_u16`/`total_u16`은 최대 65535B까지 지원하므로 USB COBS 프로토콜 변경 불필요; 기존 `.sfc`/Flash 슬롯은 `host_api_hash` 변경으로 재컴파일 필요.)
- **로컬 하드웨어 없는 보드에서의 동작**:
  - `Hana` 마스터에서 `oled.Oled(0x41)` 호출 → I²C 원격 RPC 클라이언트 경로로 슬레이브 `Chaino_Oled` 제어.
  - `Hana` 마스터에서 `oled.Oled()`(인자 없음 = 로컬) 호출 → `"this board has no local OLED hardware; pass an I2C address like oled.Oled(0x41)"` 오류.
  - `Chaino_Oled` 보드에서 `oled.Oled()`(로컬) 호출 → 로컬 SPI0 OLED 엔진 직접 제어.
  - `Rp2040` 보드에서 `rpp.Rp2350()`(로컬) 호출 → 로컬 칩 불일치 오류 (원격 주소 지정 시 원격 `who()` 확인).

### 2.3 모듈별 공개 심볼 요약

#### `module chaino`
- 함수: `sleep(s)`, `poll()`, `millis()`, `micros()`, `memUsed()`, `note(s)`, `scan()`
- 클래스: `Chaino([addr])` — `getAddr()`, `setAddr(addr)`, `isLocal()`, `who()`, `getVersion()`, `ping()`, `tempC()`, `close()`

#### `module rpp`
- 상수: `OUT`, `IN`, `IN_PULL_UP`, `IN_PULL_DOWN`, `GRB`, `RGB`, `GRBW`, `RGBW`
- 클래스:
  - `Rp2040([addr])` (parent `chaino.Chaino`): `Pin(pin [, mode, init])`, `Adc(pin)`, `Pwm(pin [, freq])`, `Neopixel(pin, count [, order])`, `Tone(pin)`
  - `Rp2350([addr])` (parent `chaino.Chaino`): 1단계는 RP2040과 동일한 5종 팩토리 + RP2350 핀 범위 검증(`0..29` Pico2 / `0..47` 확장 대비), 2단계에 RP2350 전용 확장
  - `Pin(board, ...)`, `Adc(board, ...)`, `Pwm(board, ...)`, `Neopixel(board, ...)`, `Tone(board, ...)` — 기존 `chaino.*` 장치 메서드를 그대로 이관. (`extract_board_arg`는 `chaino.Chaino` 계열 보드 인스턴스인지 확인하되 `Oled` 보드 등 GPIO 비지원 보드에 대한 방어 검증 추가.)

#### `module hana`
- 상수 별칭: `OUT`, `IN`, `IN_PULL_UP`, `IN_PULL_DOWN`, `GRB`, `RGB`, `GRBW`, `RGBW` (초보자가 `import hana`만으로 GPIO/NeoPixel 사용 가능)
- 클래스:
  - `Hana([addr])` (parent `rpp.Rp2040`): `Rp2040` 팩토리 전부 상속, 추후 Hana 전용 보드 상수/편의 메서드(`LED_PIN` 등) 확장.

#### `module oled`
- 상수: `ON = 1`, `OFF = 0` (편의용; 실제 색 인자는 `1`/`0`/`true`/`false`/`nil` 모두 수용)
- 클래스 **`Oled([addr])`** (parent `chaino.Chaino`):
  - 화면 정보: `width()` → `128`, `height()` → `64`
  - FPS/트랜잭션: `setFps(fps)` (`0..60`, 기본 `30`; `0`=수동), `getFps()`, `freeze(on)` (다수 객체 일괄 수정 중 찢어짐 방지), `flush()` (즉시 1프레임 렌더)
  - 화면 설정: `setBg(c)`, `getBg()`, `setContrast(v)` (`0..1`), `setInvert(on)`, `setRotation(deg)` (`0|180`), `setPower(on)`
  - 객체 관리: `clear()` (등록된 모든 Display 객체 제거), `getCount()`
  - 팩토리: `Rect(w, h [, color])`, `Circle(r [, color])`, `RoundRect(w, h [, color])`, `Polygon(r, sides [, color])`, `Shape(points [, color])`, `Line(x1, y1, x2, y2 [, color])`, `Text(s [, color])`, `DotMap(w_or_rows [, h])`, `Group()`
- 클래스 **`Display`** (직접 생성 시 오류 `"oled.Display cannot be instantiated directly"`, 모든 setter는 `self` 반환):
  - 위치: `setX(x)`, `getX()`, `setY(y)`, `getY()`, `setXY(x, y)` (기본 화면 가운데 `(64, 32)`, 그룹 내 `(0, 0)`)
  - 기준점: `setAnchor(ax, ay)`, `setAnchorX(ax)`, `getAnchorX()`, `setAnchorY(ay)`, `getAnchorY()` (기본 `(0.5, 0.5)`)
  - 변환: `setRot(deg)`, `getRot()`, `setScale(s)`, `setScaleX(sx)`, `getScaleX()`, `setScaleY(sy)`, `getScaleY()`
  - 표시/순서/제거: `hide()`, `show()`, `isShown()`, `toFront()`, `toBack()`, `remove()`
  - 내장 자동 움직임(펌웨어 FPS 틱 실행): `setDx(v)`, `getDx()`, `setDy(v)`, `getDy()`, `setDrot(v)`, `getDrot()`, `stopMove()`, `blink(secs [, count])`, `stopBlink()`
- 클래스 **`Shape(oled, points [, color])`** (parent `oled.Display`):
  - 공통: `setColor(c)`, `getColor()`, `setLineColor(c)`, `getLineColor()`, `setLineWidth(w)` (`1..8`, 안쪽 테두리), `getLineWidth()`, `getWidth()`, `getHeight()`
  - 커스텀 `Shape`: `setPoints(points)` (3~12개 `{{x, y}, ...}`), `getPoints()` (파생 도형인 `Rect`/`Circle`/`RoundRect`/`Polygon`/`Line`에서는 `pixel`과 동일하게 오류)
  - **`Rect(oled, w, h [, color])`**: `setWidth(w)`, `setHeight(h)`
  - **`Circle(oled, r [, color])`**: `setRadius(r)`, `getRadius()`
  - **`RoundRect(oled, w, h [, color])`**: `setWidth(w)`, `setHeight(h)`, `setCornerRadius(r)`, `getCornerRadius()`
  - **`Polygon(oled, r, sides [, color])`**: `setRadius(r)`, `getRadius()`, `setSides(n)` (`3..12`), `getSides()`
  - **`Line(oled, x1, y1, x2, y2 [, color])`**: `setFrom(x1, y1)`, `setTo(x2, y2)` (색은 `setColor` 또는 `setLineColor`, 두께는 `setLineWidth`)
- 클래스 **`Text(oled, s [, color])`** (parent `oled.Display`):
  - `setText(s)`, `getText()`, `setColor(c)`, `getColor()`, `setFont(name [, size])`, `getFont()`, `setFontSize(n)`, `getFontSize()`, `setWidth([w])`, `setLineSpacing(n)`, `getLineSpacing()`, `getWidth()`, `getHeight()`
  - 1단계 내장 글꼴: `'basic'` (5×7 ASCII, 6×8 칸, 배수 확대 지원). 2단계: `'galmuri'` (12×12 완성형 한글, Flash ~42KB).
- 클래스 **`DotMap(oled, w_or_rows [, h])`** (parent `oled.Display`):
  - 최대 크기: `1..32 × 1..32` (2bpp 저장: `00=투명(nil)`, `01=검정(0)`, `10=흰색(1)` → 최대 256B/객체)
  - `point(x, y, c)`, `getPoint(x, y)`, `clear([c])`, `getWidth()`, `getHeight()`
- 클래스 **`Group(oled)`** (parent `oled.Display`):
  - `add(obj, ...)` (추가 시 그룹 로컬 `(0, 0)`으로 이동 — `pixel` 규칙), `clear()`, `getChild(k)` (0부터), `getNumChildren()`
  - 순환 참조(자기 자신 또는 조상 그룹 추가) 금지, 다른 `Oled` 보드의 객체 추가 금지.

> **색 규칙 요약**: `color` 인자는 `1`/`true`(흰색), `0`/`false`(검정), `nil`(채우지 않음/투명)을 받는다. 생성자에서 생략 시 기본값은 `1`(흰색). `getColor()`/`getLineColor()`/`getPoint()`는 `1`, `0`, `nil`을 반환한다.

---

## 3. 펌웨어 내부 고정 FPS 엔진 (`chaino_oled_engine.c`)

### 3.1 동시성·코어 배치 (기존 `main.c` 아키텍처 정합성)

현재 `main.c`에서 **Core 1은 TinyUSB CDC + COBS + 즉시 `STOP` + Watchdog 전용**이므로 Core 1에 SPI 블로킹 렌더링을 넣지 않는다.

- **슬레이브 모드 (`Chaino_Oled`, 주 사용 시나리오)**:
  - `rp_hal_pico.c`의 I²C 수신부는 64B 단일 메일박스이고 `chaino_slave_poll()`은 수신이 없으면 즉시 반환한다. 따라서 **매 Core 0 메인 루프 반복마다** `chaino_slave_poll()` → `chaino_oled_service(rp_hal_micros())`를 무조건 호출해 무통신 상태에서도 `dx`/`dy`/`drot`/`blink` 애니메이션이 멈추지 않도록 보장한다.
  - SPI 전송(4 MHz, 페이지당 ~256µs)은 **페이지 1개씩 나누어** 전송하며, 페이지 사이에 I²C 요청이 도착하면 I²C 응답을 최우선 처리한다.
  - 누적 경과 시간 기반으로 프레임을 진행하되 과도한 catch-up(최대 2~3틱 제한)을 방지하고, `freeze(false)` 시 시간 기준을 재설정해 위치 급변을 막는다.
- **로컬 마스터 모드 (`Chaino_Oled` 보드에서 직접 `oled.Oled()` 실행)**:
  - Core 0이 Sofia VM을 실행하므로 `chaino.sleep()` / `chaino.poll()` / `rp_hal_sleep_ms()` 및 OLED API 호출 지점에서 `chaino_oled_service(now_us)`를 호출한다.
  - 장시간 계산 루프에서도 고정 FPS가 필요할 경우를 대비해 `SF_STOPCHECK`와 별도로 선택적 경량 서비스 훅을 고려한다(Core 1은 기존 USB/STOP/Watchdog 전용 유지).

### 3.2 정적 메모리 풀 & 예산 (동적 할당 0회)

| 리소스 | 수량/크기 | SRAM | 비고 |
|---|---|---:|---|
| `ch_OledObj` 슬롯 풀 | 48개 × ~96 B | 4,608 B | **32비트 세대 핸들** `(gen24 << 8) \| slot` (256회 재사용 충돌 방지) |
| `Text` 문자열 버퍼 풀 | 16슬롯 × 64 B | 1,024 B | UTF-8 63바이트 + NUL |
| `Shape` 꼭짓점 풀 | 16슬롯 × 12점 × 4 B | 768 B | `int16_t x, y` |
| `DotMap` 픽셀 풀 | 8슬롯 × 256 B | 2,048 B | 최대 32×32 × 2bpp |
| 프레임버퍼 2장 (`curr`/`prev`) | 2 × 1,024 B | 2,048 B | 페이지 차분(`memcmp`) 비교용 |
| 그리기 순서 / 임시 버퍼 | ~512 B | 512 B | `draw_order[48]` 등 |
| **합계** | | **~11.0 KB** | RP2040 264 KB SRAM의 ~4.2% |

- **주의**: `main.c`의 VM 풀(`RP_VM_POOL_BYTES = 176 KB`)은 `Chaino_Hana`/`Chaino_Pico` 마스터 펌웨어에 그대로 유지하고, OLED 정적 풀(~11 KB)은 **`CH_BOARD_OLED=1` 빌드(또는 시뮬레이터)에만 컴파일**하여 일반 `Hana`/`Pico` 보드의 SRAM을 소모하지 않는다!

### 3.3 고정 FPS 렌더 파이프라인

1. `fps == 0` 또는 `frozen == true`이면 자동 틱 스킵.
2. `dt = 1.0f / fps`로 모든 활성 객체의 `dx`, `dy`, `drot`, `blink` 타이머 갱신 (변화가 생기면 `dirty = true`).
3. `dirty == false`이면 **SPI 전송 0바이트**.
4. `dirty == true`이면:
   - `fb_curr`를 `bg ? 0xFF : 0x00`으로 초기화.
   - 최상위 목록(`parent == NONE`)부터 그리기 순서대로 순회 (`Group`이면 부모 변환 합성 후 자식 재귀 순회, 최대 깊이 4 제한).
   - `hide()`이거나 `blink` 소등 구간인 객체(및 그 자식)는 스킵.
   - `fb_curr[page]`와 `fb_prev[page]`를 8페이지(0..7) 각각 비교해 달라진 페이지만 SH1106/SSD1306으로 SPI 전송 후 `fb_prev` 갱신.
   - `dirty = false`.

### 3.4 객체 수명(`sf_ref`) 및 세션 종료 / `STOP` / `close()` 안전성

- **보드별 정적 객체 레지스트리**: 마스터 VM 측에서 보드 슬롯별 48개 엔트리 테이블로 `handle_u32 → self_ref`와 `parent_idx / next_sibling / first_child` 링크를 일괄 관리한다.
  - `remove()`, `Group.clear()`, `Oled.clear()`, `Oled.close()` 호출 시 즉시 레지스트리에서 분리하고 명시적으로 `sf_unref()` 실행(GC 누수 방지, 중복 호출 안전).
  - `datafree` 콜백은 `sf_unref()`만 수행하며, `main.c`에서 `sf_close(S)` 이후 호출되는 `rp_host_reset_ex()`는 VM 참조를 절대 건드리지 않고 정적 테이블과 하드웨어/원격 세션만 정리한다.
- **`Oled.close()` 재정의**: 부모 `ch_board_close()`를 그대로 쓰지 않고, 소속 객체 일괄 무효화 + 로컬/원격 `CH_OP_OLED_CLOSE` 전송 후 보드 상태를 `CLOSED`로 전환한다.
- **슬레이브 정리 훅 일괄 연결**: `SESSION_BEGIN`, `SESSION_END`, `chaino_slave_reset_session()`, 슬레이브 USB `RP_PKT_STOP` 핸들러 모두에 `chaino_oled_reset()`을 연결해 화면·풀을 즉시 초기 상태(`Chaino_Oled 0xXX`, `fps=30`, `frozen=false`)로 복구한다.

---

## 4. Chaino I²C v1 바이너리 프로토콜 확장 (`0x60..0x6C`)

기존 [chaino_proto.h](file:///C:/Users/jhpar/OneDrive%20-%20%EB%AA%A9%ED%8F%AC%EB%8C%80%ED%95%99%EA%B5%90/Y-dev/game-dev/Sofia/sofia-ide-chaino/sofia-host-chaino/hosts/chaino/firmware/chaino_proto.h)의 64바이트 고정 프레임(최대 페이로드 48바이트, CRC-16, 세션+seq 중복방지)을 그대로 사용한다.

| OP | 이름 | 요청 페이로드 (≤48B) | 응답 페이로드 |
|---|---|---|---|
| `0x60` | `CH_OP_OLED_OPEN` | `(0B)` | `w_u16, h_u16, max_objs_u8, fps_u8, flags_u8` |
| `0x61` | `CH_OP_OLED_CLOSE` | `(0B)` | `(0B)` |
| `0x62` | `CH_OP_OLED_CONFIG` | `mask_u8, fps_u8, bg_u8, contrast_u8, flags_u8` (bit0:inv, bit1:rot180, bit2:pwr, bit3:freeze) | 현재 설정 5B 반환 |
| `0x63` | `CH_OP_OLED_CLEAR` | `(0B)` | `(0B)` |
| `0x64` | `CH_OP_OLED_FLUSH` | `(0B)` | `(0B)` |
| `0x65` | `CH_OP_OLED_OBJ_NEW` | `kind_u8, color_u8, p0_i16..p3_i16` (10B) | `handle_u32` (4B) |
| `0x66` | `CH_OP_OLED_OBJ_REMOVE` | `handle_u32` (4B) | `(0B)` |
| `0x67` | `CH_OP_OLED_OBJ_XFORM` | `handle_u32, mask_u8, rsv_u8` + `float32[7]` (`x,y,ax,ay,rot,sx,sy` = 34B) | `(0B)` |
| `0x68` | `CH_OP_OLED_OBJ_STYLE` | `handle_u32, mask_u16` + `fill_u8, line_u8, line_w_u8, flags_u8(show/hide/front/back), font_id_u8, font_scale_u8, line_sp_i8, rsv_u8, p0_i16..p3_i16` (22B) | `(0B)` |
| `0x69` | `CH_OP_OLED_OBJ_MOTION` | `handle_u32, mask_u8, rsv_u8` + `float32 dx, dy, drot, blink_secs` + `uint32 blink_cnt` (26B) | `(0B)` |
| `0x6A` | `CH_OP_OLED_OBJ_DATA` | `handle_u32, tx_id_u8, subop_u8, flags_u8, offset_u16, len_u8, data[<=38]` (임시 스테이징 버퍼에 조립, 마지막 청크에서 원자적 커밋) | `(0B)` |
| `0x6B` | `CH_OP_OLED_OBJ_GET` | `handle_u32, query_u8` (`0=xform`, `1=geom`, `2=motion`, `3=dotpoint`, `4=text_chunk`, `5=points_chunk`) + `arg0_i16, arg1_i16` (9B) | 요청 그룹의 최신 상태 반환 |
| `0x6C` | `CH_OP_OLED_GROUP_OP` | `group_h_u32, subop_u8` (`0=add, 1=clear`), `child_h_u32` (9B) | `(0B)` |

> **설계 검증 포인트**:
> - `chaino_proto.c` 응답 검증에 `resp.op == req.op` 및 OP별 최소 응답 길이 검사를 추가한다.
> - `CH_OP_OLED_OBJ_NEW`는 멱등하지 않으므로 동일 `(session_id, seq)` 즉시 재시도만 허용하고 새 `seq`로 무조건 재생성하지 않는다.
> - `CH_OP_OLED_OBJ_DATA` 분할 전송(`Text` 최대 63B, `Shape` 12꼭짓점 48B, `DotMap` 최대 256B)은 슬레이브 임시 스테이징 버퍼에서 `tx_id`로 조립하고 마지막 청크(`flags bit0 == 0`)에서만 원자적으로 대상 객체에 반영한다(중단 시 기존 데이터 유지).
> - `Group.getChild(k)` / `Group.getNumChildren()`은 마스터 측 보드별 정적 객체 레지스트리에서 `self_ref`와 자식 링크를 직접 조회한다.

---

## 5. 단계별 구현 계획

1. **Phase 1 — 멀티모듈 기반 리팩터링 (`chaino`, `rpp`, `hana`)**
   - `rp_regs.h`, `rp_host.c`, `hostlist_gen.c`, `main.c`(`RP_HOSTLIST_CAP=8192`) 개편.
   - `hostlist.txt` 재생성, 기존 `tests.py` 및 시뮬레이터(`sim_rp2040.c`) 멀티모듈 통과 확인.
   - `sofia-ide-chaino`의 예제·API 매뉴얼·자동완성을 `chaino`/`rpp`/`hana` 기준으로 갱신.
2. **Phase 2 — `oled` 모듈 구현 (엔진 + 프로토콜 + Sofia 바인딩 + 시뮬레이터)**
   - `chaino_oled_engine.h/.c` (128×64 1bpp 래스터라이저, SH1106/SSD1306 페이지 차분, 고정 FPS, 5×7 ASCII 폰트).
   - `chaino_oled_spi.c` (RP2040 SPI0 드라이버) & 시뮬레이터 가상 OLED(프레임버퍼 CRC/덤프 검증).
   - `chaino_proto.h/.c` (`0x60..0x6C` 마스터 RPC + 슬레이브 디스패처) & `rp_host_oled.c` (Sofia `oled.*` 바인딩).
   - 단위/통합 테스트 추가 (도형 래스터라이즈, `dx/dy` 자동 이동, `Group` 변환·순환 방지, `remove()` 세대 핸들, `SESSION_END` 정리, I²C 재전송 멱등성).
3. **Phase 3 — `Chaino_Oled` 펌웨어 빌드 및 IDE 통합**
   - `CMakeLists.txt`에 `CH_BOARD_OLED` 프로파일 추가 (`sofia-chaino-oled.uf2` 출력, `who() = "Chaino_Oled"`).
   - `sofia-ide-chaino`에 `Oled` 예제(바운싱 볼, 도형 데모, 텍스트/시계, DotMap 스프라이트) 및 `Oled` API 매뉴얼, 펌웨어 플래싱 항목 추가.
