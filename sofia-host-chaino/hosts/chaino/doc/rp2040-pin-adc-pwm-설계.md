# RP2040 호스트 `Pin`, `Adc`, `Pwm` 상세 설계안 (최종 확정 v3)

- 최종 개정: 2026-12-11
- 검증 이력:
  - 1차 검증(v1→v2): **Codex (`gpt-6.2-astra:high`)** + **Claude (`opus:high`)** — RP2040 하드웨어/Pico SDK 1.5.1/VM 안전성 검증
  - 2차 검증(v2→v3): **Codex (`gpt-6.2-astra:high`)** + **Claude (`opus:high`)** — [sofia-script/!설계철학.md](../../../sofia-script/!설계철학.md)·[pixel/규격.md](https://github.com/salesiopark/sofia-host-pixel/blob/main/규격.md)·[sofia.h](../../../sofia-script/2-c/include/sofia.h) 대조 검증 완료
- 대상 모듈: `import rp2040` (권장 별칭 `import rp2040 as rp`)
- 1차 구현 범위: **`rp.Pin`**, **`rp.Adc`**, **`rp.Pwm`** 3개 클래스 + 모듈 함수 7개·상수 4개 (`I2c`/`Spi`/`Uart`/`Timer`는 2차로 분리하며 1차 등록표에서 제외)

---

## 0. SofiaScript 설계철학(`!설계철학.md`) 정합 원칙

1. **한 가지 일에는 한 가지 방법** (`!설계철학.md` 1장):
   - `Pin.high()`/`low()` 제거 → `p.write(true)`/`p.write(false)` 하나로 통일.
   - `Pin.onRise()`/`onFall()` 제거 → `p.onChange(fn)` 하나로 통합.
   - `Pwm.stop()` 제거 → `pwm.setDuty(0)` 하나로 통일(핀·슬라이스 점유는 유지, 반납은 `close()`).
   - **유지 근거(4.2장 "손으로 쓰면 틀리기 쉽거나 뜻이 훨씬 분명한 것")**:
     - `Pin.toggle()`: `read()`는 실제 패드 전압을, `toggle()`은 출력 래치(`gpio_get_out_level`)를 읽므로 외부 부하가 걸린 핀에서 `write(not read())`와 동작이 다름.
     - `Pin(pin, rp.OUT, true)` / `setMode(rp.OUT, true)`: 초기 `value` 없이는 active-low(릴레이·CS·RESET) 핀에서 반드시 LOW 글리치 펄스가 발생하므로 `OUT` 전용 초기값을 허용.
     - `Pin.getMode()`: `pixel`의 "mutable setter마다 getter" 관례와 일치.
     - `rp.poll()`: `rp.sleep(0)`과 내부 처리는 같으나 "대기 없이 보류 이벤트 처리"라는 의도가 이름만으로 분명해 유지.
     - `rp.micros()`: `millis()`로부터 마이크로초 정밀도를 복원할 수 없어 유지.
2. **자동 형 변환·숨은 동작 금지** (`!설계철학.md` 1장, 4.2장):
   - `Pin.write(on)`, `Pin` 초기 `value`, `rp.led(on)`은 **`bool`만 허용**(`"b"`, `0`/`1` 자동 변환 없음).
   - `rp.Pwm(pin [, freq])`에서 `freq` 생략 시 **항상 `1000` Hz**(다른 핀의 슬라이스 주파수를 암묵 상속하지 않음; 충돌 시 상대 핀과 주파수를 포함한 친절한 오류로 안내).
   - **결정적 객체 수명(`pixel` dobj/Timer와 동일)**: `ACTIVE` 상태의 모든 `Pin`/`Adc`/`Pwm` 객체는 `init`부터 `close()`(또는 프로그램 종료)까지 호스트가 `self_ref`로 붙잡아, GC 시점에 따라 출력이 꺼지거나 소유권 오류가 갈리는 숨은 동작을 원천 제거.
3. **한두 줄로 쓸 수 있는 것은 빼고 문서에 대체식을 적는다** (`!설계철학.md` 4.2장):
   - `Adc.readRaw()` → `math.round(a.read() * 4095)` (`double` 53비트 가수부로 12비트 정수 무손실 복원)
   - `Adc.readVolt()` → `a.read() * 4095 * 3.3 / 4096` (간편식 `a.read() * 3.3`과 최대 오차 약 0.8 mV)
   - `Adc.readAvg(n)` → Sofia `for` 루프(§1.2 참조)
   - `Pwm.setPulseUs(us)` → `srv.setDuty(us * srv.getFreq() / 1000000)`
   - 버튼 디바운스 → `rp.millis()` 2줄 패턴(§1.1 참조)
4. **실수는 일찍, 친절하게 알린다** (`!설계철학.md` 1장):
   - 모드 상수(`rp.OUT`, `rp.IN`, `rp.IN_PULL_UP`, `rp.IN_PULL_DOWN`)는 이름 오타를 **컴파일 단계**에서 차단(정수 범위는 실행 시 호스트 검증).
   - 시간 단위는 임베디드 관례(`ms`/`us`)를 명시적 이름(`millis`, `micros`, `sleep(ms)`)으로 고정.

---

## 1. 사용 예 (`import rp2040 as rp`)

### 1.1 기본 제어 + 2줄 버튼 디바운스
```lua
import rp2040 as rp

let p   = rp.Pin(0)                      -- 기본 rp.IN (안전)
let led = rp.Pin(15, rp.OUT)             -- 초기 출력 false (LOW)
let cs  = rp.Pin(13, rp.OUT, true)       -- active-low CS선: LOW 글리치 없이 HIGH 시작
let btn = rp.Pin(14, rp.IN_PULL_UP)      -- 내부 풀업 입력
let pot = rp.Adc(26)                     -- GP26 (ADC0)
let pwm = rp.Pwm(16)                     -- 기본 1000 Hz, 듀티 0.0
let srv = rp.Pwm(18, 50)                 -- 50 Hz 서보모터 (Slice 1)

let lastPress = 0
btn.onChange(func(high)
    let now = rp.millis()
    if not high and now - lastPress >= 50 then   -- 50 ms 디바운스
        lastPress = now
        led.toggle()
        print("V =", pot.read() * 4095 * 3.3 / 4096, "T =", rp.tempC())
    end
end)

while true do
    let r = pot.read()
    pwm.setDuty(r)
    srv.setDuty((1000 + r * 1000) * srv.getFreq() / 1000000)
    rp.sleep(20)
end
```

### 1.2 뺀 편의 메서드의 한두 줄 대체 패턴 (`!설계철학.md` 4.2장)
```lua
-- ADC 평균 읽기 (RP2040 ADC DNL 완화)
func readAvg(adc, n)
    let sum = 0
    for i = 1, n do sum += adc.read() end
    return sum / n
end

-- ADC 원시값 (0..4095) 및 전압 (Vref = 3.3 V)
let r = pot.read()
let raw = math.round(r * 4095)
let volt = r * 4095 * 3.3 / 4096
```

---

## 2. 모듈 상수 및 함수 (`rp.*`)

### 2.1 상수 (4개, 값 겹침 없음)
- `rp.OUT = 0`
- `rp.IN = 1`
- `rp.IN_PULL_UP = 2`
- `rp.IN_PULL_DOWN = 3`

### 2.2 함수 (7개)
| 함수 | 시그니처 | 반환 | 규칙 |
|---|---|---|---|
| `rp.sleep(ms)` | `"n"` | 값 없음 | 유한한 `0 <= ms <= 86400000` (NaN·음수·초과 시 `sf_argerror`). 대기 전·중·후 `stop_req` 확인 + Core 0 GPIO 이벤트 디스패치 |
| `rp.poll()` | `""` | 값 없음 | 대기 없이 보류 중인 GPIO 이벤트 링버퍼 소비(호출당 최대 32건) + `stop_req` 확인 |
| `rp.millis()` | `""` | `num` | 부팅 후 경과 ms (`time_us_64() / 1000`, 49.7일 래핑 없음) |
| `rp.micros()` | `""` | `num` | 부팅 후 경과 us (`time_us_64()`) |
| `rp.led(on)` | `"b"` | 값 없음 | 온보드 LED (`bool` 전용). 일반 Pico는 GP25(SIO 미설정 시 재초기화), Pico W는 부팅 시 `cyw43_arch_init()` 후 `cyw43_arch_gpio_put()` |
| `rp.tempC()` | `""` | `num` | 내장 ADC4 온도 센서 섭씨 온도 (데이터시트 식 `raw * 3.3 / 4096.0`) |
| `rp.memUsed()` | `""` | `num` | 현재 VM 메모리 사용량(bytes) |

---

## 3. 클래스 명세 (총 3개, 14개 메서드)

### 3.1 `rp.Pin(pin [, mode [, value]])` — 7개 메서드
- **생성자**: 시그니처 `"i|ib"`
  - `pin`: 보드별 허용 사용자 GPIO (`RP_USER_GPIO_MASK`; Pico/Pico W 기본 `0..22, 26..28`, 내부 예약 핀 `23, 24, 25, 29` 거부).
  - `mode`: 생략/`nil` 시 **`rp.IN`** (외부 버튼·전원 단락 방지).
  - `value`: `bool` 전용(생략/`nil` 시 `false`). **`mode == rp.OUT`일 때만 허용**하며, 방향을 출력으로 전환하기 **전에** 출력 래치를 먼저 설정해 active-low 글리치 방지. `IN*` 모드에 `value`를 넘기면 오류(`"initial value is only allowed for rp.OUT"`).

| 메서드 | 시그니처 | 반환 | 규칙 |
|---|---|---|---|
| `read()` | `""` | `bool` | 실제 핀 논리 레벨(`gpio_get(pin) != 0`) |
| `write(on)` | `"b"` | `self` | `bool` 전용. `mode != rp.OUT`이면 오류(`"Pin N is an input; call setMode(rp.OUT) first"`) |
| `toggle()` | `""` | `self` | `OUT` 전용. `gpio_get_out_level(pin)`을 읽어 반전 |
| `setMode(mode [, value])` | `"i|b"` | `self` | 모드 변경(`0..3`). `onChange` 등록 상태에서 `rp.OUT` 전환 시 오류(`"call onChange(nil) before switching to rp.OUT"`). 이미 `OUT`인 핀에 `value` 없이 `setMode(rp.OUT)`을 부르면 현재 출력 레벨 유지; `IN*→OUT` 전환 시 `value`(기본 `false`)로 래치 선설정 후 방향 전환. `IN*` 간 전환 시 `g_pin_gen[pin]++` |
| `getMode()` | `""` | `num` | 현재 모드 (`0..3`) |
| `onChange([fn])` | `"|f"` | `self` | **`IN*` 모드 전용**(`OUT`에서는 오류). 에지 변화 콜백 `fn(high)` 등록(`nil`/생략 시 해제). 교체·해제 시 `g_pin_gen[pin]++` |
| `close()` | `""` | 값 없음 | 멱등. IRQ 해제, 콜백·`self_ref` 반납, `gpio_deinit()` + 풀다운 복원, 핀 소유권 반납 |

### 3.2 `rp.Adc(pin)` — 2개 메서드
- **생성자**: 시그니처 `"i"`
  - `pin`: `26`, `27`, `28` (ADC0~ADC2; GPIO 소유권 등록 + `adc_gpio_init(pin)`).
  - 읽기 직전 `adc_select_input(pin - 26)`을 매번 호출해 멀티채널 및 `rp.tempC()`(채널 4)와 안전하게 공존.

| 메서드 | 시그니처 | 반환 | 규칙 |
|---|---|---|---|
| `read()` | `""` | `num` | `0.0 ~ 1.0` (`adc_read() / 4095.0`; 0과 1.0에 정확히 도달해 `setDuty(pot.read())`가 0~100% 대응) |
| `close()` | `""` | 값 없음 | 멱등. `self_ref` 반납, `gpio_deinit(pin)` + 풀다운 복원, 핀 소유권 반납 (`datafree` 등록 필수) |

### 3.3 `rp.Pwm(pin [, freq])` — 5개 메서드
- **생성자**: 시그니처 `"i|n"`
  - `pin`: 보드별 허용 사용자 GPIO (`0..22, 26..28`). `slice = (pin >> 1) & 7`, `chan = pin & 1`.
  - **동일 `(slice, chan)` 중복 차단**: `GP0`과 `GP16`처럼 같은 `(slice, chan)`에 매핑되는 두 번째 핀은 거부(`"PWM slice 0 channel A is already in use by GPIO 0"`).
  - `freq`: 생략/`nil` 시 **항상 `1000` Hz** (유한한 `8.0 <= freq <= 1000000.0`, 실제 `clk_sys` 표현 가능성 검증; 1 MHz 부근 해상도는 약 7비트).
  - 같은 슬라이스의 다른 채널이 이미 켜져 있고 최종 `(div16, top)`이 다르면 상대 핀과 현재 주파수를 안내하는 오류 발생(`"PWM slice 0 is already at 50 Hz (GPIO 16); pass 50 or use another slice"`).
  - 초기 듀티비는 `0.0`.

| 메서드 | 시그니처 | 반환 | 규칙 |
|---|---|---|---|
| `setDuty(ratio)` | `"n"` | `self` | 유한한 `0.0 ~ 1.0` (`[-1e-9, 1+1e-9]` 부동소수 누적 오차는 `0.0`/`1.0`으로 흡수, 그 밖이나 NaN은 `sf_argerror` — `pixel.setAlpha`와 동일) |
| `getDuty()` | `""` | `num` | 마지막 설정 듀티비 (`0.0 ~ 1.0`) |
| `setFreq(hz)` | `"n"` | `self` | 동일 `(div16, top)`이면 no-op. 공유 중(`refcount > 1`)이고 다르면 상대 핀 안내 오류. 단독이면 `pwm_set_clkdiv_int_frac` + `pwm_set_wrap` 후 저장된 `duty` 비율 재적용 |
| `getFreq()` | `""` | `num` | 실제 하드웨어 주파수(`16 * clk_sys / (div16 * (top + 1))`, 요청값과 미세 차이 가능) |
| `close()` | `""` | 값 없음 | 멱등. 채널 레벨 `0` → `gpio_deinit(pin)` + 풀다운 복원 → `refcount--` → `refcount == 0`일 때만 슬라이스 정지 → `self_ref`·소유권 반납 |

---

## 4. 실행 수명주기 및 내부 안전 규약

1. **프로그램 종료 & 콜백 실행 시점 (사용자 규칙)**:
   - `onChange` 콜백은 **`rp.sleep()` 또는 `rp.poll()` 안에서만** 실행되며, 콜백 내부에서 다시 `sleep()`/`poll()`을 불러도 재귀 디스패치하지 않습니다.
   - 최상위 코드/`main()`이 끝나면 실행기가 즉시 `sf_close()`와 `rp_host_reset()`으로 모든 핀·IRQ·PWM·LED를 초기 상태로 정리합니다. 계속 동작할 프로그램은 `while true do rp.sleep(...) end` 루프를 둡니다.
2. **호스트 고정 객체 수명 (`self_ref`) & 상태 머신**:
   - 모든 C 데이터는 `state` (`0=UNINIT`, `1=ACTIVE`, `2=CLOSED`)를 가지며, `init` 성공 시 `d->self_ref = sf_ref(S, sf_self(c))`로 호스트가 객체를 고정합니다(GC 시점에 따른 핀 꺼짐·소유권 변동 제거).
   - `init` 순서: `sf_isnil` 선택 인자 검증 → `d->state != 0` 재초기화 차단 → 핀/슬라이스 충돌 검사 → `self_ref` 선확보 및 `d->self_ref` 즉시 저장(OOM 시 `datafree` 회수 보장) → 하드웨어 초기화 → 소유권 등록 및 `d->state = ACTIVE`.
   - `close()` 후 메서드 호출은 오류(`"<Class> is not open (closed, or init did not run)"`; 하드웨어 오동작 방지를 위해 `pixel`의 무동작 `remove()`와 의도적으로 구분).
   - `close()`와 `datafree()`는 동일한 멱등 C 하드웨어 해제 루틴을 공유하되, `g_pin_owner[pin].owner_data == data`인 경우에만 하드웨어/소유권을 건드립니다(`datafree` 내 Sofia API는 `sf_unref()`만 호출).
3. **PWM 64비트 분주 & 공유 슬라이스 보호**:
   - `div16` (`16..4095`), `TOP <= 65534` (`N = TOP + 1 <= 65535`), `level = round(ratio * N)`을 모두 `uint64_t`로 계산(32비트 오버플로 제거, 0%·100% 정확 표현).
   - `refcount == 0`일 때만 `pwm_init()`; 두 번째 채널(`refcount == 1`)은 자기 채널 레벨을 `0`으로 설정한 뒤 `GPIO_FUNC_PWM`만 연결해 첫 채널 듀티를 보존합니다(실행 중 슬라이스의 비교값 `0`은 다음 wrap 시점에 반영됨을 문서화).
4. **GPIO IRQ 규약 (Core 0 전용)**:
   - 이벤트 구조체 `{ uint8_t pin; uint8_t events; uint8_t level; uint8_t pad; uint32_t gen; }`, 64칸 lock-free SPSC 링버퍼(유효 63건, 포화 시 신규 드롭 + 유실 카운터; 포화 후 동일 값이 연속 전달될 수 있음을 문서화).
   - 단일 에지 비트는 에지 방향(`RISE → true`, `FALL → false`)으로 전달하고, `RISE|FALL`이 동시에 설정된 경우 ISR에서 읽은 `level`로 **1회** 전달(하드웨어가 기록하지 않은 순서를 임의 합성하지 않음).
   - OOM 안전: 콜백 교체 시 새 `sf_ref()` 선확보 후 기존 `sf_unref()`. 디스패치 시 `sf_push*()` 완료 후 `sf_pcall()` 직전에만 `g_in_callback = 1` 설정·직후 복원.
   - 오류 전파: 콜백 오류 메시지는 중복 `file:line:` 접두사를 붙이지 않고 UTF-8 경계를 지켜 그대로 전파.
5. **Core 1 `STOP` 수명 동기화 & 부팅 검증**:
   - `g_active_vm` 설정/해제와 Core 1의 `sf_request_stop(vm)`을 하드웨어 스핀락(`spin_lock_t`)으로 보호하며, `g_rp_stop_flag`가 켜져 있는 동안 Core 1이 주기적으로 `sf_request_stop(g_active_vm)`을 재인가해 `sf_runbytecode()` 진입 직후의 미세 경합까지 차단합니다.
   - 부팅 시 `rp_host_build_hostlist_cache()` 실패 반환값을 검사(실패 시 `SAFE` 모드)하고, Pico W 빌드에서는 `cyw43_arch_init()`을 명시 호출합니다.
