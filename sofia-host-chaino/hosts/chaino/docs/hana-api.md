# Hana API 메뉴얼 (`hana` 모듈 & `hana.Hana` 클래스)

`import hana` 로 불러오는 **`hana.Hana`**는 `rpp.Rp2040`(및 `chaino.Chaino`)을 상속하는 **Chaino Hana 보드 I/O 팩토리 클래스**입니다.  
`Pin`, `Adc`, `Pwm`, `Neopixel`, `Tone` 장치를 로컬 마스터 보드와 원격 I²C 슬레이브 보드 모두에서 동일한 코드로 제어할 수 있습니다.

---

## 1. 보드 프로필 및 핀 맵

| 프로필 | 보드 | 사용자 GPIO | ADC 핀 | M/S 스위치 | I²C1 체인 | 내장 상태 표시 |
|---|---|---|---|---|---|---|
| `hana` | Chaino_Hana (RP2040-Zero) | `GP0, 1, 4, 5, 6, 7, 14, 15, 16, 26, 27, 28, 29` | `GP26..29` (ADC0..3) | `GP8` (LOW=M, HIGH=S) | `GP2`(SDA), `GP3`(SCL) | `GP16` NeoPixel (M=빨강, S=초록) |
| `pico` | Raspberry Pi Pico | `GP0, 1, 4..22, 26..28` (`GP2/3` I²C 예약) | `GP26..28` (ADC0..2) | 없음 (항상 Master) | `GP2`(SDA), `GP3`(SCL) | 온보드 LED |

---

## 2. `hana.Hana` 생성 및 팩토리 메서드

`hana.Hana`는 `rpp.Rp2040`과 `chaino.Chaino`의 모든 메서드(`who`, `getVersion`, `getAddr`, `isLocal`, `ping`, `tempC`, `setAddr`, `close`)를 그대로 상속합니다.

```sofia
import hana

let board  = hana.Hana()        -- 로컬 마스터 Hana 보드
let remote = hana.Hana(0x41)    -- I²C 주소 0x41의 원격 슬레이브 Hana 보드
```

| 팩토리 메서드 | 반환 객체 | 설명 |
|---|---|---|
| `board.Pin(pin)` | `rpp.Pin` | GPIO 디지털 입출력 핀 생성 (기본 `'input'`, `.setOutput()` / `.setInput()` 체이닝). |
| `board.Adc(pin)` | `rpp.Adc` | 아날로그 입력(ADC) 객체 생성 (`GP26..29`). |
| `board.Pwm(pin [, freq])` | `rpp.Pwm` | PWM 출력 객체 생성 (`freq` 기본값: `1000` Hz). |
| `board.Neopixel(pin, count [, order])` | `rpp.Neopixel` | WS2812/NeoPixel 스트립 생성 (`order` 기본값: `hana.GRB`). |
| `board.Tone(pin)` | `rpp.Tone` | 피에조 부저/음정 재생기 생성 (해당 PWM 슬라이스 독점). |

> 핀 상수 `PULL_UP`, `PULL_DOWN`, `RISING`, `FALLING`과 로컬 전용 기본 클래스 `Pin`, `Adc`, `Pwm`, `Tone`, `I2c`, `Spi`, `Uart`, `Pio`는 `import` 없이 전역으로도 바로 사용할 수 있으며(`Neopixel` 및 색순서 상수 `GRB`/`RGB`/`GRBW`/`RGBW`는 `import lib.neopixel as np` 또는 `hana.*`·`rpp.*` 사용), `hana.*`·`rpp.*` 별칭도 계속 호환됩니다.

---

## 3. `Pin` (디지털 입출력)

`let led = board.Pin(15).setOutput()` · `let btn = board.Pin(14).setInput(PULL_UP)`

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `setOutput([initialOut])` | `initialOut`: 불리언 (선택) | `self` | 핀을 출력 모드로 설정하고 `self` 반환 (`initialOut` 생략 시 LOW). |
| `setInput([pull])` | `pull`: `PULL_UP`, `PULL_DOWN`, 생략/`nil` | `self` | 핀을 입력 모드로 설정하고 `self` 반환 (생략 시 일반 입력). |
| `getMode()` | 없음 | 문자열 | 현재 핀 모드 문자열 반환 (`'output'`, `'input'`, `'input_pull_up'`, `'input_pull_down'`). |
| `read()` | 없음 | 불리언 | 핀의 현재 디지털 상태 (`true`=HIGH, `false`=LOW). |
| `write(value)` | `value`: 불리언 | 없음 | 출력 핀 상태 설정 (`true`=HIGH, `false`=LOW). |
| `toggle()` | 없음 | 없음 | 출력 핀 상태를 반전합니다. |
| `onChange([fn [, edge]])` | `fn(level)`: 함수 (생략 시 해제)<br>`edge`: `RISING`, `FALLING` (생략 시 양쪽 에지 모두 발생) | `self` | 핀 상태가 바뀔 때 호출할 콜백을 등록하고 `self` 반환. **로컬 보드(`addr == 0`) 전용**. |
| `close()` | 없음 | 없음 | 핀 자원 해제. |

