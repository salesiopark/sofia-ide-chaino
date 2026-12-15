# Chaino API 메뉴얼 (`chaino` 모듈 & `ch.Chaino` 클래스)

`import chaino as ch` 로 불러와 **Chaino RP2040** 마스터 보드 및 I²C1 체인으로 연결된 확장 슬레이브 보드를 공통 인터페이스로 제어합니다.

---

## 1. 클래스 계층 구조

모든 Chaino 보드 및 확장 모듈 클래스는 공통 기반 클래스 **`ch.Chaino`**를 상속합니다.

```sofia
chaino.Chaino([addr])            -- 공통 보드/노드 제어 기반 클래스 (chaino 모듈)
 ├── rpp.Rp2040([addr])          -- RP2040 제어 보드 (rpp 모듈: Pin, Adc, Pwm, Neopixel, Tone)
 │    └── hana.Hana([addr])      -- Chaino Hana 보드 (hana 모듈, rpp.Rp2040 상속)
 └── rpp.Rp2350([addr])          -- RP2350 제어 보드 (rpp 모듈)
```

- `addr`를 생략하거나 `0`을 전달하면 **로컬 마스터 보드**에 연결합니다.
- `0x08` ~ `0x77` 주소를 전달하면 **I²C1 체인(GP2 SDA, GP3 SCL)**에 연결된 원격 슬레이브 보드에 연결합니다.

---

## 2. 전역 내장 함수 & `chaino` 모듈 함수

핵심 실행 제어·시간 유틸 **5종(`sleep`, `poll`, `millis`, `memUsed`, `onExit`)은 전역 내장 함수**로 등록되어 있어 `import chaino` 없이 바로 호출할 수 있습니다. (기존 호환을 위해 `ch.sleep()`처럼 `chaino` 모듈을 통해서도 동일하게 호출됩니다.)

| 전역 호출 | `ch.*` 호출 | 매개변수 | 반환 | 설명 |
|---|---|---|---|---|
| `sleep(ms)` | `ch.sleep(ms)` | `ms`: 숫자 (`0..86,400,000`, 소수 가능) | 없음 | `ms` 밀리초 대기(내부 µs 정밀도, 예: `sleep(0.5)`). 대기 중 로컬 `Pin.onChange` 콜백, OLED 갱신, `STOP` 요청을 처리합니다. |
| `poll()` | `ch.poll()` | 없음 | 없음 | 대기하지 않고 쌓인 로컬 `Pin.onChange` 콜백과 OLED 갱신을 즉시 처리합니다. |
| `millis()` | `ch.millis()` | 없음 | 숫자 (실수 ms) | 부팅 이후 경과 시간(µs 정밀도의 실수 밀리초, `µs / 1000.0`). |
| `memUsed()` | `ch.memUsed()` | 없음 | 숫자 | 현재 Sofia VM이 사용 중인 메모리 크기(bytes). |
| `onExit(fnOrId)` | `ch.onExit(fnOrId)` | 함수(등록) 또는 ID(해제) | 숫자 ID / 없음 | 프로그램 종료 직전(정상·일반 오류·`STOP`, 전체 150 ms) 역순(LIFO)으로 실행할 정리 함수를 등록·해제합니다. |
| — | `ch.onDeviceExit(fnOrId)` | 드라이버 정리 함수 또는 ID | 숫자 ID / 없음 | 사용자 훅 실행 후 별도 목록에서 역순 실행합니다. 두 목록은 각각 최대 32개, 전체 150 ms씩이며 OOM 시 생략됩니다. |
| — | `ch.note(name)` | `name`: 문자열 | 숫자 (Hz) | 음이름을 주파수(Hz)로 변환 (`import chaino (note)`로 선택 import 가능). 영문 `'C1'..'B8'`(`#`/`b`, 대문자) 또는 한글 `'도'..'시'`(기본 4옥타브, 예: `'솔#5'`). |
| — | `ch.scan()` | 없음 | 리스트 | I²C1 체인(`0x08..0x77`)을 스캔해 응답한 슬레이브 주소 리스트(예: `{0x40, 0x41}`) 반환 (`import chaino (scan)` 가능). |

---

## 3. 모듈 구성 안내

