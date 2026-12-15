# RPP API 메뉴얼 (전역 기본 I/O 클래스 & `rpp` 모듈)

로컬 보드(단일 보드)의 핵심 하드웨어 클래스 **8종(`Pin`, `Adc`, `Pwm`, `Tone`, `I2c`, `Spi`, `Uart`, `Pio`)**과 **핀 상수 4종(`PULL_UP`, `PULL_DOWN`, `RISING`, `FALLING`)**은 전역 내장 심볼로 등록되어 있어 **`import` 없이 바로 사용**할 수 있습니다.

NeoPixel LED 스트립은 번들 라이브러리(`import lib.neopixel as np` → `np.Neopixel(pin, count [, np.GRB])`, 색순서 상수 `np.GRB`/`np.RGB`/`np.GRBW`/`np.RGBW`) 또는 보드 핸들(`board.Neopixel(...)`)로 제어합니다.\
원격 I²C 슬레이브 보드 제어나 명시적 보드 핸들(`rpp.Rp2040`, `rpp.Rp2350`, `hana.Hana`)이 필요할 때는 `import rpp` 또는 `import hana`를 사용합니다.  
`rpp.Pin`, `rpp.Adc`, `rpp.Pwm`, `rpp.Tone`은 대응하는 전역 클래스를 상속하므로 `isObj(obj, Pin)`으로 로컬·원격 객체를 통합 판별할 수 있습니다.

---

## 0. `import` 없이 바로 쓰는 전역 기본 하드웨어 API (로컬 보드 전용)

| 전역 생성자 | 기본값 | 설명 |
|---|---|---|
| `Pin(pin)` | 기본 `'input'` | 로컬 보드 GPIO 디지털 입출력 핀 생성 (`.setOutput([init])` / `.setInput([pull])` 체이닝) |
| `Adc(pin)` | — | 로컬 보드 아날로그 입력(ADC) 객체 생성 (`Hana`: GP26..29, `Pico`: GP26..28) |
| `Pwm(pin [, freq])` | `freq = 1000` Hz | 로컬 보드 PWM 출력 객체 생성 |
| `Tone(pin)` | — | 로컬 보드 피에조 부저/음정 재생기 생성 |
| `I2c(sda, scl [, freq])` | `freq = 100000` Hz | 로컬 보드 사용자 I²C0 마스터 버스 (`i2c1` GP2/3은 Chaino 체인 예약; `scan`, `write`, `read`, `writeRead`, `setFreq`, `getFreq`, `close`) |
| `Spi(sck, mosi [, miso [, freq [, mode]]])` | `1 MHz`, `mode = 0` | 로컬 보드 SPI0/SPI1 마스터 버스 (`OLED` 보드는 SPI1만 허용; `write`, `read`, `transfer`, `setFreq`, `getFreq`, `close`) |
| `Uart(tx, rx [, baud])` | `115200` bps | 로컬 보드 UART0/UART1 (512B ISR RX 링; `write`, `available`, `read`, `readStr`, `readLine`, `flush`, `clear`, `setBaud`, `getBaud`, `getErrors`, `close`) |
| `Pio(program, config)` | `1 MHz`, `pio1` 전용 | 로컬 보드 PIO1 상태머신 (1..31워드, 동일 프로그램 자동 공유; `start`, `stop`, `restart`, `setFreq`, `getFreq`, `put`, `putAll`, `get`, `waitTxEmpty`, `txLevel`, `rxLevel`, `clearFifos`, `exec`, `close`) |

> 번들 SofiaScript 라이브러리 (`import lib.neopixel as np` → `np.Neopixel(...)`, `import lib.servo as sv` → `sv.Servo(...)`)는 별도 복사 없이 `hosts/chaino/lib/`에서 자동 마운트됩니다.

