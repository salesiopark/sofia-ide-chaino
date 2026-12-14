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

## 2. 모듈 전역 함수 (`ch.*`)

| 함수 | 매개변수 | 반환 | 설명 |
|---|---|---|---|
| `ch.sleep(ms)` | `ms`: 숫자 (`0..86,400,000`) | 없음 | `ms` 밀리초 대기. 대기 중 로컬 `Pin.onChange` 콜백과 `STOP` 요청을 처리합니다. |
| `ch.poll()` | 없음 | 없음 | 대기하지 않고 쌓인 로컬 `Pin.onChange` 콜백만 즉시 처리합니다. |
| `ch.millis()` | 없음 | 숫자 | 부팅 이후 경과 시간(밀리초, ms). |
| `ch.micros()` | 없음 | 숫자 | 부팅 이후 경과 시간(마이크로초, µs). |
| `ch.memUsed()` | 없음 | 숫자 | 현재 Sofia VM이 사용 중인 메모리 크기(bytes). |
| `ch.note(name)` | `name`: 문자열 | 숫자 (Hz) | 음이름을 주파수(Hz)로 변환. 영문 `'C1'..'B8'`(`#`/`b`, 대문자) 또는 한글 `'도'..'시'`(기본 4옥타브, 예: `'솔#5'`). |
| `ch.scan()` | 없음 | 리스트 | I²C1 체인(`0x08..0x77`)을 스캔해 응답한 슬레이브 주소 리스트(예: `{0x40, 0x41}`)를 반환합니다. |

---

## 3. 모듈 구성 안내

- **`import chaino as ch`**: 공통 체인 함수(`sleep`, `poll`, `millis`, `micros`, `memUsed`, `note`, `scan`) 및 `ch.Chaino` 기반 클래스.
- **`import rpp`**: `rpp.Rp2040`, `rpp.Rp2350`, 장치 클래스(`Pin`, `Adc`, `Pwm`, `Neopixel`, `Tone`) 및 GPIO/NeoPixel 상수(`OUT`, `IN`, `IN_PULL_UP`, `IN_PULL_DOWN`, `GRB`, `RGB`, `GRBW`, `RGBW`).
- **`import hana`**: `hana.Hana` 보드 클래스(`rpp.Rp2040` 상속) 및 편의 상수 별칭(`hana.OUT`, `hana.GRB` 등).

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
| `getVersion()` | 없음 | 문자열 | 펌웨어 버전 문자열 반환 (예: `'0.4.0'`). |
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
