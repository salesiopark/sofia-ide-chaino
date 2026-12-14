# Sofia Chaino IDE (`sofia-ide-chaino`)

**Chaino RP2040 전용 통합 개발 환경 (Tauri v2 + Rust 네이티브 코어 + Monaco 에디터)**

---

## 주요 구성

- **내장 Chaino 호스트 (`sofia-host-chaino/hosts/chaino/`)** — 단일 `sofia-ide-chaino` GitHub 저장소로 통합 관리
  - `firmware/`: RP2040 C 펌웨어 소스 전체
  - `build/`: `sofia-chaino-hana.uf2`, `sofia-chaino-pico.uf2`, `sim_chaino_hana.exe`, `sim_chaino.exe`, `hostlist_gen.exe`
  - `examples/chaino/` · `examples/hana/`: Chaino 클래스(4종) · Hana 클래스(10종) 예제 — 상단 **예제 → Chaino / Hana** 메뉴에서 즉시 열기
  - `docs/` · `doc/`: `chaino-api.md`, `hana-api.md` (상단 **API메뉴얼 → Chaino / Hana**로 에디터 창에 표시), `chaino모듈-명세.md` 및 설계 문서
  - `hostlist.txt`, `chaino.py`, `sofia_usbid.py`, `build.py`, `tests.py`
- **Rust 네이티브 Chaino 코어 (`src-tauri/src/chaino/`)**
  - `cobs.rs`: COBS 인코딩/디코딩 및 CRC32 프레임 코덱
  - `proto.rs`: Chaino 18종 USB CDC 바이너리 패킷 클라이언트 (`HELLO`, `GET_HOSTLIST`, `UPLOAD_*`, `RUN`, `STOP`, `ERASE`, `BOOTSEL`, `CHAIN_SCAN`, `CHAIN_SET_ADDR`, 실시간 스트리밍 모니터)
  - `usbid.rs`: Windows SetupAPI + cfgmgr32 기반 비침습 USB/COM/HID 보드 판별 (`RP2040` / `RP2350` / `ESP32` / `Teensy` / `UART 브리지` 구분 — 비-Chaino 포트는 절대 열지 않음)
  - `transport.rs`: Win32 직렬 포트 (`CreateFileW` + DTR/RTS) 및 로컬 시뮬레이터 (`sim_chaino_hana.exe`) 논블로킹 파이프 전송
  - `flash.rs`: 안전 UF2 플래싱 (Sofia CDC → BOOTSEL 자동 재부팅, RP2350 차단, 다중 BOOTSEL 보호, 재부팅 후 `board_id` 재확인)
  - `compiler.rs`: 1단계 임베디드/로컬 Python + `sofia-script/1-bytecode/run.py` 브리지 (`.sf → .sfc` 컴파일, 헤더/해시 검증, 오류 줄 파싱)
  - `workspace.rs`: 프로젝트 파일 탐색기, 새 Chaino 프로젝트 생성, 내장 예제(`01-blink` ~ `07-chain`) 목록
- **프론트엔드 UI (`ui/`)**
  - **Monaco 에디터**: Sofia 문법 하이라이팅(`sofia-language.js`), 다크 테마, 표준 라이브러리 + `chaino` 전체 클래스/메서드/상수 자동완성·시그니처 힌트·호버(`sofia-complete.js`, `chaino-api.js`)
  - **보드 & I²C 체인 사이드바**: 연결 상태 카드, 실시간 I²C 체인 스캔·슬레이브 주소 변경, STOP / Flash 초기화 / BOOTSEL / UF2 저장
  - **실시간 출력 & 문제 패널**: 보드/시뮬레이터 stdout·stderr 스트리밍, 컴파일 오류 클릭 시 해당 줄 점프

---

## 실행 및 빌드

```powershell
cd sofia-ide-chaino

# 자산 동기화 (sofia-ide / sofia-host-chaino 최신화 시)
npm run sync-assets

# 단위 테스트 + sim_chaino_hana.exe 통합 테스트
npm test

# 개발 실행 (IDE 창 띄우기)
npm run dev

# 최적화 릴리스 빌드 (CLI 창 없는 단독 GUI 실행 파일 -> out/ide-chaino.exe 자동 복사)
npm run build
```

- **CLI 창 없이 실행**: `npm run build` 후 `sofia-ide-chaino\Sofia-Chaino-IDE.lnk` 바로가기 또는 `sofia-ide-chaino\out\ide-chaino.exe`를 직접 더블클릭하면 콘솔 창 없이 GUI 창만 바로 실행됩니다. (`start-ide.bat`도 `out\ide-chaino.exe`가 있으면 콘솔 없이 즉시 실행 후 종료합니다.)

> 참고: `scripts/cargo-run.mjs`가 자동으로 `CARGO_TARGET_DIR`을 ASCII 임시 경로(`%TEMP%\ide-chaino-target`)로 지정하고, Windows GNU 툴체인 실행에 필요한 `WebView2Loader.dll`을 실행 파일 옆에 복사합니다. (한글 경로의 OneDrive 동기화 및 MinGW 링커 경로 오류를 함께 방지합니다.)

### 임베디드 Python (1단계 배포 구조)
개발 트리에서는 `sofia-ide` 내장 Python 또는 시스템 `python`을 자동 탐색합니다. 단독 배포 시 실행 파일 옆 `runtime/python/python.exe`와 `runtime/1-bytecode/` 및 `runtime/hosts/chaino/`를 배치하면 시스템 Python 없이 동작합니다.
