// Chaino plugin for sofia-ide (main process): registers the chaino run-core host,
// USB connection detection, I2C chain scan / address config, UF2 firmware flashing, templates, examples, and docs.
'use strict';

const fs = require('fs');
const path = require('path');
const { execFile } = require('child_process');
const { chainoHost, chainoLayout, HOST_ROOT } = require('../core/hosts/chaino.js');

function chainoProjectFiles(name) {
  return [
    ['config.sf', "const HOST = 'chaino'\n"],
    ['main.sf', [
      'import chaino as ch',
      '',
      'let hana = ch.Hana()',
      `print('${name} started on {hana.who()}!')`,
      'let led = hana.Pin(15, ch.OUT)',
      'while true do',
      '    led.write(true)',
      '    ch.sleep(500)',
      '    led.write(false)',
      '    ch.sleep(500)',
      'end',
      '',
    ].join('\n')],
  ];
}

function resolvePython(ctx) {
  const s = ctx && typeof ctx.settings === 'function' ? ctx.settings() : null;
  if (s && s.python) return s.python;
  if (process.env.SOFIA_PYTHON) return process.env.SOFIA_PYTHON;
  if (ctx && typeof ctx.bundled === 'function') {
    const b = ctx.bundled();
    const own = b ? path.join(b, 'python', 'python.exe') : '';
    if (process.platform === 'win32' && own && fs.existsSync(own)) return own;
  }
  if (ctx && ctx.core && typeof ctx.core.findPython === 'function') {
    const p = ctx.core.findPython();
    if (p) return p;
  }
  return process.platform === 'win32' ? 'python' : 'python3';
}

function runChainoTool(ctx, args, timeoutMs = 15000) {
  const py = resolvePython(ctx);
  const tool = path.join(HOST_ROOT, 'chaino.py');
  return new Promise((resolve) => {
    if (!fs.existsSync(tool)) {
      resolve({ code: 1, stdout: '', stderr: `chaino.py not found: ${tool}` });
      return;
    }
    const env = Object.assign({}, process.env, { PYTHONIOENCODING: 'utf-8', PYTHONUTF8: '1' });
    if (ctx && ctx.core && typeof ctx.core.resolveLayout === 'function' && typeof ctx.bundled === 'function') {
      const lay = ctx.core.resolveLayout(ctx.bundled());
      if (lay && lay.coreRoot) {
        env.SOFIA_SCRIPT_DIR = lay.coreRoot;
      }
    }
    execFile(py, ['-X', 'utf8', tool, ...args], { encoding: 'utf8', timeout: timeoutMs, env }, (err, stdout, stderr) => {
      resolve({
        code: err ? (typeof err.code === 'number' ? err.code : 1) : 0,
        stdout: stdout || '',
        stderr: stderr || (err ? err.message : ''),
      });
    });
  });
}

