# RPP API 메뉴얼 (`rpp` 모듈: `Rp2040`, `Rp2350` & 저수준 I/O 장치)

`import rpp` 로 불러와 **RP2040 / RP2350 MCU 칩 레벨 I/O** (`Pin`, `Adc`, `Pwm`, `Neopixel`, `Tone`)를 제어합니다.  
`hana.Hana`는 `rpp.Rp2040`을 상속하므로 아래 장치 API는 `rpp.Rp2040`과 `hana.Hana` 모두에서 동일하게 동작합니다.

---

## 1. 클래스 계층

```sofia
chaino.Chaino([addr])
 ├── rpp.Rp2040([addr])      -- RP2040 제어 보드 (Pin, Adc, Pwm, Neopixel, Tone 팩토리)
 │    └── hana.Hana([addr])  -- Chaino Hana 보드 (rpp.Rp2040 상속)
 └── rpp.Rp2350([addr])      -- RP2350 제어 보드 (향후 RP2350 HAL 지원)
```

> 현재 RP2040 펌웨어에서 `rpp.Rp2350()`(로컬)을 호출하면 RP2040 보드 안내 오류가 발생합니다.

---

## 2. 모듈 상수 (`rpp.*`)

| 상수 | 값 | 용도 |
|---|---|---|
| `rpp.OUT` | `0` | GPIO 출력 모드 |
| `rpp.IN` | `1` | GPIO 일반 입력 모드 |
| `rpp.IN_PULL_UP` | `2` | GPIO 내부 풀업 입력 모드 |
| `rpp.IN_PULL_DOWN` | `3` | GPIO 내부 풀다운 입력 모드 |
| `rpp.GRB` | `10` | NeoPixel 색순서 GRB (기본값) |
| `rpp.RGB` | `11` | NeoPixel 색순서 RGB |
| `rpp.GRBW` | `12` | NeoPixel 색순서 GRBW |
| `rpp.RGBW` | `13` | NeoPixel 색순서 RGBW |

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
import chaino as ch
import rpp

let mcu = rpp.Rp2040()
let led = mcu.Pin(15, rpp.OUT)

for _ = 1, 5 do
    led.toggle()
    ch.sleep(200)
end

led.close()
mcu.close()
```
