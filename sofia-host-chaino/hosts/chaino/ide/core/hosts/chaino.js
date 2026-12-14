// Chaino run-core host descriptor (matches sofia-ide's registerHost contract).
'use strict';

const fs = require('fs');
const path = require('path');

const HOST_ROOT = path.resolve(__dirname, '..', '..', '..');
const HOST_IN_ASAR = /\.asar([\\/]|$)/i.test(HOST_ROOT);
const HOST_HAS_TOOL = !HOST_IN_ASAR && fs.existsSync(path.join(HOST_ROOT, 'chaino.py'));

function chainoLayout({ root, coreRoot }) {
  const chainoRoot = HOST_HAS_TOOL ? HOST_ROOT : path.join(coreRoot, 'hosts', 'chaino');
  return {
    chainoRoot,
    chainoPy: path.join(chainoRoot, 'chaino.py'),
    chainoHostlist: path.join(chainoRoot, 'hostlist.txt'),
    chainoUf2Hana: path.join(chainoRoot, 'build', 'sofia-chaino-hana.uf2'),
    chainoUf2Pico: path.join(chainoRoot, 'build', 'sofia-chaino-pico.uf2'),
    chainoExamples: path.join(chainoRoot, 'examples'),
    chainoSpec: path.join(chainoRoot, 'docs', 'chaino모듈-명세.md'),
  };
}

const TOOL_CANDIDATES = [['hosts', 'chaino', 'chaino.py']];

const chainoHost = {
  id: 'chaino',
  exe: 'chaino',
  toolCandidates: TOOL_CANDIDATES,
  toolPaths: HOST_HAS_TOOL ? [path.join(HOST_ROOT, 'chaino.py')] : [],
  tool: TOOL_CANDIDATES[0],
  importRe: /^import\s+chaino\b/m,
  confRe: /^\s*const\s+HOST\s*=\s*\(*\s*(?:'chaino'|"chaino")/m,
  missingRe: /module 'chaino' not found/,
  stop: {
    stdinLine: '\u0003',
    waitMs: 3500,
    warnExitCode: 3,
    warnMessage: '[chaino] 마스터 보드는 중단되었으나 일부 원격 슬레이브 정리에 실패했습니다. 위 주소의 원격 출력이 유지되고 있을 수 있으니 케이블 연결을 확인하거나 슬레이브를 리셋해 주세요.',
    failMessage: '[chaino] 보드 정지 확인에 실패했습니다. 보드 프로그램이 아직 실행 중일 수 있으니 [Chaino → 보드 실행 중단(STOP)] 또는 보드 리셋을 확인해 주세요.',
  },
  layout: chainoLayout,
};

function registerChaino(core) {
  core.registerHost(chainoHost);
  return core;
}

module.exports = { chainoHost, chainoLayout, registerChaino, HOST_ROOT };
