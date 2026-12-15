# `chaino` 모듈 명세 (Chaino RP2040 v0.3.1)

`import chaino as ch` 로 불러와 **Chaino RP2040** 보드(`Chaino_Hana`, Raspberry Pi Pico)와 I²C 체인으로 연결된 확장 슬레이브 보드를 제어합니다.

---

## 1. 클래스 계층 구조

모든 Chaino 보드·확장 모듈 클래스는 공통 기반 클래스 **`chaino.Chaino`**를 상속합니다.

```text
chaino.Chaino(addr?)          공통 보드/노드 제어 (getAddr, setAddr, isLocal, who, getVersion, ping, tempC, close)
  └── chaino.Hana(addr?)      RP2040 기본 I/O 팩토리 (Pin, Adc, Pwm, Neopixel, Tone)
  └── (향후 확장 모듈 클래스들) Oled, Motor, Sensor 등 모두 chaino.Chaino 상속
```

- `addr`를 생략하거나 `0`을 주면 **로컬 보드(마스터)**를 가리킵니다.
- `0x08..0x77` 주소를 주면 **I²C1 체인(GP2 SDA, GP3 SCL)**에 연결된 원격 슬레이브 보드를 가리킵니다.
- 향후 추가되는 모듈 제어 클래스도 모두 `chaino.Chaino`를 상속하며 동일한 I²C 주소·세션·헬스체크 인터페이스를 공유합니다.

---

## 2. 모듈 전역 함수 및 상수

| 항목 | 설명 |
|---|---|
| `ch.sleep(ms)` | `ms`(0..86,400,000) 밀리초 대기. 대기 중 로컬 `Pin.onChange` 콜백과 STOP 요청을 처리함 |
| `ch.poll()` | 대기 없이 쌓인 로컬 `Pin.onChange` 콜백만 즉시 처리 |
| `ch.millis()` / `ch.micros()` | 부팅 이후 경과 시간(ms / µs) |
| `ch.memUsed()` | 현재 Sofia VM이 사용 중인 바이트 수 |
| `ch.note(name)` | 음이름 문자열을 주파수(Hz)로 변환. 영문 `'C1'..'B8'`(`#`/`b` 지원, 대문자 필수) 또는 한글 `'도'..'시'`(`#`/`b`·옥타브 선택, 기본 옥타브 4) |
| `ch.scan()` | I²C1 체인(`0x08..0x77`)을 스캔해 응답한 슬레이브 주소 리스트(예: `[0x40, 0x41]`) 반환 |
| `ch.OUT` (0), `ch.IN` (1), `ch.IN_PULL_UP` (2), `ch.IN_PULL_DOWN` (3) | GPIO 핀 모드 상수 |
| `ch.GRB` (10), `ch.RGB` (11), `ch.GRBW` (12), `ch.RGBW` (13) | NeoPixel 색순서 상수 |

---

## 3. `ch.Chaino` (공통 기반 클래스)

| 메서드 | 설명 |
|---|---|
| `ch.Chaino([addr])` | 보드/노드 핸들 생성 (`0` 또는 생략=로컬, `0x08..0x77`=원격). 원격 노드가 없으면 `scan()` 결과 힌트와 함께 오류 |
| `getAddr()` | 주소 반환 (`0`=로컬, `0x08..0x77`=원격 I²C 주소) |
| `isLocal()` | 로컬 보드면 `true`, 원격이면 `false` |
| `who()` | 보드/모듈 식별 문자열 (예: `'Chaino_Hana'`, `'Chaino_Pico'`) |
| `getVersion()` | 펌웨어 버전 문자열 (예: `'0.3.0'`) |
| `ping()` | 연결 확인 (`true`/`false`) |
| `tempC()` | RP2040 온칩 온도(°C) |
| `setAddr(newAddr)` | I²C 주소(`0x08..0x77`)를 Flash Config A/B에 저장 (**다음 리셋 시 적용**). 리셋 전까지는 현재 활성 주소가 유지되며, USB INFO의 `saved_addr`(TLV `0x07`)에 저장 예정 주소가 분리 표시됨. 원격 노드에 열린 장치가 있으면 오류 |
| `close()` | 보드 핸들 닫기 (v0.3.1 기준: 핸들만 닫으며 원격 세션 종료는 프로그램 종료·STOP 시 `SESSION_END`로 일괄 수행됨) |