- **전역 내장 심볼 (`import` 불필요)**:
  - 유틸리티 함수 5종: `sleep`, `poll`, `millis`, `memUsed`, `onExit`
  - 로컬 핵심 하드웨어 클래스 8종: `Pin`, `Adc`, `Pwm`, `Tone`, `I2c`, `Spi`, `Uart`, `Pio`
  - 핀 상수 4종: `PULL_UP`, `PULL_DOWN`, `RISING`, `FALLING`
- **번들 SofiaScript 라이브러리 (`hosts/chaino/lib/`)**: `import lib.neopixel as np` (`np.Neopixel`, `np.GRB`/`RGB`/`GRBW`/`RGBW`), `import lib.servo as sv` (`sv.Servo`) 등.
- **`import chaino as ch`**: `ch.Chaino` 기반 클래스 및 `ch.scan()`, `ch.note()` (호환용 `ch.sleep` 등 5종 포함).
- **`import rpp`**: `rpp.Rp2040`, `rpp.Rp2350`, 보드 기반 장치 클래스(`rpp.Pin`, `rpp.Adc`, `rpp.Pwm`, `rpp.Neopixel`, `rpp.Tone`) 및 모듈 상수(`rpp.PULL_UP`, `rpp.GRB` 등).
- **`import hana`**: `hana.Hana` 보드 클래스(`rpp.Rp2040` 상속) 및 편의 상수 별칭(`hana.PULL_UP`, `hana.GRB` 등).
- **`import oled`**: `oled.Oled` 및 1.3" SPI OLED Display/Shape 클래스(`Rect`, `Circle`, `Text`, `DotMap`, `Group` 등).

---

## 4. `ch.Chaino` 클래스 메서드

### 생성자
```sofia
let master = ch.Chaino()        -- 로컬 마스터 보드 (addr = 0)
let slave  = ch.Chaino(0x41)    -- 원격 I²C 슬레이브 보드 (0x08..0x77)
```
> 원격 주소에 응답하는 슬레이브가 없으면 `ch.scan()` 결과 힌트와 함께 런타임 오류가 발생합니다.

### 메서드 목록

| 메서드 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `getAddr()` | 없음 | 숫자 | 보드 주소 반환 (`0`=로컬 마스터, `0x08..0x77`=원격 I²C 주소). |
| `isLocal()` | 없음 | 불리언 | 로컬 보드이면 `true`, 원격 슬레이브이면 `false`. |
| `who()` | 없음 | 문자열 | 보드/모듈 식별 문자열 반환 (예: `'Chaino_Hana'`, `'Chaino_Pico'`). |
| `getVersion()` | 없음 | 문자열 | 펌웨어 버전 문자열 반환 (예: `'0.5.0'`). |
| `ping()` | 없음 | 불리언 | 보드 통신 응답 확인 (`true` / `false`). |
| `tempC()` | 없음 | 숫자 | RP2040 온칩 온도 센서 값(°C). |
| `setAddr(newAddr)` | `newAddr`: `0x08..0x77` | 없음 | 새 I²C 주소를 Flash Config A/B에 저장합니다. **다음 리셋(전원 재인가) 후부터 적용**됩니다. 원격 노드에 열린 장치가 있으면 오류가 발생합니다. |
| `close()` | 없음 | 없음 | 보드 핸들을 닫습니다. 원격 슬레이브의 출력 정리는 프로그램 종료 또는 `STOP` 시 `SESSION_END`로 자동 수행됩니다. |

---

## 5. 사용 예제

### 보드 정보 확인 및 I²C 체인 스캔
```sofia
import chaino as ch

let master = ch.Chaino()
print("마스터:", master.who(), "fw:", master.getVersion(), "온도:", master.tempC())

for addr in ch.scan() do
    let node = ch.Chaino(addr)
    print("슬레이브:", node.getAddr(), node.who(), "ping:", node.ping())
    node.close()
end

master.close()
```

### `ch.Chaino` 상속 클래스 작성
```sofia
import chaino as ch

class StatusNode(ch.Chaino)
    let label = ''

    func init(label)
        super.init()
        self.label = label
    end

    func report()
        print("[{self.label}] {self.who()} ({self.tempC()}C)")
    end
end

let n = StatusNode("Master")
n.report()
n.close()
```