```sofia
-- import 없이 로컬 보드 제어
let led = Pin(15).setOutput()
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
Pin / Adc / Pwm / Tone                          -- 전역 기본 I/O 클래스 (로컬 보드 전용, import 불필요)
 └── rpp.Pin / rpp.Adc / rpp.Pwm / rpp.Tone     -- 보드 핸들 기반 서브클래스 (로컬/원격 공용)
I2c / Spi / Uart / Pio                          -- 전역 범용 버스·PIO 클래스 (로컬 보드 전용)
rpp.Neopixel                                    -- 보드 핸들 기반 NeoPixel (로컬 전용은 import lib.neopixel as np)

chaino.Chaino([addr])
 ├── rpp.Rp2040([addr])      -- RP2040 제어 보드 (Pin, Adc, Pwm, Neopixel, Tone 팩토리)
 │    └── hana.Hana([addr])  -- Chaino Hana 보드 (rpp.Rp2040 상속)
 └── rpp.Rp2350([addr])      -- RP2350 제어 보드 (향후 RP2350 HAL 지원)
```

> 현재 RP2040 펌웨어에서 `rpp.Rp2350()`(로컬)을 호출하면 RP2040 보드 안내 오류가 발생합니다.

---

## 2. 전역 상수 & 모듈 상수 (`rpp.*` / `lib.neopixel`)

아래 핀 상수 4종은 전역(`PULL_UP`, `RISING` 등)으로 바로 사용할 수 있으며, `rpp.*`와 `hana.*`에도 동일하게 제공됩니다. NeoPixel 색순서 상수 4종은 `lib.neopixel`(`np.GRB` 등)과 `rpp.*`/`hana.*` 모듈에서 제공합니다.

| 전역 상수 | `rpp.*` / 모듈 | 값 | 용도 |
|---|---|---|---|
| `PULL_UP` | `rpp.PULL_UP` | `2` | `Pin.setInput(PULL_UP)` 내부 풀업 입력 |
| `PULL_DOWN` | `rpp.PULL_DOWN` | `3` | `Pin.setInput(PULL_DOWN)` 내부 풀다운 입력 |
| `FALLING` | `rpp.FALLING` | `4` | `Pin.onChange` 하강 에지 트리거 (HIGH → LOW) |
| `RISING` | `rpp.RISING` | `8` | `Pin.onChange` 상승 에지 트리거 (LOW → HIGH) |
| — | `np.GRB` / `rpp.GRB` | `10` | NeoPixel 색순서 GRB (기본값) |
| — | `np.RGB` / `rpp.RGB` | `11` | NeoPixel 색순서 RGB |
| — | `np.GRBW` / `rpp.GRBW` | `12` | NeoPixel 색순서 GRBW |
| — | `np.RGBW` / `rpp.RGBW` | `13` | NeoPixel 색순서 RGBW |

---

## 3. `rpp.Rp2040` / `rpp.Rp2350` 팩토리 메서드

`chaino.Chaino`의 모든 메서드(`getAddr`, `setAddr`, `isLocal`, `who`, `getVersion`, `ping`, `tempC`, `close`)를 상속합니다.

| 팩토리 메서드 | 반환 객체 | 설명 |
|---|---|---|
| `mcu.Pin(pin)` | `rpp.Pin` | GPIO 디지털 입출력 핀 생성 (기본 `'input'`, `.setOutput()` / `.setInput()` 체이닝). |
| `mcu.Adc(pin)` | `rpp.Adc` | 아날로그 입력(ADC) 객체 생성 (`Hana`: GP26..29, `Pico`: GP26..28). |
| `mcu.Pwm(pin [, freq])` | `rpp.Pwm` | PWM 출력 객체 생성 (`freq` 기본값: `1000` Hz). |
| `mcu.Neopixel(pin, count [, order])` | `rpp.Neopixel` | WS2812/NeoPixel 스트립 생성 (`order` 기본값: `rpp.GRB`). |
| `mcu.Tone(pin)` | `rpp.Tone` | 피에조 부저/음정 재생기 생성 (해당 PWM 슬라이스 독점). |

---

## 4. 사용 예제

```sofia
import rpp

let mcu = rpp.Rp2040()
let led = mcu.Pin(15).setOutput()

for _ = 1, 5 do
    led.toggle()
    sleep(200)
end

led.close()
mcu.close()
```