---

## 4. `ch.Hana` (`chaino.Chaino` 상속)

`Chaino`의 모든 메서드를 상속하며, 아래 RP2040 장치 팩토리 메서드를 제공합니다.

### 4.1 `hana.Pin(pin [, mode [, initialOut]])`
- `mode` 기본값: `ch.IN`. `initialOut`은 `ch.OUT`일 때만 지정 가능.
- 메서드: `read()`, `write(bool)`, `toggle()`, `setMode(mode [, initOut])`, `getMode()`, `onChange([fn])`, `close()`.
- `onChange`는 로컬 보드(`addr == 0`)에서만 지원됩니다.

### 4.2 `hana.Adc(pin)`
- 허용 핀: `Chaino_Hana`는 **GP26..GP29 (ADC0..3)**, `Pico`는 **GP26..GP28 (ADC0..2)**.
- 메서드: `read()` (0.0..1.0 비율), `close()`.

### 4.3 `hana.Pwm(pin [, freq])`
- `freq` 기본값: `1000` Hz (범위 `8..1,000,000` Hz).
- 메서드: `setDuty(0..1)`, `getDuty()`, `setFreq(hz)`, `getFreq()`, `close()`.
- 같은 PWM 슬라이스(`slice = (pin >> 1) & 7`)의 다른 채널과 주파수를 공유합니다.

### 4.4 `hana.Neopixel(pin, count [, order])`
- **명시적 `show()` 방식**, 기본 밝기 **`1.0`**, 기본 색순서 **`ch.GRB`**.
- 생성 시 즉시 소등(0,0,0) 프레임 1회 전송. `close()` 및 프로그램 종료 시 자동 소등.
- 로컬 `1..256` LED, 원격 I²C 1단계 `1..8` LED 지원.
- 메서드: `set(idx, r, g, b [, w])`, `get(idx)`, `fill(r, g, b [, w])`, `setBrightness(0..1)`, `getBrightness()`, `getCount()`, `show()`, `close()`.

### 4.5 `hana.Tone(pin)`
- 해당 PWM 슬라이스 전체를 독점 점유합니다(같은 슬라이스의 다른 핀에 `Pwm`/`Tone`이 열려 있으면 오류).
- `play(hz [, ms])`: `hz`는 `20..20000` Hz. `ms` 생략 시 `stop()`까지 연속 재생, `ms == 0`은 오류, `1..86,400,000` ms 지정 시 하드웨어 알람으로 자동 정지(`sleep()`과 무관).
- `stop()`: GPIO를 먼저 LOW로 고정한 뒤 PWM 정지.
- `close()`: 알람 및 PWM 슬라이스 회수.

---

## 5. 보드 프로필 및 핀 맵

| 프로필 | SDK 보드 | 사용자 GPIO | ADC | M/S 스위치 | I²C1 체인 | 상태 표시 |
|---|---|---|---|---|---|---|
| `hana` | `waveshare_rp2040_zero` | GP0,1,4,5,6,7,14,15,16,26,27,28,29 | GP26..29 | GP8 (LOW=M, HIGH=S) | GP2(SDA), GP3(SCL) | GP16 NeoPixel (M=빨강, S=초록) |
| `pico` | `pico` | GP0,1,4..22,26..28 (GP2/3 I²C1 예약) | GP26..28 | 없음 (항상 Master) | GP2(SDA), GP3(SCL) | 온보드 LED |

