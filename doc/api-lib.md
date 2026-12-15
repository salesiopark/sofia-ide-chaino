# Sofia Chaino 표준 라이브러리 API 레퍼런스 (`api-lib`)

Chaino는 기본 하드웨어 클래스([api-core.md](./api-core.md): `Pin`, `Pwm`, `I2c`, `Spi`, `Uart`, `Pio` 등) 위에 **순수 SofiaScript로 작성된 표준 드라이버 라이브러리(`lib.*`)**를 번들로 제공합니다.\
컴파일러와 IDE가 번들 디렉터리(`sofia-host-chaino/hosts/chaino/lib/`)를 프로젝트의 가상 `lib/` 폴더로 자동 마운트하므로, 파일을 복사하지 않아도 바로 `import lib.<이름>`으로 불러올 수 있습니다.

> - 전역 기본 함수·상수·하드웨어 클래스: [api-core.md](./api-core.md)

---

## 목차

1. [라이브러리 임포트 및 오버라이드 규칙](#1-라이브러리-임포트-및-오버라이드-규칙)
2. [`lib.neopixel` — WS2812 / SK6812 RGB·RGBW LED](#2-libneopixel--ws2812--sk6812-rgbrgbw-led)
3. [`lib.servo` — 50 Hz RC 서보 모터](#3-libservo--50-hz-rc-서보-모터)
4. [직접 라이브러리 만들기](#4-직접-라이브러리-만들기)

---

## 1. 라이브러리 임포트 및 오버라이드 규칙

### 임포트 방식

```sofia
-- 1) 별칭 임포트 (권장)
import lib.neopixel as np
let strip = np.Neopixel(16, 8, np.GRB)

-- 2) 선택 임포트
import lib.neopixel (Neopixel, GRBW)
let stripW = Neopixel(15, 8, GRBW)
```

### 탐색 우선순위 (언어명세 §7.3.1)

1. **프로젝트 폴더의 `lib/<이름>/main.sf`**가 있으면 프로젝트 파일을 우선 사용합니다(번들 드라이버를 프로젝트별로 커스터마이즈할 때 유용).
2. 프로젝트에 없으면 **번들 `hosts/chaino/lib/<이름>/main.sf`**를 자동으로 마운트합니다.
3. 대소문자가 다른 폴더명(예: `lib/NeoPixel`)이 프로젝트에 있으면 명세에 따라 컴파일 오류가 발생합니다.
4. 사용한 라이브러리 코드만 바이트코드(`.sfc`)에 함께 컴파일되므로 **사용하지 않는 드라이버는 보드 메모리를 차지하지 않습니다.**

---

## 2. `lib.neopixel` — WS2812 / SK6812 RGB·RGBW LED

`Pio`(PIO1 상태머신, 15.2 MHz 5/5/9 타이밍 = 800 kHz) 위에 구현된 NeoPixel 드라이버입니다.\
여러 스트립을 열면 동일한 4워드 PIO 프로그램을 자동으로 공유합니다(최대 PIO1 SM 4개).

### 상수 (색순서)

| 상수 | 값 | 설명 |
|---|---|---|
| `np.GRB` | `10` | WS2812B 표준 3채널 색순서 (기본값) |
| `np.RGB` | `11` | RGB 3채널 색순서 |
| `np.GRBW` | `12` | SK6812 RGBW 4채널 색순서 (G-R-B-W) |
| `np.RGBW` | `13` | RGBW 4채널 색순서 (R-G-B-W) |

### 클래스: `np.Neopixel`

#### 생성자
```sofia
np.Neopixel(pin, count [, order])
```
- `pin`: GPIO 번호 (`0..29`, 보드 허용 핀; `Chaino_Hana`/`Chaino_Oled` 내장 LED는 `GP16`)
- `count`: LED 개수 (`1..256`)
- `order`: 색순서 상수 (`np.GRB` 기본값, `np.RGB`, `np.GRBW`, `np.RGBW`)

> 생성 시 기본 밝기는 `1.0`이며 즉시 소등(0,0,0) 프레임을 1회 전송합니다. 드라이버가 `chaino.onDeviceExit`에 `close()`를 등록하므로 정상 종료·일반 오류·`STOP` 시 소등 프레임을 전송합니다. 메모리 부족, 정리 시간 초과, 전원 차단 시에는 색상이 남을 수 있습니다.

#### 메서드

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `set(idx, r, g, b [, w])` | `idx`: `0..count-1`<br>`r, g, b, w`: `0..255` | 없음 | `idx`번 LED의 색상 버퍼를 설정합니다(`show()` 호출 시 반영). `w`는 `GRBW`/`RGBW`에서만 지정 가능. |
| `get(idx)` | `idx`: `0..count-1` | 리스트 | `idx`번 LED의 저장된 원본 색상을 `{r, g, b}` (또는 4채널 `{r, g, b, w}`) 리스트로 반환합니다. |
| `fill(r, g, b [, w])` | `r, g, b, w`: `0..255` | 없음 | 모든 LED 버퍼를 지정한 색으로 채웁니다. |
| `setBrightness(val)` | `val`: 숫자 (`0.0..1.0`) | 없음 | 전체 출력 밝기 배율을 설정합니다(원본 RGB 버퍼는 보존되고 `show()` 전송 시 곱해짐). |
| `getBrightness()` | 없음 | 숫자 | 현재 밝기 배율(`0.0..1.0`) 반환. |
| `getCount()` | 없음 | 숫자 | 설정된 LED 개수 반환. |
| `show()` | 없음 | 없음 | 버퍼의 색상을 LED 스트립으로 전송합니다(이전 전송 후 300 µs 래치 간격 자동 보장). |
| `close()` | 없음 | 없음 | 모든 LED를 소등한 뒤 PIO 상태머신과 핀을 해제합니다. |

#### 사용 예제 1: 기본 단색 점등 및 밝기 조절

```sofia
import lib.neopixel as np

let strip = np.Neopixel(16, 1)  -- 기본 np.GRB
strip.setBrightness(0.25)

let colors = {
    { 255, 0, 0 },     -- 빨강
    { 0, 255, 0 },     -- 초록
    { 0, 0, 255 },     -- 파랑
    { 0, 180, 255 }    -- 하늘
}

for c in colors do
    strip.fill(c[0], c[1], c[2])
    strip.show()
    sleep(500)
end
-- 종료 시 장치 훅으로 자동 소등 + 핀 해제
```

#### 사용 예제 2: 8개 스트립 개별 제어 & RGBW

```sofia
import lib.neopixel as np

let strip = np.Neopixel(15, 8, np.GRBW)
strip.setBrightness(0.3)

for i = 0, 7 do
    strip.fill(0, 0, 0, 0)
    strip.set(i, 255, 100, 0, 40)
    strip.show()
    sleep(100)
end
```

---

## 3. `lib.servo` — 50 Hz RC 서보 모터

`Pwm`(50 Hz = 20 ms 주기) 위에 구현된 표준 RC 서보 모터 드라이버입니다.

### 클래스: `sv.Servo`

#### 생성자
```sofia
sv.Servo(pin [, minUs [, maxUs [, maxAngle]]])
```
- `pin`: GPIO 번호
- `minUs`: 최소 각도(0°) 펄스 폭(µs), 기본값 `500` (`200 <= minUs < maxUs <= 3000`)
- `maxUs`: 최대 각도(`maxAngle`) 펄스 폭(µs), 기본값 `2500`
- `maxAngle`: 최대 회전 각도(도), 기본값 `180` (`0 < maxAngle <= 360`)

> 생성 시 자동으로 중앙 각도(`maxAngle / 2`, 기본 `90°`)로 이동하며, 내부적으로 `chaino.onDeviceExit`에 `close()`를 자동 등록합니다.

#### 메서드

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `setAngle(deg)` | `deg`: 숫자 (`0..maxAngle`) | 없음 | 지정한 각도(도)로 서보 위치를 설정합니다. |
| `getAngle()` | 없음 | 숫자 | 현재 설정된 각도(도)를 반환합니다. |
| `setPulseUs(us)` | `us`: 숫자 (`minUs..maxUs`) | 없음 | 펄스 폭(µs)을 직접 지정합니다(내부 각도 값도 함께 갱신). |
| `close()` | 없음 | 없음 | PWM 출력을 정지하고 핀을 해제합니다. |

> **참고**: 내부적으로 50 Hz `Pwm`을 사용하므로, 같은 RP2040 PWM 슬라이스를 공유하는 다른 핀도 50 Hz로 동작해야 합니다.

#### 사용 예제 1: 각도 스윕

```sofia
import lib.servo as sv

let servo = sv.Servo(15)

for deg = 0, 180, 30 do
    servo.setAngle(deg)
    print("각도:", servo.getAngle())
    sleep(400)
end

servo.setAngle(90)
sleep(400)
```

#### 사용 예제 2: 270° 서보 또는 커스텀 펄스 범위

```sofia
import lib.servo as sv

-- SG90 / 270도 서보 등 펄스 범위 직접 지정
let arm = sv.Servo(15, 500, 2500, 270)
arm.setAngle(135)
sleep(500)

-- 정밀 펄스 직접 제어 (1500 µs = 중앙)
arm.setPulseUs(1500)
sleep(500)
```

---

## 4. 직접 라이브러리 만들기

드라이버는 핀을 열기 전에 `ch.onDeviceExit(fn)`으로 정리 함수를 등록합니다. 생성 중 오류가 나면 확보한 자원을 되돌리고, 명시적으로 닫을 때는 장치를 해제한 다음 같은 함수에 ID를 넘겨 등록을 취소합니다. 사용자 `onExit`과 장치 훅에는 각각 150 ms가 배정됩니다. 자세한 내용은 [종료 순서와 경고](./api-core.md#5-공통-자원-관리-및-주의사항)를 참고하세요.

프로젝트 폴더 안에 `lib/<모듈명>/main.sf`를 만들면 `lib.neopixel`, `lib.servo`와 동일한 방식으로 재사용할 수 있습니다.

```text
my-project/
  main.sf
  lib/
    ultrasonic/
      main.sf
```

```sofia
-- lib/ultrasonic/main.sf
import chaino as ch

class Ultrasonic
    let _trig = nil
    let _echo = nil
    let _exitId = nil

    func init(trigPin, echoPin)
        self._exitId = ch.onDeviceExit(func() self.close() end)
        let ok, msg = pcall(func()
            self._trig = Pin(trigPin).setOutput(false)
            self._echo = Pin(echoPin).setInput()
        end)
        if not ok then
            self.close()
            error(msg)
        end
    end

    func readCm(timeoutMs = 30)
        self._trig.write(true)
        sleep(0.01)   -- 10 µs 트리거 펄스
        self._trig.write(false)

        let start = millis()
        while not self._echo.read() do
            if millis() - start > timeoutMs then return nil end
        end
        let t0 = millis()
        while self._echo.read() do
            if millis() - t0 > timeoutMs then return nil end
        end
        let dtMs = millis() - t0
        return dtMs * 17.15  -- (dtMs * 1000 µs) / 58.3
    end

    func close()
        if self._trig ~= nil then
            self._trig.close()
            self._trig = nil
        end
        if self._echo ~= nil then
            self._echo.close()
            self._echo = nil
        end
        if self._exitId ~= nil then
            ch.onDeviceExit(self._exitId)
            self._exitId = nil
        end
    end
end
```

```sofia
-- main.sf
import lib.ultrasonic as us

let sensor = us.Ultrasonic(14, 15)
for _ = 1, 5 do
    print("거리(cm):", sensor.readCm())
    sleep(200)
end
```
