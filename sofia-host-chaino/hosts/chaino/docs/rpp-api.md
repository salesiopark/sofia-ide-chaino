# RPP API 메뉴얼 (전역 기본 I/O 클래스 & `rpp` 모듈)

로컬 보드(단일 보드)의 기본 I/O 클래스 **5종(`Pin`, `Adc`, `Pwm`, `Neopixel`, `Tone`)**과 **상수 8종(`OUT`, `IN`, `IN_PULL_UP`, `IN_PULL_DOWN`, `GRB`, `RGB`, `GRBW`, `RGBW`)**은 전역 내장 심볼로 등록되어 있어 **`import` 없이 바로 사용**할 수 있습니다.

원격 I²C 슬레이브 보드 제어나 명시적 보드 핸들(`rpp.Rp2040`, `rpp.Rp2350`, `hana.Hana`)이 필요할 때는 `import rpp` 또는 `import hana`를 사용합니다.  
`rpp.Pin` 등 모듈 클래스는 대응하는 전역 클래스(`Pin` 등)를 상속하므로, `isObj(obj, Pin)`으로 로컬·원격 객체를 통합 판별할 수 있습니다.

---

## 0. `import` 없이 바로 쓰는 전역 기본 I/O (로컬 보드 전용)

| 전역 생성자 | 기본값 | 설명 |
|---|---|---|
| `Pin(pin [, mode [, initialOut]])` | `mode = IN` | 로컬 보드 GPIO 디지털 입출력 핀 생성 |
| `Adc(pin)` | — | 로컬 보드 아날로그 입력(ADC) 객체 생성 (`Hana`: GP26..29, `Pico`: GP26..28) |
| `Pwm(pin [, freq])` | `freq = 1000` Hz | 로컬 보드 PWM 출력 객체 생성 |
| `Neopixel(pin, count [, order])` | `order = GRB` | 로컬 보드 WS2812/NeoPixel 스트립 객체 생성 |
| `Tone(pin)` | — | 로컬 보드 피에조 부저/음정 재생기 생성 |

```sofia
-- import 없이 로컬 보드 제어
let led = Pin(15, OUT)
let pot = Adc(26)
let pwm = Pwm(5, 1000)

for _ = 1, 5 do
    led.toggle()
    pwm.setDuty(pot.read())
    sleep(200)
end

pwm.close()
pot.close()
led.close()
```

---

## 1. 클래스 계층

```sofia
Pin / Adc / Pwm / Neopixel / Tone               -- 전역 기본 I/O 클래스 (로컬 보드 전용, import 불필요)
 └── rpp.Pin / rpp.Adc / rpp.Pwm / rpp.Neopixel / rpp.Tone  -- 보드 핸들 기반 서브클래스 (로컬/원격 공용)

chaino.Chaino([addr])
 ├── rpp.Rp2040([addr])      -- RP2040 제어 보드 (Pin, Adc, Pwm, Neopixel, Tone 팩토리)
 │    └── hana.Hana([addr])  -- Chaino Hana 보드 (rpp.Rp2040 상속)
 └── rpp.Rp2350([addr])      -- RP2350 제어 보드 (향후 RP2350 HAL 지원)
```

> 현재 RP2040 펌웨어에서 `rpp.Rp2350()`(로컬)을 호출하면 RP2040 보드 안내 오류가 발생합니다.

---

## 2. 전역 상수 & 모듈 상수 (`rpp.*`)

아래 8개 상수는 전역(`OUT` 등)으로 바로 사용할 수 있으며, 기존 호환을 위해 `rpp.*`와 `hana.*`에도 동일하게 제공됩니다.

| 전역 상수 | `rpp.*` 별칭 | 값 | 용도 |
|---|---|---|---|
| `OUT` | `rpp.OUT` | `0` | GPIO 출력 모드 |
| `IN` | `rpp.IN` | `1` | GPIO 일반 입력 모드 |
| `IN_PULL_UP` | `rpp.IN_PULL_UP` | `2` | GPIO 내부 풀업 입력 모드 |
| `IN_PULL_DOWN` | `rpp.IN_PULL_DOWN` | `3` | GPIO 내부 풀다운 입력 모드 |
| `GRB` | `rpp.GRB` | `10` | NeoPixel 색순서 GRB (기본값) |
| `RGB` | `rpp.RGB` | `11` | NeoPixel 색순서 RGB |
| `GRBW` | `rpp.GRBW` | `12` | NeoPixel 색순서 GRBW |
| `RGBW` | `rpp.RGBW` | `13` | NeoPixel 색순서 RGBW |

---

## 3. `rpp.Rp2040` / `rpp.Rp2350` 팩토리 메서드

`chaino.Chaino`의 모든 메서드(`getAddr`, `setAddr`, `isLocal`, `who`, `getVersion`, `ping`, `tempC`, `close`)를 상속합니다.

| 팩토리 메서드 | 반환 객체 | 설명 |
|---|---|---|
| `mcu.Pin(pin [, mode [, initialOut]])` | `rpp.Pin` | GPIO 디지털 입출력 핀 생성 (`mode` 기본값: `rpp.IN`). |
| `mcu.Adc(pin)` | `rpp.Adc` | 아날로그 입력(ADC) 객체 생성 (`Hana`: GP26..29, `Pico`: GP26..28). |
| `mcu.Pwm(pin [, freq])` | `rpp.Pwm` | PWM 출력 객체 생성 (`freq` 기본값: `1000` Hz). |
| `mcu.Neopixel(pin, count [, order])` | `rpp.Neopixel` | WS2812/NeoPixel 스트립 생성 (`order` 기본값: `rpp.GRB`). |
| `mcu.Tone(pin)` | `rpp.Tone` | 피에조 부저/음정 재생기 생성 (해당 PWM 슬라이스 독점). |

---

## 4. 사용 예제

```sofia
import rpp

let mcu = rpp.Rp2040()
let led = mcu.Pin(15, rpp.OUT)

for _ = 1, 5 do
    led.toggle()
    sleep(200)
end

led.close()
mcu.close()
```
