# sofia-host-chaino

Sofia 언어의 **Chaino RP2040 모듈형 보드 호스트** 저장소입니다.
`hosts/chaino/` 폴더가 독립된 **IDE 플러그인 패키지**(`sofia-plugin.json`)이며, `Chaino_Hana` (RP2040-Zero 기반, M/S 스위치·I²C 체인·GP16 NeoPixel·GP29 ADC3)와 일반 Raspberry Pi Pico(RP2040)를 모두 지원합니다.

| 호스트 (`id`) | 폴더 | 모듈 | 설명 |
|---|---|---|---|
| `chaino` | `hosts/chaino/` | `import chaino as ch` | Chaino RP2040 보드 호스트 (`Chaino` 기반 클래스 + `Hana` 서브클래스, `Pin`·`Adc`·`Pwm`·`Neopixel`·`Tone`·`note`·I²C 체인, 사전 빌드 `.uf2` 포함) |

## 기본 사용 예

```sofia
import chaino as ch

let hana = ch.Hana()              -- 로컬 보드 (addr = 0)
let led = hana.Pin(15, ch.OUT)
let bz  = hana.Tone(28)

led.write(true)
bz.play(ch.note('도'), 300)
ch.sleep(350)

-- I2C 체인 슬레이브 보드(주소 0x41) 제어
let sub = ch.Hana(0x41)
let subLed = sub.Pin(15, ch.OUT)
subLed.toggle()
```

## 구조

```
sofia-host-chaino/
  sofia-plugins.json        { "dir": "hosts" }: 패키지 컬렉션 표시
  hosts/
    chaino/                 Chaino IDE 플러그인 패키지 (id = chaino)
      sofia-plugin.json     패키지 매니페스트
      release.json          릴리스 패키징 규칙 ("repo": "salesiopark/sofia-host-chaino")
      chaino.py             컴파일·업로드·모니터링·USB/UF2·I2C 체인 CLI
      sofia_usbid.py        비침습 USB/HID 보드 판별기
      ide/                  sofia-ide 플러그인 (USB 상태, I2C 체인 관리, 펌웨어 저장)
      firmware/             RP2040 듀얼코어 펌웨어 C 소스 및 PC 시뮬레이터
      examples/             01-blink ~ 07-chain 예제
      docs/                 chaino 모듈 API 명세서
```

## 시험 및 빌드 (`hosts/chaino/`)

```powershell
python hosts/chaino/build.py                      # PC 시뮬레이터(sim_chaino, sim_chaino_hana)와 hostlist.txt 빌드
python hosts/chaino/tests.py                      # 통합 테스트 (로컬 I/O, Tone, Neopixel, USB 식별, S2 가상 I2C 버스 결함 주입)
python hosts/chaino/build.py --uf2 --board all    # 실보드 펌웨어 sofia-chaino-hana.uf2 & sofia-chaino-pico.uf2 빌드
```

## 라이선스

[MIT](LICENSE). 사전 빌드된 `.uf2`에는 Raspberry Pi Pico SDK (BSD-3-Clause) 및 TinyUSB (MIT) 런타임 코드가 링크되어 있습니다.
