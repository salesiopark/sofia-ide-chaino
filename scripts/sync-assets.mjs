// Syncs Monaco editor, Sofia language assets, and Chaino hostlist from sibling Sofia repos into ide-chaino/ui.
import fs from 'fs';
import path from 'path';
import { fileURLToPath } from 'url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ideRoot = path.resolve(__dirname, '..');
const sofiaRoot = path.resolve(ideRoot, '..');

function copyFile(src, dst) {
  if (!fs.existsSync(src)) {
    console.warn(`[skip] missing: ${src}`);
    return;
  }
  fs.mkdirSync(path.dirname(dst), { recursive: true });
  fs.copyFileSync(src, dst);
  console.log(`[copy] ${path.relative(sofiaRoot, src)} -> ${path.relative(ideRoot, dst)}`);
}

function copyDir(src, dst) {
  if (!fs.existsSync(src)) {
    console.warn(`[skip] missing dir: ${src}`);
    return;
  }
  fs.rmSync(dst, { recursive: true, force: true });
  fs.cpSync(src, dst, { recursive: true });
  console.log(`[sync] ${path.relative(sofiaRoot, src)} -> ${path.relative(ideRoot, dst)}`);
}

copyDir(
  path.join(sofiaRoot, 'sofia-ide', 'node_modules', 'monaco-editor', 'min', 'vs'),
  path.join(ideRoot, 'ui', 'vendor', 'monaco', 'vs'),
);
copyFile(path.join(sofiaRoot, 'sofia-ide', 'node_modules', 'marked', 'lib', 'marked.umd.js'), path.join(ideRoot, 'ui', 'vendor', 'marked.umd.js'));
copyFile(path.join(sofiaRoot, 'sofia-ide', 'node_modules', 'dompurify', 'dist', 'purify.min.js'), path.join(ideRoot, 'ui', 'vendor', 'purify.min.js'));
copyFile(path.join(sofiaRoot, 'sofia-ide', 'app', 'sofia-language.js'), path.join(ideRoot, 'ui', 'sofia-language.js'));
copyFile(path.join(sofiaRoot, 'sofia-ide', 'app', 'sofia-complete.js'), path.join(ideRoot, 'ui', 'sofia-complete.js'));
copyFile(path.join(sofiaRoot, 'sofia-ide', 'app', 'stdlib-api.json'), path.join(ideRoot, 'ui', 'stdlib-api.json'));
copyFile(path.join(sofiaRoot, 'sofia-ide', 'grammar', 'language-configuration.json'), path.join(ideRoot, 'ui', 'language-configuration.json'));
copyFile(path.join(sofiaRoot, 'sofia-ide', 'assets', 'icon.ico'), path.join(ideRoot, 'src-tauri', 'icons', 'icon.ico'));
copyFile(path.join(sofiaRoot, 'sofia-ide', 'assets', 'icon.png'), path.join(ideRoot, 'src-tauri', 'icons', 'icon.png'));
const localHostlist = path.join(ideRoot, 'sofia-host-chaino', 'hosts', 'chaino', 'hostlist.txt');
copyFile(
  fs.existsSync(localHostlist) ? localHostlist : path.join(sofiaRoot, 'sofia-host-chaino', 'hosts', 'chaino', 'hostlist.txt'),
  path.join(ideRoot, 'ui', 'chaino-hostlist.txt'),
);