---

## 4. `Adc` (아날로그 입력)

`let adc = hana.Adc(26)`

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `read()` | 없음 | 숫자 (`0.0..1.0`) | 12-bit ADC 측정 값을 `0.0` ~ `1.0` 비율로 반환합니다. |
| `close()` | 없음 | 없음 | ADC 자원 해제. |

> 허용 핀: `Chaino_Hana`는 `GP26..29` (ADC0..3), `Pico`는 `GP26..28` (ADC0..2).

---

## 5. `Pwm` (펄스 폭 변조 출력)

`let pwm = hana.Pwm(15, 1000)`

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `setDuty(duty)` | `duty`: 숫자 (`0.0..1.0`) | 없음 | PWM 듀티 사이클 설정 (`0.0`=0%, `1.0`=100%). |
| `getDuty()` | 없음 | 숫자 | 현재 듀티 사이클 반환. |
| `setFreq(hz)` | `hz`: 숫자 (`8..1,000,000`) | 없음 | PWM 주파수(Hz) 설정. 같은 PWM 슬라이스의 다른 채널과 공유됩니다. |
| `getFreq()` | 없음 | 숫자 | 현재 PWM 주파수(Hz) 반환. |
| `close()` | 없음 | 없음 | PWM 출력 정지 및 자원 해제. |

---

## 6. `Neopixel` (WS2812 RGB/RGBW LED)

`let neo = board.Neopixel(16, 1)` (GP16은 `Chaino_Hana` 내장 NeoPixel)

- **명시적 `show()` 방식**, 기본 밝기 **`1.0`**, 기본 색순서 **`hana.GRB`**.
- 생성 시 즉시 소등(0,0,0) 프레임을 1회 전송하며, `close()` 및 프로그램 종료 시 자동 소등됩니다.
- 로컬 보드 `1..256` LED, 원격 I²C 슬레이브 `1..8` LED 지원.

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `set(idx, r, g, b [, w])` | `idx`: `0..count-1`, 색: `0..255` | 없음 | `idx`번 LED 색상 버퍼 설정 (`show()` 호출 시 반영). |
| `get(idx)` | `idx`: `0..count-1` | 리스트 | `idx`번 LED의 `{r, g, b}` (또는 `{r, g, b, w}`) 반환. |
| `fill(r, g, b [, w])` | 색: `0..255` | 없음 | 모든 LED 버퍼를 지정 색으로 채웁니다. |
| `setBrightness(val)` | `val`: `0.0..1.0` | 없음 | 전체 밝기 배율 설정. |
| `getBrightness()` | 없음 | 숫자 | 현재 밝기 배율 반환. |
| `getCount()` | 없음 | 숫자 | 설정된 LED 개수 반환. |
| `show()` | 없음 | 없음 | 버퍼의 색상을 실제 LED 스트립으로 전송합니다. |
| `close()` | 없음 | 없음 | LED 소등 후 PIO 자원 해제. |

---

## 7. `Tone` (피에조 부저 / 음정 재생)

`let bz = hana.Tone(28)`

- 해당 PWM 슬라이스 전체를 독점 점유합니다(같은 슬라이스의 다른 핀에 `Pwm`/`Tone`이 열려 있으면 오류).

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `play(hz [, ms])` | `hz`: `20..20,000`, `ms`: `1..86,400,000` | 없음 | 지정 주파수 재생. `ms` 생략 시 `stop()`까지 연속 재생, 지정 시 하드웨어 알람으로 자동 정지 (`ch.note('도')`와 함께 사용). |
| `stop()` | 없음 | 없음 | GPIO를 LOW로 고정한 뒤 즉시 재생 정지. |
| `close()` | 없음 | 없음 | 하드웨어 알람 및 PWM 슬라이스 회수. |

---

## 8. 종합 예제 (LED + NeoPixel + 부저)

```sofia
import chaino (note)
import hana

let board = hana.Hana()
let led   = board.Pin(15).setOutput()
let neo   = board.Neopixel(16, 1)
let bz    = board.Tone(28)

neo.setBrightness(0.25)
led.write(true)
neo.fill(0, 180, 255)
neo.show()
bz.play(note('도'), 120)
sleep(200)

led.write(false)
bz.close()
neo.close()
led.close()
```
