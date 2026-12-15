# Sofia Chaino 기본 API 레퍼런스 (`api-core`)

`Chaino` 펌웨어는 단일 로컬 보드 제어에 자주 쓰는 **기본 함수 5종**, **핀 상수 4종**, **하드웨어 클래스 8종**을 전역 내장 심볼로 제공합니다.\
이 문서의 API는 **`import` 없이 바로 사용**할 수 있습니다.

> - 번들 표준 라이브러리(`lib.neopixel`, `lib.servo` 등): [api-lib.md](./api-lib.md)
> - 원격 I²C1 체인 슬레이브 보드 제어·OLED 모듈: `import chaino`, `import rpp`, `import hana`, `import oled`

---

## 목차

1. [보드별 사용 가능 핀 맵](#1-보드별-사용-가능-핀-맵)
2. [전역 기본 함수 (5종)](#2-전역-기본-함수-5종)
3. [전역 기본 상수 (4종)](#3-전역-기본-상수-4종)
4. [전역 기본 클래스 (8종)](#4-전역-기본-클래스-8종)
   - [4.1 `Pin` — 디지털 입출력 & 인터럽트](#41-pin--디지털-입출력--인터럽트)
   - [4.2 `Adc` — 아날로그 입력 (12-bit)](#42-adc--아날로그-입력-12-bit)
   - [4.3 `Pwm` — 펄스 폭 변조 출력](#43-pwm--펄스-폭-변조-출력)
   - [4.4 `Tone` — 피에조 부저 / 음정 재생](#44-tone--피에조-부저--음정-재생)
   - [4.5 `I2c` — 사용자 I²C0 마스터 버스](#45-i2c--사용자-i²c0-마스터-버스)
   - [4.6 `Spi` — 사용자 SPI0 / SPI1 마스터 버스](#46-spi--사용자-spi0--spi1-마스터-버스)
   - [4.7 `Uart` — 사용자 UART0 / UART1 시리얼 통신](#47-uart--사용자-uart0--uart1-시리얼-통신)
   - [4.8 `Pio` — RP2040 PIO1 상태머신](#48-pio--rp2040-pio1-상태머신)
5. [공통 자원 관리 및 주의사항](#5-공통-자원-관리-및-주의사항)

---

## 1. 보드별 사용 가능 핀 맵

| 항목 | `Chaino_Hana` | `Chaino_Oled` | `Chaino_Pico` |
|---|---|---|---|
| 사용자 GPIO | `GP0, 1, 4, 5, 6, 7, 14, 15, 16*, 26, 27, 28, 29` | `GP0, 1, 15, 16*, 26, 27, 28, 29` | `GP0, 1, 4..22, 26..28` |
| ADC 입력 | `GP26..29` (ADC0..3) | `GP26..29` (ADC0..3) | `GP26..28` (ADC0..2) |
| I²C0 SDA | `0, 4, 16*, 28` | `0, 16*, 28` | `0, 4, 8, 12, 16, 20, 28` |
| I²C0 SCL | `1, 5, 29` | `1, 29` | `1, 5, 9, 13, 17, 21` |
| SPI0 (SCK / MOSI / MISO) | `6 / 7 / 0,4,16*` | 사용 불가 (내장 OLED 예약) | `6,18,22 / 7,19 / 0,4,16,20` |
| SPI1 (SCK / MOSI / MISO) | `14,26 / 15,27 / 28` | `26 / 15,27 / 28` | `10,14,26 / 11,15,27 / 8,12,28` |
| UART0 (TX / RX) | `0,16*,28 / 1,29` | `0,16*,28 / 1,29` | `0,12,16,28 / 1,13,17` |
| UART1 (TX / RX) | `4 / 5` | 사용 불가 | `4,8,20 / 5,9,21` |
| 예약 핀 | `GP2/3`(I²C1 체인), `GP8`(M/S) | `GP2/3`, `GP4..7,14`(OLED), `GP8` | `GP2/3`(I²C1 체인) |

> `*` `GP16`은 `Chaino_Hana` / `Chaino_Oled` 내장 상태 NeoPixel과 연결되어 있으므로 일반 통신(I²C/SPI/UART) 핀으로는 권장하지 않습니다.

---

## 2. 전역 기본 함수 (5종)

| 함수 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `sleep(ms)` | `ms`: 숫자 (`0..86,400,000`, 소수 가능) | 없음 | `ms` 밀리초 대기합니다(내부 µs 정밀도, 예: `sleep(0.5)` = 500 µs). 대기 중 `Pin.onChange` 콜백, OLED 갱신, `STOP` 요청을 처리합니다. |
| `poll()` | 없음 | 없음 | 대기하지 않고 쌓인 `Pin.onChange` 콜백과 OLED 갱신, `STOP` 요청을 즉시 처리합니다. |
| `millis()` | 없음 | 숫자 (실수 ms) | 보드 부팅 이후 경과 시간을 **마이크로초(µs) 정밀도의 실수 밀리초**(`µs / 1000.0`)로 반환합니다. |
| `memUsed()` | 없음 | 숫자 | 현재 Sofia VM이 사용 중인 힙 메모리 크기(bytes). |
| `onExit(fnOrId)` | `fn`: 종료 시 실행할 0-인자 함수<br>또는 `id`: 이전 반환 ID (해제) | 등록 시 숫자 ID, 해제 시 없음 | 프로그램이 끝나기 직전(정상 종료·일반 오류·`STOP`, 전체 150 ms)에 **역순(LIFO)**으로 실행할 정리 함수를 등록합니다(최대 32개). 반환된 ID를 다시 `onExit(id)`로 넘기면 등록 해제됩니다. |

> **주의**: `Pin.onChange` 콜백 내부에서는 재진입 방지를 위해 `sleep()`과 `poll()`을 호출할 수 없습니다. 콜백에서는 플래그나 카운터만 갱신하고 메인 루프에서 처리하세요.

### 사용 예제

```sofia
onExit(func()
    print("프로그램 종료 정리 실행!")
end)

let t0 = millis()
sleep(0.5)   -- 500 µs 대기
print("짧은 대기:", millis() - t0, "ms")

sleep(100)
print("누적 경과:", millis() - t0, "ms")
print("VM 메모리:", memUsed(), "bytes")
```

---

## 3. 전역 기본 상수 (4종)

| 상수 | 값 | 용도 |
|---|---|---|
| `PULL_UP` | `2` | `Pin.setInput(PULL_UP)` 내부 풀업 저항 활성화 (기본 HIGH, 버튼 GND 연결 시 LOW) |
| `PULL_DOWN` | `3` | `Pin.setInput(PULL_DOWN)` 내부 풀다운 저항 활성화 (기본 LOW, 버튼 3.3V 연결 시 HIGH) |
| `FALLING` | `4` | `Pin.onChange` 하강 에지 트리거 (`HIGH → LOW`) |
| `RISING` | `8` | `Pin.onChange` 상승 에지 트리거 (`LOW → HIGH`) |

---

## 4. 전역 기본 클래스 (8종)

### 4.1 `Pin` — 디지털 입출력 & 인터럽트

#### 생성자
```sofia
Pin(pin)
```
- `pin`: GPIO 번호 (정수). 생성 직후에는 안전한 일반 입력(`'input'`) 상태이며, `.setOutput()` / `.setInput()`을 체이닝해 모드를 지정합니다.

```sofia
let led = Pin(15).setOutput()          -- 출력 (기본 LOW)
let cs  = Pin(5).setOutput(true)       -- 출력 (초기값 HIGH, 글리치 없음)
let btn = Pin(14).setInput(PULL_UP)    -- 내부 풀업 입력
```

#### 메서드

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `setOutput([initialOut])` | `initialOut`: 불리언 (선택) | `self` | 핀을 출력 모드로 전환하고 `self`를 반환합니다. `initialOut`을 지정하면 출력 방향 전환 전에 해당 레벨을 먼저 설정(글리치 없음), 생략 시 기존 출력 레벨 유지 또는 입력→출력 전환 시 `false`(LOW). `onChange`가 등록된 상태에서는 먼저 `onChange()`로 해제해야 합니다. |
| `setInput([pull])` | `pull`: `PULL_UP`, `PULL_DOWN`, 생략/`nil` | `self` | 핀을 입력 모드로 전환하고 `self`를 반환합니다. `pull` 생략 시 풀업/풀다운 없는 일반 입력(`'input'`). |
| `getMode()` | 없음 | 문자열 | 현재 핀 모드를 문자열로 반환합니다: `'output'`, `'input'`, `'input_pull_up'`, `'input_pull_down'`. |
| `read()` | 없음 | 불리언 | 핀의 현재 디지털 상태 (`true`=HIGH, `false`=LOW). |
| `write(value)` | `value`: 불리언 | 없음 | 출력 핀 상태 설정 (`'output'` 모드 전용). |
| `toggle()` | 없음 | 없음 | 출력 핀 상태를 반전합니다 (`'output'` 모드 전용). |
| `onChange([fn [, edge]])` | `fn(level)`: 콜백 함수 (생략/`nil` 시 해제)<br>`edge`: `RISING`, `FALLING`, `RISING + FALLING` (생략 시 양쪽 모두) | `self` | 입력 핀 에지 인터럽트 콜백을 등록하고 `self`를 반환합니다. 콜백 인자 `level`은 인터럽트 시점의 핀 논리 상태(`true`/`false`)이며, 콜백은 `sleep()`, `poll()` 또는 긴 계산 루프의 반복 경계에서 실행됩니다. 실행 시점을 직접 정하려면 `poll()`을 호출하세요. |
| `close()` | 없음 | 없음 | 인터럽트를 해제하고 GPIO를 안전 상태(입력 풀다운)로 반환합니다. |

#### 사용 예제: LED 깜빡임 + 버튼 상승/하강 에지 인터럽트

```sofia
let led = Pin(15).setOutput(false)
let pressed = 0

-- 버튼이 눌리는 순간(HIGH -> LOW)만 호출 (체이닝)
let btn = Pin(14).setInput(PULL_UP).onChange(func(level)
    pressed = pressed + 1
    led.toggle()
    print("버튼 눌림 #{pressed}, level={level}")
end, FALLING)

-- 5초 동안 인터럽트 대기 (sleep 안에서 콜백이 자동 실행됨)
sleep(5000)

-- 상승 에지(LOW -> HIGH)만 감지하도록 변경
btn.onChange(func(level)
    print("버튼에서 손 뗌! level={level}")
end, RISING)

sleep(3000)
```

---

### 4.2 `Adc` — 아날로그 입력 (12-bit)

#### 생성자
```sofia
Adc(pin)
```
- `pin`: ADC 가능 핀 (`Chaino_Hana`/`Chaino_Oled`: `GP26..29`, `Chaino_Pico`: `GP26..28`)

#### 메서드

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `read()` | 없음 | 숫자 (`0.0..1.0`) | 12-bit ADC 측정값(`0..4095`)을 `0.0` ~ `1.0` 비율로 정규화해 반환합니다. (3.3V 기준 전압 ≈ `adc.read() * 3.3`) |
| `close()` | 없음 | 없음 | ADC 핀 점유를 해제합니다. |

#### 사용 예제: 가변저항 전압 읽기

```sofia
let pot = Adc(26)

for i = 1, 10 do
    let ratio = pot.read()
    let volt = ratio * 3.3
    print("[{i}] ratio={ratio} ({volt} V)")
    sleep(200)
end
```

---

### 4.3 `Pwm` — 펄스 폭 변조 출력

#### 생성자
```sofia
Pwm(pin [, freq])
```
- `pin`: GPIO 번호
- `freq`: 주파수(Hz), `8` ~ `1,000,000` (기본값 `1000` Hz)

> **RP2040 PWM 슬라이스 규칙**: RP2040은 8개의 PWM 슬라이스(각 A/B 2채널)를 가집니다. 같은 슬라이스의 두 핀은 동일한 주파수를 공유하며, 같은 채널에 매핑된 두 핀은 동시에 PWM으로 열 수 없습니다.

#### 메서드

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `setDuty(duty)` | `duty`: 숫자 (`0.0..1.0`) | 없음 | 듀티 사이클 설정 (`0.0`=항상 LOW, `1.0`=항상 HIGH). |
| `getDuty()` | 없음 | 숫자 | 현재 설정된 듀티 사이클(`0.0..1.0`) 반환. |
| `setFreq(hz)` | `hz`: 숫자 (`8..1,000,000`) | 없음 | PWM 주파수 변경 (같은 슬라이스를 다른 핀과 공유 중이면 오류). |
| `getFreq()` | 없음 | 숫자 | 하드웨어 클럭 분주로 실제 적용된 주파수(Hz) 반환. |
| `close()` | 없음 | 없음 | PWM 출력을 0으로 내리고 핀을 해제합니다. |

#### 사용 예제: LED 밝기 페이드 인/아웃

```sofia
let pwm = Pwm(15, 1000)

for step = 0, 20 do
    pwm.setDuty(step / 20)
    sleep(30)
end
for step = 20, 0, -1 do
    pwm.setDuty(step / 20)
    sleep(30)
end
```

---

### 4.4 `Tone` — 피에조 부저 / 음정 재생

#### 생성자
```sofia
Tone(pin)
```
- `pin`: GPIO 번호. 해당 핀의 PWM 슬라이스 전체를 독점합니다(같은 슬라이스의 다른 핀에 `Pwm`/`Tone`이 열려 있으면 오류).

#### 메서드

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `play(hz [, ms])` | `hz`: 숫자 (`20..20,000`)<br>`ms`: 정수 (`1..86,400,000`, 선택) | 없음 | 지정 주파수의 50% 듀티 사각파를 출력합니다. `ms`를 지정하면 하드웨어 알람으로 자동 정지하고 핀을 LOW로 고정합니다. 생략하면 `stop()`까지 계속 재생합니다. |
| `stop()` | 없음 | 없음 | 재생을 즉시 멈추고 핀을 LOW로 고정합니다. |
| `close()` | 없음 | 없음 | 알람과 PWM 슬라이스를 해제합니다. |

#### 사용 예제: 부저 음계 재생

```sofia
import chaino (note)

let bz = Tone(6)
let melody = { '도', '레', '미', '파', '솔' }

for name in melody do
    bz.play(note(name), 200)
    sleep(250)
end
```

---

### 4.5 `I2c` — 사용자 I²C0 마스터 버스

RP2040의 **`i2c0` 컨트롤러**를 제어합니다. (`i2c1` GP2/3은 Chaino 보드 체인 전용으로 예약되어 있습니다.)\
`i2c0` 블록에 속하는 유효한 SDA/SCL 핀이라면 인접하지 않은 조합(예: `I2c(28, 1)`)도 사용할 수 있습니다.

#### 생성자
```sofia
I2c(sda, scl [, freq])
```
- `sda`, `scl`: `i2c0` 유효 SDA/SCL GPIO 번호 (1절 핀 맵 참고)
- `freq`: 통신 주파수(Hz), `10,000` ~ `1,000,000` (기본값 `100,000` Hz)

#### 메서드

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `scan()` | 없음 | 리스트 | 7비트 주소 `0x08..0x77`을 스캔해 응답한 장치 주소 리스트를 반환합니다. |
| `write(addr, bytes)` | `addr`: `0x08..0x77`<br>`bytes`: 바이트 리스트 (`1..512`개, 각 `0..255`) | 숫자 | 지정 주소로 바이트를 전송하고 전송된 바이트 수를 반환합니다. NACK/타임아웃 시 런타임 오류 발생. |
| `read(addr, count)` | `addr`: `0x08..0x77`<br>`count`: `1..512` | 리스트 | 지정 주소에서 `count`바이트를 읽어 정수 리스트로 반환합니다. |
| `writeRead(addr, txBytes, rxCount)` | `addr`: `0x08..0x77`<br>`txBytes`: 바이트 리스트 (`1..512`)<br>`rxCount`: `1..512` | 리스트 | `repeated START`로 쓰기 후 바로 읽기를 수행합니다(센서 레지스터 읽기의 표준 패턴). |
| `setFreq(hz)` | `hz`: `10,000..1,000,000` | 없음 | I²C0 통신 속도를 변경합니다. |
| `getFreq()` | 없음 | 숫자 | 실제 적용된 I²C0 주파수(Hz) 반환. |
| `close()` | 없음 | 없음 | `i2c0` 컨트롤러와 SDA/SCL 핀을 해제합니다. |

> 버스 고착이나 타임아웃 발생 시 펌웨어가 자동으로 최대 9클럭 오픈드레인 복구 + STOP을 시도한 뒤 오류를 반환합니다.

#### 사용 예제: I²C 버스 스캔 & MPU-6050 WHO_AM_I 읽기

```sofia
let i2c = I2c(0, 1, 400000)

print("발견된 I2C 장치:", i2c.scan())

-- 예: 0x68 센서의 레지스터 0x75에서 1바이트 읽기
let res = i2c.writeRead(0x68, { 0x75 }, 1)
print("WHO_AM_I =", res[0])
```

---

### 4.6 `Spi` — 사용자 SPI0 / SPI1 마스터 버스

핀 번호로부터 `spi0` / `spi1` 컨트롤러를 자동 판별합니다. 칩 선택(CS) 핀은 `Pin(csPin).setOutput(true)`으로 직접 제어합니다.\
(`Chaino_Oled` 보드는 `spi0`을 내장 OLED가 사용하므로 `spi1`만 허용됩니다.)

#### 생성자
```sofia
Spi(sck [, mosi [, miso [, freq [, mode]]]])
```
- `sck`: SCK GPIO 번호 (필수)
- `mosi`: MOSI GPIO 번호 또는 `nil` (단방향 수신 전용 시)
- `miso`: MISO GPIO 번호 또는 `nil` (단방향 송신 전용 시; `mosi`와 `miso` 둘 다 `nil`일 수는 없음)
- `freq`: 클럭 주파수(Hz), `2,000` ~ `25,000,000` (기본값 `1,000,000` Hz)
- `mode`: SPI 모드 `0`, `1`, `2`, `3` (CPOL/CPHA 조합, 기본값 `0`)

#### 메서드

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `write(bytes)` | `bytes`: 바이트 리스트 (`1..1024`개) | 없음 | 바이트 리스트를 송신합니다 (`mosi` 필요). |
| `read(count [, fillByte])` | `count`: `1..1024`<br>`fillByte`: `0..255` (기본값 `0`) | 리스트 | 더미 바이트(`fillByte`)를 클럭아웃하며 `count`바이트를 읽습니다 (`miso` 필요). |
| `transfer(bytes)` | `bytes`: 바이트 리스트 (`1..1024`개) | 리스트 | 풀듀플렉스 동시 송수신 후 동일 길이의 수신 바이트 리스트를 반환합니다 (`mosi`·`miso` 모두 필요). |
| `setFreq(hz)` | `hz`: `2,000..25,000,000` | 없음 | SPI 클럭 주파수 변경. |
| `getFreq()` | 없음 | 숫자 | 하드웨어 분주로 실제 적용된 주파수(Hz) 반환. |
| `close()` | 없음 | 없음 | SPI 컨트롤러와 점유한 핀을 해제합니다. |

#### 사용 예제: CS 수동 제어 & 풀듀플렉스 송수신

```sofia
let spi = Spi(6, 7, 4, 2000000, 0)
let cs  = Pin(5).setOutput(true)

cs.write(false)
let rx = spi.transfer({ 0x9F, 0x00, 0x00, 0x00 })  -- 예: SPI Flash JEDEC ID 읽기
cs.write(true)

print("응답:", rx)
```

---

### 4.7 `Uart` — 사용자 UART0 / UART1 시리얼 통신

`8N1` 포맷과 **512바이트 ISR 수신 링 버퍼**(실제 저장 가능량 511바이트)를 갖춘 하드웨어 UART0/UART1 인터페이스입니다.\
수신 핀에는 플로팅 노이즈(BREAK 오탐) 방지를 위해 내부 풀업이 자동 활성화됩니다.

#### 생성자
```sofia
Uart(tx, rx [, baud])
```
- `tx`: TX GPIO 번호 또는 `nil` (수신 전용 시)
- `rx`: RX GPIO 번호 또는 `nil` (송신 전용 시; 둘 다 `nil` 불가)
- `baud`: 전송 속도(bps), `300` ~ `3,000,000` (기본값 `115200`)

#### 메서드

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `write(data)` | `data`: 문자열(UTF-8) 또는 바이트 리스트(`0..512`개) | 숫자 | 데이터를 송신하고 전송한 바이트 수를 반환합니다. |
| `available()` | 없음 | 숫자 | 수신 링 버퍼에 대기 중인 바이트 수 반환. |
| `read([maxBytes [, timeoutMs]])` | `maxBytes`: `1..512` (기본 `512`)<br>`timeoutMs`: `0..60,000` (기본 `0`) | 리스트 | 원시 바이트 리스트를 읽습니다. 타임아웃 시 `{}` 반환. |
| `readStr([maxBytes [, timeoutMs]])` | `maxBytes`: `1..512` (기본 `512`)<br>`timeoutMs`: `0..60,000` (기본 `0`) | 문자열 | 완전한 UTF-8 문자 경계까지만 문자열로 읽습니다(분할된 한글/이모지 잔여 바이트는 버퍼에 보존). 잘못된 UTF-8이면 오류 발생(원시 `read()`로 회수 가능). |
| `readLine([timeoutMs])` | `timeoutMs`: `0..60,000` (기본 `0`) | 문자열 또는 `nil` | `\n` 또는 `\r\n`까지 한 줄을 읽고 줄바꿈 문자를 제거해 반환합니다. 타임아웃 시 `nil`을 반환하고 미완성 줄을 보존합니다. 줄바꿈 없이 수신 버퍼가 가득 차면 해당 511바이트를 비우고 `RX buffer full` 오류를 반환합니다. |
| `flush([timeoutMs])` | `timeoutMs`: `0..10,000` (기본 `500`) | 없음 | TX FIFO와 마지막 송신 비트가 완전히 전송될 때까지 대기합니다. |
| `clear()` | 없음 | 없음 | 수신 링 버퍼와 하드웨어 RX FIFO를 비웁니다. |
| `setBaud(baud)` | `baud`: `300..3,000,000` | 없음 | 전송 속도 변경. |
| `getBaud()` | 없음 | 숫자 | 실제 적용된 전송 속도(bps) 반환. |
| `getErrors([clear])` | `clear`: 불리언 (기본 `false`) | 딕셔너리 | `{ overflow, overrun, frame, parity, brk }` 누적 오류 카운터를 반환합니다. `clear = true`이면 읽은 뒤 0으로 초기화합니다. |
| `close()` | 없음 | 없음 | UART IRQ를 비활성화하고 컨트롤러와 핀을 해제합니다. |

#### 사용 예제: 줄 단위 명령 송수신

```sofia
let u = Uart(0, 1, 115200)

u.write("AT\r\n")
u.flush()

let line = u.readLine(500)
if line ~= nil then
    print("수신:", line)
else
    print("응답 타임아웃")
end

let errs = u.getErrors(true)
if errs.overflow > 0 or errs.overrun > 0 then
    print("수신 손실 발생:", errs)
end
```

---

### 4.8 `Pio` — RP2040 PIO1 상태머신

RP2040의 **`pio1` 블록** 상태머신(최대 4개)을 직접 제어합니다. (`pio0`은 내장 상태 LED / `rpp.Neopixel`용으로 예약되어 있습니다.)\
동일한 명령어 리스트로 여러 SM을 열면 32워드 명령어 메모리를 자동으로 공유(참조 카운팅)합니다.

#### 생성자
```sofia
Pio(program, config)
```
- `program`: 16비트 PIO 명령어 정수(`0..65535`) 리스트 (`1` ~ `31`개; Pico SDK 1.5.1 안전성을 위해 최대 31워드)
- `config`: 설정 딕셔너리 (아래 표 참고)

#### `config` 딕셔너리 키 목록

| 키 | 타입 | 기본값 | 설명 |
|---|---|---|---|
| `freq` | 숫자 | `1000000` | SM 클럭 주파수(Hz). 125 MHz 기준 약 `1,908 Hz` ~ `125 MHz` |
| `wrapTarget` | 정수 | `0` | `.wrap_target` 상대 주소 (`0..len-1`, 오프셋 자동 재배치) |
| `wrap` | 정수 | `len - 1` | `.wrap` 상대 주소 (`0..len-1`, 오프셋 자동 재배치) |
| `entry` | 정수 | `0` | 초기 시작 및 `restart()` 복귀 상대 주소 (`0..len-1`) |
| `outBase`, `outCount` | 정수 | 미사용 / `1` | `OUT` 핀 창 시작 번호(`0..29`)와 개수(`1..32`) |
| `setBase`, `setCount` | 정수 | 미사용 / `1` | `SET` 핀 창 시작 번호(`0..29`)와 개수(`1..5`) |
| `inBase`, `inCount` | 정수 | 미사용 / `1` | `IN` 핀 창 시작 번호(`0..29`)와 개수(`1..32`, 읽기 전용) |
| `sidesetBase`, `sidesetBits` | 정수 | 미사용 / `1` | side-set 핀 시작 번호(`0..29`)와 비트 수(`0..5`) |
| `sidesetOpt` | 불리언 | `false` | optional side-set 사용 여부 (`sidesetBits + sidesetOpt <= 5`) |
| `sidesetPindirs` | 불리언 | `false` | side-set을 핀 방향(`pindirs`)에 적용할지 여부 |
| `jmpPin` | 정수 | 미사용 | `JMP PIN` 조건 핀 번호(`0..29`, 읽기 전용) |
| `outShiftRight` | 불리언 | `false` | OSR 오른쪽 시프트 여부 (`false`=MSB 먼저 왼쪽 시프트) |
| `autopull` | 불리언 | `false` | OSR 자동 pull 활성화 |
| `pullThresh` | 정수 | `32` | autopull 임계 비트 수 (`1..32`) |
| `inShiftRight` | 불리언 | `false` | ISR 오른쪽 시프트 여부 |
| `autopush` | 불리언 | `false` | ISR 자동 push 활성화 |
| `pushThresh` | 정수 | `32` | autopush 임계 비트 수 (`1..32`) |
| `fifoJoin` | 문자열 | `'none'` | FIFO 결합 모드: `'none'`(TX 4 / RX 4), `'tx'`(TX 8), `'rx'`(RX 8) |
| `autoStart` | 불리언 | `false` | 생성 직후 상태머신 자동 시작 여부 |

> `out`, `set`, `sideset` 창의 핀은 `Pio`가 배타 점유하며 PIO1 기능으로 초기화됩니다. (`in`, `jmpPin`은 읽기 전용이므로 핀 기능을 바꾸지 않습니다.)

#### 메서드

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `start()` | 없음 | 없음 | 상태머신 실행을 시작합니다. |
| `stop()` | 없음 | 없음 | 상태머신 실행을 일시 정지합니다. |
| `restart()` | 없음 | 없음 | FIFO 비움 + 시프트 레지스터 초기화 + `entry` 주소로 PC를 복귀시킵니다. |
| `setFreq(hz)` | `hz`: 양수 | 없음 | 상태머신 클럭 주파수 변경. |
| `getFreq()` | 없음 | 숫자 | 실제 분주 적용된 클럭 주파수(Hz) 반환. |
| `put(word [, timeoutMs])` | `word`: `0..4294967295`<br>`timeoutMs`: `0..10,000` (기본 `250`) | 없음 | TX FIFO에 32비트 워드 1개를 푸시합니다 (`fifoJoin == 'rx'`이면 오류). |
| `putAll(words [, timeoutMs])` | `words`: uint32 리스트 (최대 `512`개)<br>`timeoutMs`: `0..10,000` (기본 `250`) | 없음 | 32비트 워드 리스트를 C 루프로 고속 일괄 푸시합니다. 타이밍이 중요한 스트림(WS2812 등)은 `put()` 루프 대신 `putAll()`을 사용하세요(느린 장시간 전송에서 원격 슬레이브 세션 유지를 원하면 작은 청크로 나누어 호출). |
| `get([timeoutMs])` | `timeoutMs`: `0..10,000` (기본 `0`) | 숫자 또는 `nil` | RX FIFO에서 32비트 워드 1개를 꺼냅니다. 타임아웃 시 `nil` (`fifoJoin == 'tx'`이면 오류). |
| `waitTxEmpty([timeoutMs])` | `timeoutMs`: `0..10,000` (기본 `250`) | 없음 | TX FIFO가 완전히 빌 때까지 대기합니다. |
| `txLevel()` | 없음 | 숫자 | 현재 TX FIFO에 쌓인 워드 수 (`0..8`). |
| `rxLevel()` | 없음 | 숫자 | 현재 RX FIFO에 쌓인 워드 수 (`0..8`). |
| `clearFifos()` | 없음 | 없음 | TX/RX FIFO를 비웁니다. |
| `exec(insn)` | `insn`: `0..65535` | 없음 | 16비트 PIO 명령어 1개를 즉시 실행합니다(`JMP` 주소는 프로그램 오프셋이 자동 가산됨). |
| `close()` | 없음 | 없음 | 상태머신을 정지·반환하고 출력 핀 및 미사용 프로그램 메모리를 해제합니다. |

#### 사용 예제: GP15에 1 kHz 사각파 출력하기

```sofia
-- PIO 어셈블리:
--   .wrap_target
--   set pins, 1    ; 0xE001
--   set pins, 0    ; 0xE000
--   .wrap
-- 2클럭당 1주기 -> freq = 2000 Hz => 1 kHz 사각파
let sq = Pio({ 0xE001, 0xE000 }, {
    freq = 2000,
    setBase = 15,
    setCount = 1
})

-- GP15를 출력 방향으로 설정 (set pindirs, 1 = 0xE081) 후 시작
sq.exec(0xE081)
sq.start()
sleep(1000)
```

---

## 5. 공통 자원 관리 및 주의사항

1. **종료 순서** — 정상 종료, 일반 실행 오류, IDE `STOP` 시 사용자 `onExit` 훅을 먼저 실행합니다. 이어서 드라이버의 `chaino.onDeviceExit` 훅을 실행하고 로컬 장치를 해제한 뒤 원격 세션을 종료합니다. 두 훅 목록은 각각 최대 32개이며, 각 목록 안에서는 최근에 등록한 함수부터 실행합니다.
2. **시간 제한** — 각 목록에 150 ms씩 배정합니다. 한 함수가 오류를 내도 남은 함수를 실행합니다. 시간이 소진되면 그 목록의 나머지 함수는 건너뜁니다. 이미 진행 중인 하드웨어 전송 등으로 실제 종료 시간이 길어질 수 있습니다.
3. **종료 경고** — 정리 실패나 시간 초과는 `LOCAL_CLEANUP_FAILED`, 원격 세션 정리 실패는 `REMOTE_CLEANUP_FAILED`로 표시합니다. 본문이 성공해도 정리 경고가 있으면 CLI 종료 코드는 3입니다. 실행 오류는 계속 코드 1로 보고합니다.
4. **장치 재사용** — 같은 핀이나 컨트롤러를 실행 중 다른 객체에 넘길 때에는 기존 객체의 `close()`를 호출하세요. 메모리 부족(OOM)이나 실행 전 중단에서는 스크립트 훅을 생략하고 펌웨어가 자원을 회수합니다. 전원 차단, 장치 통신 실패 등으로 외부 장치가 마지막 상태를 유지할 수 있습니다.

### 보드 진단

IDE의 보드 패널 또는 `python chaino.py --info --json`으로 확인합니다. v0.5.0부터 `LOADING`은 실행 준비 중, `STOPPING`은 종료 정리 중을 뜻합니다. 정리가 끝나야 다음 프로그램을 실행할 수 있습니다.

- **메모리** — VM 사용량, 메모리 풀 최대 사용량, 가장 큰 연속 여유 공간을 바이트로 표시합니다. 실기에서는 두 코어의 스택 사용량도 측정합니다. PC 시뮬레이터의 64비트 메모리 풀은 320 KiB, 실기 풀은 176 KiB입니다.
- **장치** — GPIO 소유자, PWM 슬라이스, PIO1 상태머신과 남은 명령어 공간을 확인할 수 있습니다. 실행 중에는 최근 표본, 종료 후에는 장치를 정리하기 직전의 표본을 표시합니다. 종료 직전의 점유 기록은 현재 사용 중인 핀이 아닙니다.
- **오류** — GPIO 이벤트 누락, UART 수신 누락, 표준 출력 누락 바이트, USB 전송 오류와 종료 사유를 표시합니다. 실기 스택 최대 사용량과 USB 통계는 부팅 후 누적값입니다.