- **원격 장치 `close()` 동작:** 원격 `Pin`/`Adc`/`Pwm`/`Neopixel`/`Tone`의 `close()`는 슬레이브의 응답을 확인한 뒤 객체를 닫습니다. 통신 오류가 발생하면 객체는 열린 상태로 유지되며 `close()`를 다시 호출할 수 있습니다. 슬레이브가 이미 재부팅되어 세션이 만료(`SESSION_EXPIRED`)된 경우에는 자원이 이미 해제되었으므로 정상 닫힘으로 처리됩니다.
- **자동 정리 범위와 한계:**
  - 정상 종료, 런타임 오류, `STOP`, IDE `Shift+F5`(표준 입력 `\u0003` 그레이스풀 중단), 재실행(`UPLOAD_BEGIN`)·`BOOTSEL` 진입 시 **로컬 출력 장치를 먼저 해제**한 뒤, STOP 플래그의 영향을 받지 않는 정리 전용 RPC로 원격 슬레이브에 `SESSION_END`를 전송합니다(노드당 최대 60 ms, 전체 300 ms 상한).
  - 마스터 하드폴트·전원 차단·USB 강제 분리 중에는 즉시 `SESSION_END`를 보내지 못할 수 있으나, **마스터가 다시 부팅할 때** `0x08..0x77`에 읽기 전용 패시브 프로브(64B Chaino v1 프레임·CRC-16 검증)를 수행해 **비-Chaino I²C 주변장치(EEPROM·OLED·센서 등)에는 단 1바이트도 쓰지 않고**, 확인된 Chaino 슬레이브 중 이전 세션 이력이 남은 보드에만 `SESSION_END(session=0)`를 보내 잔류 원격 출력을 초기화합니다.
  - v0.5.0부터 마스터와 슬레이브가 모두 지원하면 `SESSION_BEGIN` 요청과 응답의 플래그 비트 0으로 세션 만료를 활성화합니다. 같은 세션의 일반 RPC가 성공(`CH_RPC_OK`)하는 동안에는 별도 하트비트를 생략하고, 마지막 성공 통신 이후 약 500 ms가 지나 유휴 상태가 되면 마스터가 `HEARTBEAT`(0x08)를 전송합니다. 유효한 하트비트나 같은 세션의 성공한 RPC가 2초 동안 없으면 슬레이브가 장치를 정리합니다. 만료된 세션의 장치 명령은 거부되며 `PING` 성공만으로 세션이 자동 부활하지 않습니다. 새 세션에서 장치를 다시 여세요.
  - 안전 모드(`SAFE`, 황색 LED)에서 `STOP`을 보내도 `SAFE` 상태는 유지되며, 사용자가 유효한 `RUN`을 실행하거나 재부팅할 때 해제됩니다.
  - 구형 펌웨어와 연결하면 기존 `SESSION_END`와 부팅 시 정리 방식을 유지합니다. 마스터만 업데이트한 경우에도 슬레이브 자동 만료는 동작하지 않습니다.
  - 원격 장치 생성(`Pin`/`Adc`/`Pwm`/`Tone`/`Neopixel`) 시 슬레이브에서 열렸으나 응답만 유실된 경우, 해당 핀은 세션이 끝날 때(`SESSION_END`) 자동 회수됩니다.
- **슬레이브 모드(M/S = S):** USB 업로드는 거부되며, I²C1 슬레이브 서비스 루프가 마스터의 64바이트 바이너리 프로토콜 v1 요청을 처리합니다. 프로그램이 실행 중이거나 `RUN` 대기 중일 때는 USB 체인 스캔·주소 변경·슬롯 초기화·중복 `RUN`이 즉시 `BUSY`로 거절됩니다. USB 체인 스캔은 최대 32대까지 반환하며 초과 시 잘림 안내를 표시합니다(전체 스캔은 코드에서 `ch.scan()` 사용).
