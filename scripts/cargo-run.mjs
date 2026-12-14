// Cross-shell wrapper for cargo commands:
// 1. Places CARGO_TARGET_DIR in an ASCII path outside OneDrive (avoids MinGW ld Unicode path issues & OneDrive thrashing).
// 2. Automatically copies WebView2Loader.dll next to the built executable for x86_64-pc-windows-gnu.
import fs from 'fs';
import os from 'os';
import path from 'path';
import { spawnSync } from 'child_process';
import { fileURLToPath } from 'url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ideRoot = path.resolve(__dirname, '..');
const manifestPath = path.join(ideRoot, 'src-tauri', 'Cargo.toml');
const targetDir = process.env.CARGO_TARGET_DIR || path.join(os.tmpdir(), 'ide-chaino-target');

const cargoBin = (() => {
  const homeCargo = path.join(os.homedir(), '.cargo', 'bin', process.platform === 'win32' ? 'cargo.exe' : 'cargo');
  return fs.existsSync(homeCargo) ? homeCargo : 'cargo';
})();

function findWebView2LoaderDll() {
  const regSrc = path.join(os.homedir(), '.cargo', 'registry', 'src');
  if (!fs.existsSync(regSrc)) return null;
  for (const idx of fs.readdirSync(regSrc)) {
    const idxDir = path.join(regSrc, idx);
    if (!fs.statSync(idxDir).isDirectory()) continue;
    for (const crate of fs.readdirSync(idxDir)) {
      if (crate.startsWith('webview2-com-sys-')) {
        const dll = path.join(idxDir, crate, 'x64', 'WebView2Loader.dll');
        if (fs.existsSync(dll)) return dll;
      }
    }
  }
  return null;
}

function ensureWebView2Dll(profile) {
  if (process.platform !== 'win32') return;
  const dllSrc = findWebView2LoaderDll();
  if (!dllSrc) return;
  const outDir = path.join(targetDir, profile);
  if (!fs.existsSync(outDir)) fs.mkdirSync(outDir, { recursive: true });
  const dst = path.join(outDir, 'WebView2Loader.dll');
  if (!fs.existsSync(dst)) {
    fs.copyFileSync(dllSrc, dst);
    console.log(`[ide-chaino] Copied WebView2Loader.dll -> ${dst}`);
  }
}

const args = process.argv.slice(2);
if (args.length === 0) {
  console.error('Usage: node scripts/cargo-run.mjs <test|build|run> [extra cargo args...]');
  process.exit(2);
}

const isRelease = args.includes('--release');
const profile = isRelease ? 'release' : 'debug';
ensureWebView2Dll(profile);

const dllDir = path.join(targetDir, profile);
const env = Object.assign({}, process.env, {
  CARGO_TARGET_DIR: targetDir,
  SOFIA_ROOT: process.env.SOFIA_ROOT || path.resolve(ideRoot, '..'),
  PATH: process.platform === 'win32' ? `${dllDir};${process.env.PATH || ''}` : process.env.PATH,
});

const cargoArgs = [args[0], '--manifest-path', manifestPath, ...args.slice(1)];
const res = spawnSync(cargoBin, cargoArgs, { stdio: 'inherit', env });
if ((res.status ?? 1) === 0 && args[0] === 'build' && isRelease) {
  const stageDir = path.join(ideRoot, 'out');
  fs.mkdirSync(stageDir, { recursive: true });
  const exeName = process.platform === 'win32' ? 'ide-chaino.exe' : 'ide-chaino';
  const builtExe = path.join(dllDir, exeName);
  if (fs.existsSync(builtExe)) {
    const dstExe = path.join(stageDir, exeName);
    try {
      fs.copyFileSync(builtExe, dstExe);
      console.log(`[ide-chaino] Staged release binary -> ${dstExe}`);
    } catch (err) {
      if (err && (err.code === 'EBUSY' || err.code === 'EPERM')) {
        console.warn(`[ide-chaino] 경고: ${dstExe}가 실행 중이라 덮어쓰지 못했습니다. 실행 중인 IDE 창을 닫은 뒤 다시 복사해 주세요. (원본: ${builtExe})`);
      } else {
        throw err;
      }
    }
  }
  const builtDll = path.join(dllDir, 'WebView2Loader.dll');
  if (fs.existsSync(builtDll)) {
    const dstDll = path.join(stageDir, 'WebView2Loader.dll');
    try {
      fs.copyFileSync(builtDll, dstDll);
      console.log(`[ide-chaino] Staged WebView2Loader.dll -> ${dstDll}`);
    } catch (err) {
      if (!(err && (err.code === 'EBUSY' || err.code === 'EPERM'))) throw err;
    }
  }
}
process.exit(res.status ?? 1);
