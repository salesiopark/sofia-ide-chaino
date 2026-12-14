// Builds the Sofia + Chaino completion/signature/hover API table for sofia-complete.js.
/* global window */
'use strict';

(function () {
  const p = (name, type, optional = false) => ({ name, type, optional });
  const fn = (params, doc, returns = null) => ({ params, rest: false, doc, returns });

  function buildChainoModule() {
    const chainoBaseMethods = {
      getAddr: fn([], '보드/노드 I²C 주소 반환 (0=로컬 마스터, 0x08..0x77=원격 슬레이브)', 'num'),
      setAddr: fn([p('newAddr', 'num')], 'I²C 주소(0x08..0x77)를 Flash에 저장 (다음 리셋 시 적용)'),
      isLocal: fn([], '로컬 마스터 보드이면 true, 원격 슬레이브이면 false', 'bool'),
      who: fn([], "보드/모듈 식별 문자열 반환 (예: 'Chaino_Hana', 'Chaino_Pico')", 'str'),
      getVersion: fn([], "펌웨어 버전 문자열 반환 (예: '0.3.1')", 'str'),
      ping: fn([], '보드 연결 상태 확인 (true/false)', 'bool'),
      tempC: fn([], 'RP2040 온칩 온도(°C) 반환', 'num'),
      close: fn([], '보드 핸들 닫기'),
    };

    const hanaMethods = Object.assign({}, chainoBaseMethods, {
      Pin: fn(
        [p('pin', 'num'), p('mode', 'num', true), p('initialOut', 'bool', true)],
        'GPIO 핀 객체 생성 (mode 기본값: ch.IN)',
        'Pin',
      ),
      Adc: fn([p('pin', 'num')], 'ADC 입력 객체 생성 (Hana: GP26..29, Pico: GP26..28)', 'Adc'),
      Pwm: fn([p('pin', 'num'), p('freq', 'num', true)], 'PWM 출력 객체 생성 (기본 주파수 1000 Hz)', 'Pwm'),
      Neopixel: fn(
        [p('pin', 'num'), p('count', 'num'), p('order', 'num', true)],
        'NeoPixel LED 스트립 객체 생성 (기본 색순서: ch.GRB, 명시적 show() 방식)',
        'Neopixel',
      ),
      Tone: fn([p('pin', 'num')], '부저/음정 재생 Tone 객체 생성 (해당 PWM 슬라이스 독점)', 'Tone'),
    });

    return {
      importable: true,
      prefix: 'ch',
      functions: {
        sleep: fn([p('ms', 'num')], 'ms 밀리초 대기 (대기 중 Pin.onChange 콜백과 STOP 요청 처리)'),
        poll: fn([], '대기 없이 쌓인 로컬 Pin.onChange 콜백 즉시 처리'),
        millis: fn([], '부팅 이후 경과 시간(ms)', 'num'),
        micros: fn([], '부팅 이후 경과 시간(µs)', 'num'),
        memUsed: fn([], '현재 Sofia VM 사용 메모리(bytes)', 'num'),
        note: fn([p('name', 'str')], "음이름을 주파수(Hz)로 변환 (예: 'C4', 'A4', '도', '솔#5')", 'num'),
        scan: fn([], 'I²C1 체인(0x08..0x77) 스캔 후 응답한 슬레이브 주소 리스트 반환', 'list'),
      },
      constants: {
        OUT: { type: 'num', doc: 'GPIO 출력 모드 (0)' },
        IN: { type: 'num', doc: 'GPIO 입력 모드 (1)' },
        IN_PULL_UP: { type: 'num', doc: 'GPIO 풀업 입력 모드 (2)' },
        IN_PULL_DOWN: { type: 'num', doc: 'GPIO 풀다운 입력 모드 (3)' },
        GRB: { type: 'num', doc: 'NeoPixel 색순서 GRB (10, 기본값)' },
        RGB: { type: 'num', doc: 'NeoPixel 색순서 RGB (11)' },
        GRBW: { type: 'num', doc: 'NeoPixel 색순서 GRBW (12)' },
        RGBW: { type: 'num', doc: 'NeoPixel 색순서 RGBW (13)' },
      },
      classes: {
        Chaino: {
          parent: null,
          doc: 'Chaino 보드/노드 공통 기반 클래스 (addr 생략 또는 0=로컬, 0x08..0x77=원격 I²C 슬레이브)',
          init: fn([p('addr', 'num', true)], 'Chaino 보드 핸들 생성 (0=로컬, 0x08..0x77=원격 슬레이브)'),
          methods: chainoBaseMethods,
        },
        Hana: {
          parent: 'Chaino',
          doc: 'Chaino Hana/Pico 보드 I/O 팩토리 (Pin, Adc, Pwm, Neopixel, Tone)',
          init: fn([p('addr', 'num', true)], 'Hana 보드 핸들 생성 (0=로컬 마스터, 0x08..0x77=원격 슬레이브)'),
          methods: hanaMethods,
        },
        Pin: {
          parent: null,
          doc: 'GPIO 디지털 입출력 핀 (hana.Pin(pin, mode)로 생성)',
          init: fn([p('board', 'obj'), p('pin', 'num'), p('mode', 'num', true), p('initialOut', 'bool', true)], 'Pin 객체 생성'),
          methods: {
            read: fn([], '현재 핀 디지털 상태 읽기 (true=HIGH, false=LOW)', 'bool'),
            write: fn([p('value', 'bool')], '핀 디지털 출력 설정 (true=HIGH, false=LOW)'),
            toggle: fn([], '출력 핀 상태 반전'),
            setMode: fn([p('mode', 'num'), p('initOut', 'bool', true)], '핀 입출력 모드 변경'),
            getMode: fn([], '현재 핀 모드 상수 반환', 'num'),
            onChange: fn([p('fn', 'func', true)], '로컬 핀 상태 변화 시 호출할 콜백 등록 (생략 시 해제)'),
            close: fn([], '핀 자원 해제'),
          },
        },
        Adc: {
          parent: null,
          doc: '아날로그 입력 ADC (Hana: GP26..29, Pico: GP26..28)',
          init: fn([p('board', 'obj'), p('pin', 'num')], 'Adc 객체 생성'),
          methods: {
            read: fn([], '정규화된 아날로그 값 읽기 (0.0 .. 1.0)', 'num'),
            close: fn([], 'ADC 자원 해제'),
          },
        },
        Pwm: {
          parent: null,
          doc: 'PWM 펄스 폭 변조 출력 (기본 1000 Hz)',
          init: fn([p('board', 'obj'), p('pin', 'num'), p('freq', 'num', true)], 'Pwm 객체 생성'),
          methods: {
            setDuty: fn([p('duty', 'num')], '듀티 사이클 설정 (0.0 .. 1.0)'),
            getDuty: fn([], '현재 듀티 사이클 반환 (0.0 .. 1.0)', 'num'),
            setFreq: fn([p('hz', 'num')], 'PWM 주파수 설정 (8 .. 1,000,000 Hz)'),
            getFreq: fn([], '현재 PWM 주파수(Hz) 반환', 'num'),
            close: fn([], 'PWM 출력 해제'),
          },
        },
        Neopixel: {
          parent: null,
          doc: 'WS2812/NeoPixel LED 스트립 제어 (명시적 show() 방식)',
          init: fn([p('board', 'obj'), p('pin', 'num'), p('count', 'num'), p('order', 'num', true)], 'Neopixel 객체 생성'),
          methods: {
            set: fn([p('idx', 'num'), p('r', 'num'), p('g', 'num'), p('b', 'num'), p('w', 'num', true)], 'idx번 LED 색상 설정 (0..255)'),
            get: fn([p('idx', 'num')], 'idx번 LED 색상 리스트 반환', 'list'),
            fill: fn([p('r', 'num'), p('g', 'num'), p('b', 'num'), p('w', 'num', true)], '모든 LED를 지정 색으로 채우기'),
            setBrightness: fn([p('brightness', 'num')], '전체 밝기 설정 (0.0 .. 1.0)'),
            getBrightness: fn([], '현재 밝기 반환 (0.0 .. 1.0)', 'num'),
            getCount: fn([], 'LED 개수 반환', 'num'),
            show: fn([], '설정한 색상을 실제 LED 스트립으로 전송'),
            close: fn([], 'LED 소등 및 자원 해제'),
          },
        },
        Tone: {
          parent: null,
          doc: '피에조 부저 / 음정 재생기 (20..20,000 Hz)',
          init: fn([p('board', 'obj'), p('pin', 'num')], 'Tone 객체 생성'),
          methods: {
            play: fn([p('hz', 'num'), p('ms', 'num', true)], '지정 주파수(Hz) 재생 (ms 지정 시 하드웨어 알람으로 자동 정지)'),
            stop: fn([], '재생 즉시 정지'),
            close: fn([], '알람 및 PWM 슬라이스 회수'),
          },
        },
      },
    };
  }

  function mergeWithStdlib(stdApi) {
    const api = JSON.parse(JSON.stringify(stdApi || { modules: {}, colon: {}, basic: {}, globals: {} }));
    api.modules = api.modules || {};
    api.modules.chaino = buildChainoModule();
    return api;
  }

  window.ChainoApi = { buildChainoModule, mergeWithStdlib };
})();