function createChainoPlugin(ctx) {
  const { dialog } = ctx;

  async function checkStatus(preferredPort) {
    const args = ['--status', '--json'];
    if (preferredPort) args.push('--port', String(preferredPort));
    const r = await runChainoTool(ctx, args, 10000);
    try {
      return JSON.parse(r.stdout.trim());
    } catch (_) {
      const uf2Hana = path.join(HOST_ROOT, 'build', 'sofia-chaino-hana.uf2');
      const uf2Pico = path.join(HOST_ROOT, 'build', 'sofia-chaino-pico.uf2');
      const uf2 = fs.existsSync(uf2Hana) ? uf2Hana : uf2Pico;
      return {
        status: 'disconnected',
        status_detail: 'disconnected',
        connected: false,
        uf2_ready: fs.existsSync(uf2),
        uf2_path: uf2,
        uf2_variants: {
          hana: { path: uf2Hana, ready: fs.existsSync(uf2Hana) },
          pico: { path: uf2Pico, ready: fs.existsSync(uf2Pico) },
        },
        ports: [],
        bootsel_drives: [],
        devices: [],
        foreign_boards: [],
        message: r.stderr.trim() || 'Chaino USB 상태 확인에 실패했습니다.',
      };
    }
  }

  async function flashUf2(opts = {}) {
    const args = ['--flash-uf2', '--json'];
    if (opts && opts.board) args.push('--board', String(opts.board));
    if (opts && opts.uf2Path) args.push('--uf2', String(opts.uf2Path));
    if (opts && opts.port) args.push('--port', String(opts.port));
    const r = await runChainoTool(ctx, args, 25000);
    try {
      return JSON.parse(r.stdout.trim());
    } catch (_) {
      return {
        ok: false,
        stage: 'error',
        message: r.stderr.trim() || '펌웨어 저장 중 알 수 없는 오류가 발생했습니다.',
      };
    }
  }

  async function pickUf2() {
    const r = await dialog.showOpenDialog(ctx.window(), {
      title: 'Chaino 펌웨어 파일(.uf2) 선택',
      defaultPath: path.join(HOST_ROOT, 'build'),
      properties: ['openFile'],
      filters: [{ name: 'Chaino RP2040 UF2 펌웨어 (*.uf2)', extensions: ['uf2'] }],
    });
    return r.canceled || !r.filePaths.length ? null : r.filePaths[0];
  }

  return {
    id: 'chaino',
    hosts: [chainoHost],
    hostNames: { chaino: 'Chaino (RP2040)' },
    web: {
      root: __dirname,
      scripts: ['chaino-renderer.js'],
      styles: ['chaino.css'],
    },
    ipc: {
      'chaino:status': (e, port) => checkStatus(port),
      'chaino:flashFirmware': (e, opts) => flashUf2(opts),
      'chaino:pickFirmware': () => pickUf2(),
      'chaino:stop': async (e, port) => {
        const args = ['--stop'];
        if (port) args.push('--port', String(port));
        const r = await runChainoTool(ctx, args, 8000);
        return { ok: r.code === 0, message: (r.stdout + r.stderr).trim() };
      },
      'chaino:erase': async (e, port) => {
        const args = ['--erase'];
        if (port) args.push('--port', String(port));
        const r = await runChainoTool(ctx, args, 10000);
        return { ok: r.code === 0, message: (r.stdout + r.stderr).trim() };
      },
      'chaino:bootsel': async (e, port) => {
        const args = ['--bootsel'];
        if (port) args.push('--port', String(port));
        const r = await runChainoTool(ctx, args, 8000);
        return { ok: r.code === 0, message: (r.stdout + r.stderr).trim() };
      },
      'chaino:scanI2c': async (e, port) => {
        const args = ['--scan-i2c', '--json'];
        if (port) args.push('--port', String(port));
        const r = await runChainoTool(ctx, args, 10000);
        try {
          return JSON.parse(r.stdout.trim());
        } catch (_) {
          return { ok: false, nodes: [], message: (r.stderr || r.stdout || '체인 스캔 실패').trim() };
        }
      },
      'chaino:setAddr': async (e, opts) => {
        const target = opts && opts.target ? `${opts.target}:` : '';
        const newAddr = opts && opts.newAddr ? String(opts.newAddr) : '';
        const args = ['--set-addr', `${target}${newAddr}`, '--json'];
        if (opts && opts.port) args.push('--port', String(opts.port));
        const r = await runChainoTool(ctx, args, 10000);
        try {
          return JSON.parse(r.stdout.trim());
        } catch (_) {
          return { ok: false, message: (r.stderr || r.stdout || '주소 저장 실패').trim() };
        }
      },
      'chaino:firmwareInfo': () => {
        const hana = path.join(HOST_ROOT, 'build', 'sofia-chaino-hana.uf2');
        const pico = path.join(HOST_ROOT, 'build', 'sofia-chaino-pico.uf2');
        return {
          hana: { exists: fs.existsSync(hana), path: hana, size: fs.existsSync(hana) ? fs.statSync(hana).size : 0 },
          pico: { exists: fs.existsSync(pico), path: pico, size: fs.existsSync(pico) ? fs.statSync(pico).size : 0 },
        };
      },
    },
    templates: { chaino: chainoProjectFiles },
    examples: { chaino: () => chainoLayout({ root: ctx.sofiaRoot, coreRoot: ctx.bundled() }).chainoExamples },
    libs: {},
    aiDocs: (docsRoot) => {
      const lay = chainoLayout({ root: docsRoot, coreRoot: docsRoot });
      return fs.existsSync(lay.chainoSpec) ? [lay.chainoSpec] : [];
    },
    aiExamples: (docsRoot) => {
      const lay = chainoLayout({ root: docsRoot, coreRoot: docsRoot });
      return fs.existsSync(lay.chainoExamples) ? [{ label: 'Chaino 예제', dir: lay.chainoExamples }] : [];
    },
  };
}

module.exports = { createChainoPlugin, chainoProjectFiles };
