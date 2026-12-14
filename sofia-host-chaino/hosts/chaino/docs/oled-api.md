# Oled API 메뉴얼 (`oled` 모듈: 1.3" SPI OLED & `pixel` 스타일 Display/Shape)

`import oled` 로 불러와 **1.3인치 128×64 SPI OLED (`Chaino_Oled`, SH1106)** 모듈을 제어합니다.  
`pixel` 호스트와 동일한 **Display 객체(Retained-Mode)** 방식이며, `clear()`/`show()` 수동 루프 없이 **모듈 내부 고정 FPS(기본 30 FPS)**로 변경된 페이지만 자동 갱신됩니다.

---

## 1. 하드웨어 핀 배치 (`Chaino_Oled`, SPI0 @ 4 MHz)

| OLED 핀 | RP2040 핀 | 비고 |
|---|---|---|
| `SCK / SCL` | `GP6` | SPI0 SCK (4 MHz, SH1106 규격 준수) |
| `MOSI / SDA` | `GP7` | SPI0 TX |
| `CS` | `GP5` | Chip Select |
| `DC` | `GP4` | Data / Command |
| `RST / RES` | `GP14` | Hardware Reset |

> `GP2/3`(I²C1), `GP8`(M/S 스위치), `GP4~7`·`GP14`(OLED SPI0)는 시스템 예약 핀입니다.

---

## 2. 클래스 계층 및 색 규칙

```sofia
chaino.Chaino([addr])
 └── oled.Oled([addr])           -- OLED 보드 + 화면 + 팩토리

oled.Display                     -- 모든 표시 객체의 공통 부모 (직접 생성 불가)
 ├── oled.Shape                  -- 도형 공통 부모 (꼭짓점 3..12개 커스텀 도형 포함)
 │    ├── oled.Rect
 │    ├── oled.Circle
 │    ├── oled.RoundRect
 │    ├── oled.Polygon
 │    └── oled.Line
 ├── oled.Text                   -- 5x7 ASCII 텍스트 (줄바꿈·배수 확대)
 ├── oled.DotMap                 -- 최대 32x32 1비트(+투명) 스프라이트
 └── oled.Group                  -- 묶음 이동·회전·배율·숨김 (최대 깊이 4)
```

- **색 값**: `1` 또는 `true` (흰색/ON, 기본값), `0` 또는 `false` (검정/OFF), `nil` (투명/채우지 않음).
- **좌표**: 왼쪽 위 `(0, 0)`, 생성 기본 위치 화면 가운데 `(64, 32)`, 기본 기준점(anchor) `(0.5, 0.5)`.
- **체이닝**: 모든 setter는 `self`를 반환합니다 (`scr.Circle(5, 1).setXY(64, 32).setDx(40)`).

---

## 3. `oled.Oled([addr])` 메서드 (`chaino.Chaino` 상속)

```sofia
let scr = oled.Oled()       -- 로컬 Chaino_Oled 보드 (addr = 0)
let rem = oled.Oled(0x41)   -- I²C 슬레이브 Chaino_Oled 보드 (0x08..0x77)
```

| 메서드 | 설명 |
|---|---|
| `width()`, `height()` | 화면 크기 `128`, `64` 반환 |
| `setFps(fps)`, `getFps()` | 내부 갱신 FPS 설정 (`0..60`, 기본 `30`; `0`=수동 `flush()` 모드) |
| `setBg(c)`, `getBg()` | 배경색 `0`(검정, 기본) 또는 `1`(흰색) |
| `setContrast(v)` | 밝기 `0.0 .. 1.0` |
| `setInvert(on)` | 화면 반전 ON/OFF |
| `setRotation(deg)` | `0` 또는 `180`도 회전 |
| `setPower(on)` | 디스플레이 전원 ON/OFF |
| `freeze(on)` | 다수 객체 동시 수정 시 프레임 찢어짐 방지 (`false` 시 기준 시각 재설정) |
| `flush()` | 즉시 1프레임 렌더링 및 SPI 전송 |
| `clear()` | 화면의 모든 Display 객체 일괄 제거 |
| `getCount()` | 현재 활성 Display 객체 수 (최대 48) |
| `close()` | 모든 객체 해제 + 대기 화면(`CHAINO OLED`) 복귀 |

---

## 4. `oled.Display` 공통 메서드

| 분류 | 메서드 |
|---|---|
| **위치** | `setX(x)`, `getX()`, `setY(y)`, `getY()`, `setXY(x, y)` |
| **기준점** | `setAnchor(ax, ay)`, `setAnchorX(ax)`, `getAnchorX()`, `setAnchorY(ay)`, `getAnchorY()` |
| **변환** | `setRot(deg)`, `getRot()`, `setScale(s)`, `setScaleX(sx)`, `getScaleX()`, `setScaleY(sy)`, `getScaleY()` |
| **표시·순서** | `hide()`, `show()`, `isShown()`, `toFront()`, `toBack()`, `remove()` |
| **자동 애니메이션** | `setDx(v)`, `getDx()`, `setDy(v)`, `getDy()`, `setDrot(v)`, `getDrot()`, `stopMove()`, `blink(secs [, count])`, `stopBlink()` |

---

## 5. 개별 Display 클래스

- **`scr.Rect(w, h [, color])`**: `setWidth(w)`, `setHeight(h)`, `getWidth()`, `getHeight()`, `setColor`/`getColor`, `setLineColor`/`getLineColor`, `setLineWidth`/`getLineWidth`
- **`scr.Circle(r [, color])`**: `setRadius(r)`, `getRadius()`, `Shape` 색·테두리 메서드
- **`scr.RoundRect(w, h [, color])`**: `setWidth(w)`, `setHeight(h)`, `setCornerRadius(r)`, `getCornerRadius()`
- **`scr.Polygon(r, sides [, color])`**: `setRadius(r)`, `getRadius()`, `setSides(n)` (`3..12`), `getSides()`
- **`scr.Shape(points [, color])`**: `setPoints({{x,y}, ...})` (`3..12` 꼭짓점), `getPoints()`
- **`scr.Line(x1, y1, x2, y2 [, color])`**: `setFrom(x1, y1)`, `setTo(x2, y2)`, `setColor`, `setLineWidth`
- **`scr.Text(s [, color])`**: `setText(s)`, `getText()`, `setColor`, `getColor`, `setFont('basic' [, size])`, `setFontSize(8..48)`, `setWidth([w])`, `setLineSpacing(n)`, `getWidth()`, `getHeight()`
- **`scr.DotMap(rows)` / `scr.DotMap(w, h)`**: `point(x, y, c)`, `getPoint(x, y)`, `clear([c])`, `getWidth()`, `getHeight()` (최대 32×32)
- **`scr.Group()`**: `add(obj, ...)` (추가 시 자식 로컬 좌표를 `(0, 0)`으로 초기화), `clear()`, `getChild(k)` (0부터), `getNumChildren()`

---

## 6. 사용 예제

```sofia
import chaino as ch
import oled

let scr = oled.Oled(0x41)
scr.setFps(30)

scr.Rect(128, 64, nil).setLineColor(1)
scr.Text('CHAINO OLED', 1).setXY(64, 10)
let ball = scr.Circle(5, 1).setXY(64, 38).setDx(50).setDy(30)

while true do
    if ball.getX() <= 7 or ball.getX() >= 120 then ball.setDx(-ball.getDx()) end
    if ball.getY() <= 20 or ball.getY() >= 57 then ball.setDy(-ball.getDy()) end
    ch.sleep(30)
end
```
