/* global window, document, require, fetch */
'use strict';

(async function () {
  const tauri = window.__TAURI__ || {};
  const invoke = tauri.core ? tauri.core.invoke : async () => { throw new Error('Tauri IPC unavailable'); };
  const listen = tauri.event ? tauri.event.listen : async () => () => {};
  const dialogOpen = tauri.dialog ? tauri.dialog.open : null;

  // ---------------- DOM Refs ----------------
  const $ = (id) => document.getElementById(id);
  const elMenubarItems = $('menubar-items');
  const elMenuDropdown = $('menu-dropdown');
  const elMenuSubmenu = $('menu-submenu');
  const elSidebar = $('sidebar');
  const elFolderName = $('folder-name');
  const elTree = $('tree');
  const elBoardBody = $('board-panel-body');
  const elLibBody = $('lib-panel-body');
  const elTabs = $('tabs');
  const elMdBar = $('md-bar');
  const elMdName = $('md-name');
  const elMdView = $('md-view');
  const elMdBody = $('md-body');
  const btnMdView = $('btn-md-view');
  const btnMdEdit = $('btn-md-edit');
  const elEditor = $('editor');
  const elWelcome = $('welcome');
  const elPanel = $('panel');
  const elOutputWrap = $('output-wrap');
  const elOutput = $('output');
  const elProblems = $('problems');
  const elProblemCount = $('problem-count');
  const elMemBadge = $('panel-mem-badge');
  const elStatus = $('status');
  const elStatusLeft = $('status-left');
  const elStatusRight = $('status-right');
  const elTargetFile = $('target-file');

  const btnOpenFolder = $('btn-open-folder');
  const btnNewProject = $('btn-new-project');
  const btnNewFile = $('btn-new-file');
  const btnSave = $('btn-save');
  const btnRunBoard = $('btn-run-board');
  const btnRunSim = $('btn-run-sim');
  const btnCompile = $('btn-compile');
  const btnStop = $('btn-stop');
  const btnChainoStatus = $('btn-chaino-status');
  const btnChainoFlash = $('btn-chaino-flash');
  const btnToggleSidebar = $('btn-toggle-sidebar');
  const btnTogglePanel = $('btn-toggle-panel');
  const btnClearOutput = $('btn-clear-output');

  const modalBackdrop = $('modal-backdrop');
  const modalTitle = $('modal-title');
  const modalBody = $('modal-body');
  const modalActions = $('modal-actions');

  // ---------------- State ----------------
  let monacoApi = null;
  let editor = null;
  let sofiaCompleteApi = null;
  let envInfo = null;
  let workspaceRoot = null;
  let collapsedDirs = new Set();
  const tabs = new Map(); // path -> { path, name, model, savedText, dirty }
  let activePath = null;
  let isRunning = false;
  let lastBoardStatus = null;
  let lastScanNodes = [];
  let lastScanMsg = '';
  let lastDiagnostics = [];
  let cachedExamples = [];
  let cachedManuals = [];
  let cachedLibs = []; // { name, description, importLine, source: 'project'|'bundled', path, overrides }
  let libLoadSeq = 0;
  const menuTriggers = new Map();
  let activeSideView = 'files';
  let openMenuId = null;

  // ---------------- Utilities ----------------
  const baseName = (p) => String(p || '').replace(/[\\/]+$/, '').split(/[\\/]/).pop() || p;
  const normPath = (p) => String(p || '').replace(/\\/g, '/').toLowerCase();

  function setStatus(text, running = isRunning) {
    elStatusLeft.textContent = text;
    elStatus.classList.toggle('running', !!running);
  }

  function updateStatusRight() {
    const parts = [];
    if (editor && activePath) {
      const pos = editor.getPosition();
      if (pos) parts.push(`줄 ${pos.lineNumber}, 열 ${pos.column}`);
    }
    if (envInfo) {
      parts.push(envInfo.python_is_embedded ? 'Python: 내장' : 'Python: 시스템');
    }
    elStatusRight.textContent = parts.join('  |  ');
  }

  function appendOutput(text, stream = 'stdout') {
    const span = document.createElement('span');
    if (stream === 'stderr') span.className = 'stderr';
    else if (stream === 'info') span.className = 'info';
    span.textContent = text;
    elOutput.appendChild(span);
    elOutput.scrollTop = elOutput.scrollHeight;
  }

  function clearOutput() {
    elOutput.textContent = '';
    elMemBadge.textContent = '';
  }

  function showPanelTab(tabName) {
    if (elPanel.hidden) {
      elPanel.hidden = false;
      $('split-panel').hidden = false;
      btnTogglePanel.classList.add('on');
    }
    for (const b of document.querySelectorAll('#panel-tabs button')) {
      b.classList.toggle('on', b.dataset.tab === tabName);
    }
    elOutputWrap.hidden = tabName !== 'output';
    elProblems.hidden = tabName !== 'problems';
    if (editor) editor.layout();
  }

  function updateButtons() {
    const hasWs = !!workspaceRoot;
    const activeTab = activePath ? tabs.get(activePath) : null;
    const runnable = getRunnableFile();
    btnNewFile.disabled = !hasWs;
    btnSave.disabled = !activeTab || !activeTab.dirty;
    btnRunBoard.disabled = !runnable || isRunning;
    btnRunSim.disabled = !runnable || isRunning;
    btnCompile.disabled = !runnable || isRunning;
    btnStop.disabled = !isRunning && !(lastBoardStatus && lastBoardStatus.status === 'sofia');
    elTargetFile.textContent = runnable ? baseName(runnable) : '';
  }

  function getRunnableFile() {
    if (activePath && activePath.toLowerCase().endsWith('.sf')) return activePath;
    for (const p of tabs.keys()) {
      if (baseName(p).toLowerCase() === 'main.sf') return p;
    }
    if (workspaceRoot) {
      return workspaceRoot.replace(/[\\/]+$/, '') + '\\main.sf';
    }
    return null;
  }

  // ---------------- Modal ----------------
  function closeModal() {
    modalBackdrop.hidden = true;
    modalBody.innerHTML = '';
    modalActions.innerHTML = '';
  }

  function openModal({ title, bodyEl, actions = [] }) {
    modalTitle.textContent = title || '';
    modalBody.innerHTML = '';
    if (typeof bodyEl === 'string') {
      modalBody.textContent = bodyEl;
    } else if (bodyEl) {
      modalBody.appendChild(bodyEl);
    }
    modalActions.innerHTML = '';
    for (const a of actions) {
      const btn = document.createElement('button');
      btn.className = 'tb-btn' + (a.primary ? ' btn-primary' : '');
      btn.textContent = a.label;
      btn.addEventListener('click', () => a.onClick && a.onClick());
      modalActions.appendChild(btn);
    }
    modalBackdrop.hidden = false;
  }

  modalBackdrop.addEventListener('click', (e) => {
    if (e.target === modalBackdrop) closeModal();
  });

  // ---------------- Monaco Setup ----------------
  async function initMonaco() {
    const [stdApi, langConf] = await Promise.all([
      fetch('stdlib-api.json').then((r) => r.json()).catch(() => ({})),
      fetch('language-configuration.json').then((r) => r.json()).catch(() => ({})),
    ]);
    sofiaCompleteApi = window.ChainoApi.mergeWithStdlib(stdApi);

    return new Promise((resolve) => {
      require.config({ paths: { vs: 'vendor/monaco/vs' } });
      require(['vs/editor/editor.main'], async (monaco) => {
        monacoApi = monaco;
        await window.SofiaLanguage.register(monaco, {
          configJson: langConf,
          grammar: 'monarch',
        });
        window.SofiaComplete.register(monaco, () => sofiaCompleteApi);

        editor = monaco.editor.create(elEditor, {
          value: '',
          language: 'sofia',
          theme: 'sofia-dark',
          automaticLayout: true,
          fontFamily: 'Consolas, "D2Coding", "Malgun Gothic", monospace',
          fontSize: 14,
          tabSize: 4,
          insertSpaces: true,
          minimap: { enabled: false },
          scrollBeyondLastLine: false,
          renderWhitespace: 'selection',
          quickSuggestions: { other: true, comments: false, strings: false },
        });

        editor.onDidChangeCursorPosition(() => updateStatusRight());
        resolve();
      });
    });
  }

  // ---------------- Tabs & Files ----------------
  function renderTabs() {
    elTabs.innerHTML = '';
    for (const [p, t] of tabs.entries()) {
      const div = document.createElement('div');
      div.className = 'tab' + (p === activePath ? ' active' : '') + (t.dirty ? ' dirty' : '');
      div.title = p;
      const lbl = document.createElement('span');
      lbl.textContent = t.name;
      const cls = document.createElement('span');
      cls.className = 'close';
      cls.title = '닫기';
      cls.addEventListener('click', (e) => {
        e.stopPropagation();
        closeTab(p);
      });
      div.appendChild(lbl);
      div.appendChild(cls);
      div.addEventListener('click', () => activateTab(p));
      elTabs.appendChild(div);
    }
    elWelcome.hidden = tabs.size > 0;
    updateButtons();
  }

  function renderMarkdownHtml(mdText) {
    if (window.marked && typeof window.marked.parse === 'function') {
      const raw = window.marked.parse(mdText || '', { gfm: true, breaks: false });
      return window.DOMPurify ? window.DOMPurify.sanitize(raw) : raw;
    }
    const pre = document.createElement('pre');
    pre.textContent = mdText || '';
    return pre.outerHTML;
  }

  function syncMarkdownPane() {
    const t = activePath ? tabs.get(activePath) : null;
    if (!t || !t.isMd) {
      elMdBar.hidden = true;
      elMdView.hidden = true;
      elEditor.hidden = false;
      if (editor) editor.layout();
      return;
    }
    elMdBar.hidden = false;
    elMdName.textContent = t.name;
    const isView = t.mdMode !== 'edit';
    btnMdView.classList.toggle('on', isView);
    btnMdEdit.classList.toggle('on', !isView);
    if (isView) {
      elMdBody.innerHTML = renderMarkdownHtml(t.model.getValue());
      elEditor.hidden = true;
      elMdView.hidden = false;
      elMdView.scrollTop = 0;
    } else {
      elMdView.hidden = true;
      elEditor.hidden = false;
      if (editor) {
        editor.layout();
        editor.focus();
      }
    }
  }

  function setActiveMdMode(mode) {
    const t = activePath ? tabs.get(activePath) : null;
    if (!t || !t.isMd) return;
    t.mdMode = mode;
    syncMarkdownPane();
  }

  function activateTab(p) {
    if (!tabs.has(p)) return;
    activePath = p;
    const t = tabs.get(p);
    editor.setModel(t.model);
    renderTabs();
    syncMarkdownPane();
    if (!t.isMd) editor.focus();
    highlightActiveTreeRow();
    updateStatusRight();
    applyMarkersForModel(p, t.model);
  }

  async function openFile(filePath, lineNumber = null, opts = {}) {
    if (!filePath) return;
    if (tabs.has(filePath)) {
      const existing = tabs.get(filePath);
      if (opts.displayName) existing.name = opts.displayName;
      if (opts.mdMode && existing.isMd) existing.mdMode = opts.mdMode;
      activateTab(filePath);
      if (lineNumber && (!existing.isMd || existing.mdMode === 'edit')) {
        editor.revealLineInCenter(lineNumber);
        editor.setPosition({ lineNumber, column: 1 });
      }
      return;
    }
    try {
      const text = await invoke('ws_read_file', { path: filePath });
      const lower = filePath.toLowerCase();
      const isMd = lower.endsWith('.md');
      const lang = lower.endsWith('.sf')
        ? 'sofia'
        : lower.endsWith('.json')
          ? 'json'
          : isMd
            ? 'markdown'
            : 'plaintext';
      const model = monacoApi.editor.createModel(text, lang);
      const entry = {
        path: filePath,
        name: opts.displayName || baseName(filePath),
        model,
        savedText: text,
        dirty: false,
        isMd,
        mdMode: isMd ? (opts.mdMode || 'view') : 'edit',
      };
      model.onDidChangeContent(() => {
        const nowDirty = model.getValue() !== entry.savedText;
        if (nowDirty !== entry.dirty) {
          entry.dirty = nowDirty;
          renderTabs();
        }
      });
      tabs.set(filePath, entry);
      activateTab(filePath);
      if (lineNumber && (!isMd || entry.mdMode === 'edit')) {
        editor.revealLineInCenter(lineNumber);
        editor.setPosition({ lineNumber, column: 1 });
      }
    } catch (err) {
      appendOutput(`[오류] ${err}\n`, 'stderr');
      showPanelTab('output');
    }
  }

  async function saveTab(p = activePath) {
    if (!p || !tabs.has(p)) return true;
    const t = tabs.get(p);
    const val = t.model.getValue();
    try {
      await invoke('ws_write_file', { path: p, content: val });
      t.savedText = val;
      t.dirty = false;
      renderTabs();
      setStatus(`저장됨: ${t.name}`);
      return true;
    } catch (err) {
      appendOutput(`[저장 실패] ${err}\n`, 'stderr');
      return false;
    }
  }

  async function saveAllDirty() {
    for (const [p, t] of tabs.entries()) {
      if (t.dirty) {
        const ok = await saveTab(p);
        if (!ok) return false;
      }
    }
    return true;
  }

  function closeTab(p) {
    const t = tabs.get(p);
    if (!t) return;
    if (t.dirty) {
      openModal({
        title: '저장하지 않은 변경 내용',
        bodyEl: `${t.name} 파일에 저장하지 않은 변경이 있습니다. 저장하고 닫을까요?`,
        actions: [
          {
            label: '저장 후 닫기',
            primary: true,
            onClick: async () => {
              closeModal();
              if (await saveTab(p)) forceCloseTab(p);
            },
          },
          {
            label: '저장 안 함',
            onClick: () => {
              closeModal();
              forceCloseTab(p);
            },
          },
          { label: '취소', onClick: () => closeModal() },
        ],
      });
      return;
    }
    forceCloseTab(p);
  }

  function forceCloseTab(p) {
    const t = tabs.get(p);
    if (!t) return;
    t.model.dispose();
    tabs.delete(p);
    if (activePath === p) {
      const next = tabs.keys().next().value || null;
      activePath = next;
      if (next) editor.setModel(tabs.get(next).model);
    }
    renderTabs();
    syncMarkdownPane();
    highlightActiveTreeRow();
  }

  // ---------------- Workspace Tree ----------------
  function highlightActiveTreeRow() {
    for (const r of elTree.querySelectorAll('.tree-row')) {
      r.classList.toggle('active', r.dataset.path === activePath);
    }
  }

  function renderTreeNodes(nodes, depth, container) {
    for (const n of nodes) {
      const row = document.createElement('div');
      row.className = 'tree-row'
        + (n.generated ? ' generated' : '')
        + (!n.is_dir && n.name.toLowerCase().endsWith('.sf') ? ' sf' : '')
        + (n.path === activePath ? ' active' : '');
      row.style.paddingLeft = `${8 + depth * 14}px`;
      row.dataset.path = n.path;

      const twisty = document.createElement('span');
      twisty.className = 'tree-twisty';
      if (n.is_dir) {
        const isClosed = collapsedDirs.has(n.path);
        twisty.textContent = isClosed ? '▸' : '▾';
      } else {
        twisty.textContent = n.name.toLowerCase().endsWith('.sf') ? '◈' : '·';
      }
      const nameSpan = document.createElement('span');
      nameSpan.textContent = n.name;
      row.appendChild(twisty);
      row.appendChild(nameSpan);

      row.addEventListener('click', () => {
        if (n.is_dir) {
          if (collapsedDirs.has(n.path)) collapsedDirs.delete(n.path);
          else collapsedDirs.add(n.path);
          refreshTree();
        } else {
          openFile(n.path);
        }
      });

      container.appendChild(row);
      if (n.is_dir && !collapsedDirs.has(n.path) && n.children && n.children.length) {
        renderTreeNodes(n.children, depth + 1, container);
      }
    }
  }

  async function refreshTree() {
    if (!workspaceRoot) {
      elFolderName.textContent = '프로젝트 없음';
      elTree.innerHTML = '<div style="padding:12px;color:#8a8a8a;font-size:12px;">[폴더 열기] 또는 상단 [예제] 메뉴에서 프로젝트를 여세요.</div>';
      return;
    }
    elFolderName.textContent = baseName(workspaceRoot);
    elFolderName.title = workspaceRoot;
    try {
      const entries = await invoke('ws_read_tree', { root: workspaceRoot });
      elTree.innerHTML = '';
      renderTreeNodes(entries, 0, elTree);
    } catch (err) {
      elTree.innerHTML = `<div style="padding:10px;color:#f48771;">${err}</div>`;
    }
  }

  async function openFolder(dirPath) {
    if (!dirPath) return;
    workspaceRoot = dirPath;
    collapsedDirs = new Set();
    await refreshTree();
    switchSideView('files');
    const mainSf = dirPath.replace(/[\\/]+$/, '') + '\\main.sf';
    try {
      await openFile(mainSf);
    } catch (_) {
      // main.sf might not exist in arbitrary folder
    }
    setStatus(`프로젝트 열림: ${baseName(dirPath)}`);
    updateButtons();
  }

  async function promptOpenFolder() {
    if (!dialogOpen) return;
    const picked = await dialogOpen({ directory: true, multiple: false, title: 'Chaino 프로젝트 폴더 열기' });
    if (picked && typeof picked === 'string') {
      await openFolder(picked);
    }
  }

  function promptNewFile() {
    if (!workspaceRoot) return;
    const wrap = document.createElement('div');
    const lbl = document.createElement('div');
    lbl.textContent = `새 파일 경로 (${baseName(workspaceRoot)} 기준):`;
    const input = document.createElement('input');
    input.type = 'text';
    input.className = 'chaino-input';
    input.style.width = '100%';
    input.style.marginTop = '8px';
    input.value = 'helper.sf';
    const errEl = document.createElement('div');
    errEl.style.color = '#f48771';
    errEl.style.marginTop = '6px';
    wrap.append(lbl, input, errEl);

    const submit = async () => {
      const rel = input.value.trim();
      if (!rel) return;
      const full = workspaceRoot.replace(/[\\/]+$/, '') + '\\' + rel.replace(/\//g, '\\');
      try {
        await invoke('ws_create_file', { path: full, content: '' });
        closeModal();
        await refreshTree();
        await openFile(full);
      } catch (e) {
        errEl.textContent = String(e);
      }
    };
    input.addEventListener('keydown', (e) => { if (e.key === 'Enter') submit(); });
    openModal({
      title: '새 파일 만들기',
      bodyEl: wrap,
      actions: [
        { label: '만들기', primary: true, onClick: submit },
        { label: '취소', onClick: closeModal },
      ],
    });
    setTimeout(() => input.select(), 20);
  }

  function promptNewProject() {
    const wrap = document.createElement('div');
    let parentDir = workspaceRoot ? workspaceRoot.replace(/[\\/][^\\/]+$/, '') : (envInfo ? envInfo.sofia_root : '');

    const row = document.createElement('div');
    row.className = 'chaino-inline';
    const pathSpan = document.createElement('span');
    pathSpan.className = 'chaino-path';
    pathSpan.style.flex = '1';
    pathSpan.textContent = `위치: ${parentDir || '(폴더 선택 필요)'}`;
    const pickBtn = document.createElement('button');
    pickBtn.className = 'tb-btn';
    pickBtn.textContent = '위치 변경...';
    pickBtn.addEventListener('click', async () => {
      if (!dialogOpen) return;
      const picked = await dialogOpen({ directory: true, multiple: false, title: '프로젝트를 생성할 상위 폴더 선택' });
      if (picked && typeof picked === 'string') {
        parentDir = picked;
        pathSpan.textContent = `위치: ${parentDir}`;
      }
    });
    row.append(pathSpan, pickBtn);

    const lbl = document.createElement('div');
    lbl.style.marginTop = '10px';
    lbl.textContent = '프로젝트 이름 (영문/숫자/하이픈 권장):';
    const input = document.createElement('input');
    input.type = 'text';
    input.className = 'chaino-input';
    input.style.width = '100%';
    input.style.marginTop = '6px';
    input.value = 'my-chaino';
    const errEl = document.createElement('div');
    errEl.style.color = '#f48771';
    errEl.style.marginTop = '6px';
    wrap.append(row, lbl, input, errEl);

    const submit = async () => {
      if (!parentDir) {
        errEl.textContent = '상위 폴더를 먼저 선택해 주세요.';
        return;
      }
      try {
        const created = await invoke('ws_create_project', { parentDir, name: input.value.trim() });
        closeModal();
        await openFolder(created);
      } catch (e) {
        errEl.textContent = String(e);
      }
    };
    input.addEventListener('keydown', (e) => { if (e.key === 'Enter') submit(); });

    openModal({
      title: '새 Chaino 프로젝트 만들기',
      bodyEl: wrap,
      actions: [
        { label: '만들기', primary: true, onClick: submit },
        { label: '취소', onClick: closeModal },
      ],
    });
    setTimeout(() => input.select(), 20);
  }

  // ---------------- Diagnostics & Problems ----------------
  function applyMarkersForModel(filePath, model) {
    if (!monacoApi || !model) return;
    const targetNorm = normPath(filePath);
    const markers = lastDiagnostics
      .filter((d) => normPath(d.file) === targetNorm)
      .map((d) => ({
        startLineNumber: d.line,
        endLineNumber: d.line,
        startColumn: 1,
        endColumn: 200,
        message: d.message,
        severity: d.severity === 'warning'
          ? monacoApi.MarkerSeverity.Warning
          : monacoApi.MarkerSeverity.Error,
      }));
    monacoApi.editor.setModelMarkers(model, 'sofia-compiler', markers);
  }

  function setDiagnostics(diags) {
    lastDiagnostics = Array.isArray(diags) ? diags : [];
    elProblemCount.textContent = lastDiagnostics.length ? `(${lastDiagnostics.length})` : '';
    elProblems.innerHTML = '';
    for (const d of lastDiagnostics) {
      const row = document.createElement('div');
      row.className = `problem ${d.severity || 'error'}`;
      row.textContent = d.message;
      const where = document.createElement('span');
      where.className = 'where';
      where.textContent = `${baseName(d.file)}:${d.line}`;
      row.appendChild(where);
      row.addEventListener('click', () => openFile(d.file, d.line));
      elProblems.appendChild(row);
    }
    for (const [p, t] of tabs.entries()) {
      applyMarkersForModel(p, t.model);
    }
    if (lastDiagnostics.some((d) => d.severity === 'error')) {
      showPanelTab('problems');
    }
  }

  // ---------------- Run / Sim / Compile / Stop ----------------
  async function runActive(sim) {
    const file = getRunnableFile();
    if (!file) return;
    if (!(await saveAllDirty())) return;
    setDiagnostics([]);
    clearOutput();
    showPanelTab('output');
    let simBoard = 'hana';
    if (sim && activeTabId && tabs.has(activeTabId)) {
      const code = tabs.get(activeTabId).model.getValue();
      if (/^\s*import\s+oled\b/m.test(code) && !/oled\.Oled\(\s*0x[0-9a-fA-F]+|\boled\.Oled\(\s*[1-9]/.test(code)) {
        simBoard = 'oled';
      }
    }
    try {
      await invoke('chaino_run_file', {
        filePath: file,
        sim: !!sim,
        board: simBoard,
        port: null,
      });
    } catch (err) {
      appendOutput(`[실행 오류] ${err}\n`, 'stderr');
    }
  }

  async function compileActive() {
    const file = getRunnableFile();
    if (!file) return;
    if (!(await saveAllDirty())) return;
    setDiagnostics([]);
    showPanelTab('output');
    appendOutput(`[chaino] 컴파일 검사: ${baseName(file)}...\n`, 'info');
    try {
      const res = await invoke('chaino_compile_only', { filePath: file });
      setDiagnostics(res.diagnostics || []);
      if (res.stderr) appendOutput(`${res.stderr.trimEnd()}\n`, 'stderr');
      appendOutput(`[chaino] ${res.message}\n`, res.ok ? 'info' : 'stderr');
      setStatus(res.ok ? '컴파일 성공' : '컴파일 실패');
    } catch (err) {
      appendOutput(`[컴파일 오류] ${err}\n`, 'stderr');
    }
  }

  async function stopBoard() {
    try {
      const port = lastBoardStatus && lastBoardStatus.status === 'sofia' ? lastBoardStatus.port : null;
      const res = await invoke('chaino_stop', { port });
      appendOutput(`[chaino] ${res.message}\n`, res.ok ? 'info' : 'stderr');
    } catch (err) {
      appendOutput(`[STOP 오류] ${err}\n`, 'stderr');
    }
  }

  // ---------------- Chaino USB Status & Board Sidebar ----------------
  function updateToolbarBadge(st) {
    lastBoardStatus = st;
    const dot = btnChainoStatus.querySelector('.chaino-dot');
    const lbl = btnChainoStatus.querySelector('.chaino-label');
    dot.className = 'chaino-dot';
    if (!st) {
      dot.classList.add('dot-off');
      lbl.textContent = 'Chaino: 미확인';
      return;
    }
    const detail = st.status_detail || st.status;
    if (st.status === 'sofia') {
      const inf = st.info || {};
      const isSlave = inf.role === 'slave' || inf.state === 'SLAVE';
      dot.classList.add(isSlave ? 'dot-slave' : 'dot-ok');
      lbl.textContent = isSlave ? `Chaino: SLAVE ${inf.chain_addr_hex || ''}`.trim() : `Chaino: ${st.port}`;
      btnChainoStatus.title = st.message;
    } else if (st.status === 'bootsel') {
      dot.classList.add('dot-bootsel');
      lbl.textContent = `Chaino: BOOTSEL (${st.drive})`;
      btnChainoStatus.title = st.message;
    } else if (detail === 'busy') {
      dot.classList.add('dot-warn');
      lbl.textContent = `Chaino: 점유됨 (${st.port || 'COM'})`;
      btnChainoStatus.title = st.message;
    } else if (detail === 'rp2040_other_fw') {
      dot.classList.add('dot-warn');
      lbl.textContent = 'Chaino: 펌웨어 미설치';
      btnChainoStatus.title = st.message;
    } else if (detail === 'foreign' || detail === 'uart_bridge' || st.status === 'serial_other') {
      dot.classList.add('dot-warn');
      lbl.textContent = 'Chaino 없음 · 타 보드';
      btnChainoStatus.title = st.message;
    } else {
      dot.classList.add('dot-off');
      lbl.textContent = 'Chaino: 미연결';
      btnChainoStatus.title = st.message;
    }
    renderBoardSidebar();
    updateButtons();
  }

  async function refreshStatus(silent = false) {
    if (!silent) {
      btnChainoStatus.querySelector('.chaino-label').textContent = 'Chaino 확인 중...';
    }
    try {
      const st = await invoke('chaino_status', { port: null });
      updateToolbarBadge(st);
      return st;
    } catch (err) {
      updateToolbarBadge({
        status: 'disconnected',
        status_detail: 'disconnected',
        connected: false,
        message: String(err),
        devices: [],
        uf2_variants: {},
      });
      return lastBoardStatus;
    }
  }

  function renderBoardSidebar() {
    const st = lastBoardStatus;
    elBoardBody.innerHTML = '';

    // Card 1: Connection Status
    const card = document.createElement('div');
    card.className = 'board-card';
    const head = document.createElement('div');
    head.className = 'board-card-head';
    const dot = document.createElement('span');
    dot.className = 'chaino-dot ' + (
      !st ? 'dot-off'
        : st.status === 'sofia' ? ((st.info && (st.info.role === 'slave' || st.info.state === 'SLAVE')) ? 'dot-slave' : 'dot-ok')
          : st.status === 'bootsel' ? 'dot-bootsel'
            : st.status === 'serial_other' ? 'dot-warn' : 'dot-off'
    );
    const title = document.createElement('span');
    title.textContent = !st ? '확인 중...' : st.status === 'sofia' ? `Chaino 연결됨 (${st.port})` : st.status === 'bootsel' ? `BOOTSEL (${st.drive})` : 'Chaino 미연결';
    head.append(dot, title);
    card.appendChild(head);

    if (st && st.status === 'sofia' && st.info) {
      const inf = st.info;
      const kv = document.createElement('div');
      kv.className = 'board-kv';
      const activeHex = inf.chain_addr_hex || '0x40';
      const savedHex = inf.saved_addr_hex || activeHex;
      const addrStr = savedHex !== activeHex ? `${activeHex} → ${savedHex}` : activeHex;
      const rows = [
        ['보드', inf.board || 'rp2040'],
        ['역할', (inf.role || 'master').toUpperCase()],
        ['펌웨어', `v${inf.fw_version}`],
        ['상태', inf.state],
        ['I²C 주소', addrStr],
        ['VM 풀', `${Math.round(inf.vm_pool_bytes / 1024)} KB`],
      ];
      const d = inf.diagnostics;
      if (d) {
        const resources = ['-', 'Pin', 'Adc', 'Pwm', 'Neo', 'Tone', 'I²C', 'SPI', 'UART', 'PIO'];
        const pins = d.owners.flatMap((id, pin) => id ? [`GP${pin} ${resources[id] || id}`] : []);
        const bits = (mask) => Array.from({ length: 8 }, (_, i) => i)
          .filter(i => mask & (1 << i)).join(', ') || '없음';
        const bytes = n => n.toLocaleString() + ' B';
        const reason = ['정상 종료', '실행 오류', 'STOP', '메모리 부족'];
        const live = ['RUNNING', 'SLAVE', 'STOPPING'].includes(inf.state);
        if (d.mem_peak || inf.state === 'SLAVE') {
          rows.push(['진단 시점', live ? '실행 중 표본' : '최근 종료 직전']);
          if (d.mem_peak) rows.push(
            ['VM 사용 / 풀 최대', bytes(d.mem_used) + ' / ' + bytes(d.mem_peak)],
            ['최대 연속 여유', bytes(d.largest_free)],
          );
          rows.push(
            ['GPIO 점유', pins.join(', ') || '없음'],
            ['PWM 슬라이스', bits(d.pwm_mask)],
            ['PIO1 SM', bits(d.pio_mask)],
            ['PIO1 여유', (32 - d.pio_words) + ' / 32 워드'],
            ['누락 GPIO / UART0 / UART1', [d.pin_drops, d.uart0_drops, d.uart1_drops].join(' / ')],
          );
        }
        if (d.stack0 || d.stack1) rows.push(['최대 스택 C0 / C1', bytes(d.stack0) + ' / ' + bytes(d.stack1)]);
        rows.push(['출력 누락 / 전송 오류', bytes(d.stdout_drops) + ' / ' + d.tx_errors + '건']);
        if (!live && (d.mem_peak || d.last_error)) rows.push(
          ['종료 사유', reason[d.last_error] || String(d.last_error)],
          ['정리 경고 로컬 / 원격', d.local_warnings + ' / ' + d.remote_warnings],
        );
      }
      for (const [k, v] of rows) {
        const ke = document.createElement('span');
        ke.className = 'k';
        ke.textContent = k;
        const ve = document.createElement('span');
        ve.className = 'v';
        ve.textContent = v;
        kv.append(ke, ve);
      }
      card.appendChild(kv);

      const btns = document.createElement('div');
      btns.className = 'board-btn-row';
      const bStop = document.createElement('button');
      bStop.className = 'tb-btn';
      bStop.textContent = '■ STOP';
      bStop.addEventListener('click', stopBoard);
      const bErase = document.createElement('button');
      bErase.className = 'tb-btn';
      bErase.textContent = 'Flash 지움';
      bErase.addEventListener('click', async () => {
        const r = await invoke('chaino_erase', { port: st.port });
        appendOutput(`[chaino] ${r.message}\n`, r.ok ? 'info' : 'stderr');
        showPanelTab('output');
        refreshStatus(true);
      });
      const bBootsel = document.createElement('button');
      bBootsel.className = 'tb-btn';
      bBootsel.textContent = 'BOOTSEL';
      bBootsel.addEventListener('click', async () => {
        const r = await invoke('chaino_bootsel', { port: st.port });
        appendOutput(`[chaino] ${r.message}\n`, r.ok ? 'info' : 'stderr');
        showPanelTab('output');
        setTimeout(() => refreshStatus(true), 1200);
      });
      btns.append(bStop, bErase, bBootsel);
      card.appendChild(btns);
    } else {
      const msg = document.createElement('div');
      msg.style.fontSize = '12px';
      msg.style.color = '#9a9a9a';
      msg.style.lineHeight = '1.45';
      msg.textContent = (st && st.message) || 'USB 보드를 연결하세요.';
      card.appendChild(msg);

      const btns = document.createElement('div');
      btns.className = 'board-btn-row';
      const bFlash = document.createElement('button');
      bFlash.className = 'tb-btn tb-tool';
      bFlash.textContent = '⬇ 펌웨어 저장 (.uf2)';
      bFlash.addEventListener('click', () => openFlashModal());
      btns.appendChild(bFlash);
      card.appendChild(btns);
    }
    elBoardBody.appendChild(card);

    // Card 2: I2C Chain Topology & Address Config
    const chainCard = document.createElement('div');
    chainCard.className = 'board-card';
    const cHead = document.createElement('div');
    cHead.className = 'board-card-head';
    cHead.textContent = 'I²C 체인 토폴로지';
    chainCard.appendChild(cHead);

    const isSofia = st && st.status === 'sofia';
    const isSlave = isSofia && st.info && (st.info.role === 'slave' || st.info.state === 'SLAVE');

    const cBtns = document.createElement('div');
    cBtns.className = 'board-btn-row';
    const scanBtn = document.createElement('button');
    scanBtn.className = 'tb-btn btn-primary';
    scanBtn.textContent = '🔍 체인 스캔';
    scanBtn.disabled = !isSofia || isSlave;
    scanBtn.addEventListener('click', async () => {
      lastScanMsg = 'I²C 체인 스캔 중...';
      renderBoardSidebar();
      const r = await invoke('chaino_scan_i2c', { port: st.port, sim: false });
      lastScanNodes = r.nodes || [];
      lastScanMsg = !r.ok
        ? r.message
        : lastScanNodes.length === 0
          ? '연결된 슬레이브 보드가 없습니다.'
          : (r.message || `${lastScanNodes.length}대 감지됨`);
      renderBoardSidebar();
    });
    cBtns.appendChild(scanBtn);
    chainCard.appendChild(cBtns);

    if (lastScanMsg) {
      const infoLine = document.createElement('div');
      infoLine.className = 'chaino-path';
      infoLine.style.marginTop = '6px';
      infoLine.textContent = lastScanMsg;
      chainCard.appendChild(infoLine);
    }

    for (const nd of lastScanNodes) {
      const row = document.createElement('div');
      row.className = 'chain-node';
      const addr = document.createElement('span');
      addr.className = 'chain-node-addr';
      addr.textContent = nd.addr_hex;
      const who = document.createElement('span');
      who.className = 'chain-node-who';
      who.textContent = nd.who;
      const editBtn = document.createElement('button');
      editBtn.className = 'tb-btn';
      editBtn.textContent = '주소 변경';
      editBtn.addEventListener('click', () => promptSetAddr(st && st.port, nd.addr_hex));
      row.append(addr, who, editBtn);
      chainCard.appendChild(row);
    }

    if (isSofia) {
      const selfRow = document.createElement('div');
      selfRow.className = 'chaino-inline';
      selfRow.style.marginTop = '10px';
      const inp = document.createElement('input');
      inp.type = 'text';
      inp.className = 'chaino-input';
      inp.style.width = '78px';
      inp.value = (st.info && (st.info.saved_addr_hex || st.info.chain_addr_hex)) || '0x40';
      const btn = document.createElement('button');
      btn.className = 'tb-btn';
      btn.textContent = '이 보드 주소 저장';
      btn.addEventListener('click', async () => {
        const r = await invoke('chaino_set_addr', {
          port: st.port,
          targetAddr: null,
          newAddr: inp.value.trim(),
        });
        appendOutput(`[chaino] ${r.message}\n`, r.ok ? 'info' : 'stderr');
        showPanelTab('output');
        if (r.ok) refreshStatus(true);
      });
      selfRow.append(inp, btn);
      chainCard.appendChild(selfRow);
    }
    elBoardBody.appendChild(chainCard);

    // Card 3: Environment Diagnostics
    if (envInfo) {
      const envCard = document.createElement('div');
      envCard.className = 'board-card';
      const eHead = document.createElement('div');
      eHead.className = 'board-card-head';
      eHead.textContent = '실행 환경';
      const kv = document.createElement('div');
      kv.className = 'board-kv';
      for (const [k, v] of [
        ['컴파일러', baseName(envInfo.compiler_py)],
        ['Python', envInfo.python_is_embedded ? '내장 임베디드' : envInfo.python_exe],
        ['시뮬레이터', baseName(envInfo.sim_hana)],
      ]) {
        const ke = document.createElement('span');
        ke.className = 'k';
        ke.textContent = k;
        const ve = document.createElement('span');
        ve.className = 'v';
        ve.textContent = v;
        kv.append(ke, ve);
      }
      envCard.append(eHead, kv);
      elBoardBody.appendChild(envCard);
    }
  }

  function promptSetAddr(port, targetHex) {
    const wrap = document.createElement('div');
    const lbl = document.createElement('div');
    lbl.textContent = `대상 슬레이브(${targetHex})의 새 I²C 주소 (0x08 ~ 0x77):`;
    const inp = document.createElement('input');
    inp.type = 'text';
    inp.className = 'chaino-input';
    inp.style.width = '120px';
    inp.style.marginTop = '8px';
    inp.value = targetHex;
    const msg = document.createElement('div');
    msg.className = 'chaino-path';
    msg.style.marginTop = '6px';
    wrap.append(lbl, inp, msg);

    openModal({
      title: '슬레이브 I²C 주소 변경',
      bodyEl: wrap,
      actions: [
        {
          label: '저장',
          primary: true,
          onClick: async () => {
            msg.textContent = '전송 중...';
            const r = await invoke('chaino_set_addr', {
              port,
              targetAddr: targetHex,
              newAddr: inp.value.trim(),
            });
            msg.textContent = r.message;
            if (r.ok) {
              appendOutput(`[chaino] ${r.message}\n`, 'info');
              closeModal();
            }
          },
        },
        { label: '취소', onClick: closeModal },
      ],
    });
  }

  // ---------------- Modals: USB Status & UF2 Flash ----------------
  async function openStatusModal() {
    const st = await refreshStatus(false);
    const wrap = document.createElement('div');

    const banner = document.createElement('div');
    banner.className = `chaino-banner status-${st.status || 'disconnected'}`;
    banner.textContent = st.message || '상태를 확인했습니다.';
    wrap.appendChild(banner);

    if (st.status === 'sofia' && st.info) {
      const inf = st.info;
      const tbl = document.createElement('table');
      tbl.className = 'chaino-table';
      const rows = [
        ['USB 포트', st.port],
        ['보드 프로필', inf.board || 'rp2040'],
        ['역할 / 주소', `${(inf.role || 'master').toUpperCase()} (${inf.chain_addr_hex || '0x40'})`],
        ['펌웨어 버전', inf.fw_version],
        ['보드 ID', inf.board_id],
        ['실행 상태', `${inf.state} (슬롯: ${inf.active_slot === 0 ? 'A' : inf.active_slot === 1 ? 'B' : '없음'})`],
        ['VM 메모리 풀', `${Math.round(inf.vm_pool_bytes / 1024)} KB (최대 .sfc ${Math.round(inf.max_loadable_sfc_bytes / 1024)} KB)`],
        ['Host API 해시', `0x${(inf.host_api_hash >>> 0).toString(16).toUpperCase().padStart(8, '0')}`],
      ];
      for (const [k, v] of rows) {
        const tr = document.createElement('tr');
        const th = document.createElement('th');
        const td = document.createElement('td');
        th.textContent = k;
        td.textContent = v;
        tr.append(th, td);
        tbl.appendChild(tr);
      }
      wrap.appendChild(tbl);
    }

    if (Array.isArray(st.devices) && st.devices.length) {
      const title = document.createElement('div');
      title.style.fontWeight = '600';
      title.style.margin = '8px 0 4px';
      title.textContent = `감지된 USB 보드 / 포트 (${st.devices.length})`;
      wrap.appendChild(title);

      const tbl = document.createElement('table');
      tbl.className = 'chaino-table';
      for (const d of st.devices) {
        const tr = document.createElement('tr');
        const td1 = document.createElement('td');
        td1.textContent = (d.ports && d.ports.length) ? d.ports.join(', ') : (d.drive || d.mode || '-');
        const td2 = document.createElement('td');
        td2.textContent = d.label || d.family;
        const td3 = document.createElement('td');
        const badge = document.createElement('span');
        badge.className = `chaino-conf conf-${d.confidence || 'unknown'}`;
        badge.textContent = d.confidence === 'exact' ? '확정' : d.confidence === 'likely' ? '추정' : '미확인';
        td3.appendChild(badge);
        tr.append(td1, td2, td3);
        tbl.appendChild(tr);
      }
      wrap.appendChild(tbl);
    }

    openModal({
      title: 'Chaino USB 연결 상태',
      bodyEl: wrap,
      actions: [
        { label: '다시 확인', onClick: () => openStatusModal() },
        { label: '펌웨어 저장...', primary: st.status === 'bootsel', onClick: () => { closeModal(); openFlashModal(); } },
        { label: '닫기', primary: st.status !== 'bootsel', onClick: closeModal },
      ],
    });
  }

  async function openFlashModal(customUf2Path = null, selectedBoard = 'hana') {
    const st = await refreshStatus(false);
    const variants = st.uf2_variants || {};
    const vInfo = variants[selectedBoard] || {};
    const uf2File = customUf2Path || vInfo.path || st.uf2_path || '';
    const hasUf2 = customUf2Path ? true : Boolean(vInfo.ready !== undefined ? vInfo.ready : st.uf2_ready);

    const wrap = document.createElement('div');
    const banner = document.createElement('div');
    banner.className = `chaino-banner status-${st.status || 'disconnected'}`;
    if (!hasUf2) {
      banner.textContent = `sofia-chaino-${selectedBoard}.uf2 파일이 없습니다. [UF2 파일 선택...]으로 직접 지정해 주세요.`;
    } else if (st.status === 'bootsel') {
      banner.textContent = `RP2040 BOOTSEL 드라이브(${st.drive}) 감지됨! 지금 바로 Chaino 펌웨어를 저장할 수 있습니다.`;
    } else if (st.status === 'sofia') {
      banner.textContent = `Chaino 보드(${st.port}) 감지됨. 저장을 누르면 자동으로 BOOTSEL로 재부팅 후 새 펌웨어를 기록합니다.`;
    } else {
      banner.textContent = '1) 보드의 BOOTSEL 버튼을 누른 채 USB 케이블을 연결하세요.\n2) RPI-RP2 드라이브가 나타나면 [펌웨어 저장]을 누르세요.';
    }
    wrap.appendChild(banner);

    if (!customUf2Path) {
      const row = document.createElement('div');
      row.className = 'chaino-inline';
      const lbl = document.createElement('span');
      lbl.textContent = '보드 프로필:';
      const sel = document.createElement('select');
      sel.className = 'chaino-input';
      for (const [val, txt] of [
        ['hana', 'Chaino_Hana (RP2040-Zero)'],
        ['oled', 'Chaino_Oled (1.3" SPI OLED)'],
        ['pico', 'Raspberry Pi Pico'],
      ]) {
        const opt = document.createElement('option');
        opt.value = val;
        opt.textContent = txt;
        if (val === selectedBoard) opt.selected = true;
        sel.appendChild(opt);
      }
      sel.addEventListener('change', () => openFlashModal(null, sel.value));
      row.append(lbl, sel);
      wrap.appendChild(row);
    }

    const pathLine = document.createElement('div');
    pathLine.className = 'chaino-path';
    pathLine.textContent = `펌웨어 파일: ${uf2File}`;
    wrap.appendChild(pathLine);

    const logEl = document.createElement('pre');
    logEl.className = 'chaino-log';
    logEl.hidden = true;
    wrap.appendChild(logEl);

    async function doFlash() {
      logEl.hidden = false;
      logEl.textContent = '펌웨어를 보드에 기록하는 중... (재부팅 포함 최대 10초 소요)';
      appendOutput('[chaino] Sofia 펌웨어(.uf2) 저장 시작...\n', 'info');
      showPanelTab('output');
      try {
        const res = await invoke('chaino_flash_uf2', {
          board: customUf2Path ? null : selectedBoard,
          uf2Path: customUf2Path || null,
          port: st.status === 'sofia' ? st.port : null,
        });
        logEl.textContent = res.message;
        appendOutput(`[chaino] ${res.message}\n`, res.ok ? 'info' : 'stderr');
        await refreshStatus(true);
      } catch (err) {
        logEl.textContent = String(err);
        appendOutput(`[chaino] 펌웨어 저장 오류: ${err}\n`, 'stderr');
      }
    }

    openModal({
      title: 'Chaino에 Sofia 펌웨어 저장 (.uf2)',
      bodyEl: wrap,
      actions: [
        {
          label: 'UF2 파일 선택...',
          onClick: async () => {
            if (!dialogOpen) return;
            const picked = await dialogOpen({
              multiple: false,
              title: 'Chaino UF2 펌웨어 파일 선택',
              filters: [{ name: 'UF2 펌웨어', extensions: ['uf2'] }],
            });
            if (picked && typeof picked === 'string') openFlashModal(picked, selectedBoard);
          },
        },
        { label: '다시 확인', onClick: () => openFlashModal(customUf2Path, selectedBoard) },
        { label: '펌웨어 저장', primary: hasUf2, onClick: () => { if (hasUf2) doFlash(); } },
        { label: '닫기', onClick: closeModal },
      ],
    });
  }

  // ---------------- Examples Sidebar & Menu Grouping ----------------
  function groupExamples(list) {
    const groups = new Map();
    for (const ex of list || []) {
      const cat = ex.category || 'hana';
      const label = ex.category_label || (cat === 'hana' ? 'Hana' : cat);
      if (!groups.has(cat)) groups.set(cat, { id: cat, label, items: [] });
      groups.get(cat).items.push(ex);
    }
    return [...groups.values()];
  }

  function shortExampleDesc(desc) {
    return String(desc || '')
      .replace(/^(?:Chaino|Hana)\s*예제\s*\d+\s*:\s*/i, '')
      .trim();
  }

  async function openExample(ex) {
    if (!ex || !ex.dir) return;
    await openFolder(ex.dir);
    if (ex.main_sf) {
      await openFile(ex.main_sf);
    }
    setStatus(`예제 열림: ${ex.category_label || 'Hana'} / ${ex.title}`);
  }

  async function loadExamples() {
    try {
      cachedExamples = (await invoke('ws_list_examples')) || [];
    } catch (_) {
      cachedExamples = [];
    }
  }

  async function loadManuals() {
    try {
      cachedManuals = (await invoke('ws_list_manuals')) || [];
    } catch (_) {
      cachedManuals = [];
    }
  }

  async function openManual(manual) {
    if (!manual || !manual.path) return;
    await openFile(manual.path, null, { displayName: manual.title || manual.label, mdMode: 'view' });
    setStatus(`API 메뉴얼 열림: ${manual.title || manual.label}`);
  }

  // ---------------- Sidebar / Activity Bar / Splitters ----------------
  function switchSideView(viewName) {
    activeSideView = viewName;
    if (elSidebar.hidden) {
      elSidebar.hidden = false;
      $('split-side').hidden = false;
      btnToggleSidebar.classList.add('on');
    }
    for (const b of document.querySelectorAll('#activitybar .ab-btn')) {
      b.classList.toggle('on', b.dataset.view === viewName);
    }
    $('view-files').hidden = viewName !== 'files';
    $('view-board').hidden = viewName !== 'board';
    $('view-lib').hidden = viewName !== 'lib';
    if (viewName === 'board') refreshStatus(true);
    if (viewName === 'lib') loadLibs();
    if (editor) editor.layout();
  }

  // ---------------- Library palette (Lib view) ----------------
  // Lists lib/<name>/main.sf from the bundled Chaino lib folder and the project's own lib/.
  // A project library replaces a bundled one of the same name (spec 7.3.1), so only the
  // project entry is shown. Clicking a library inserts its import line at the top of the
  // active .sf file.
  const LIB_NAME_RE = /^[A-Za-z_][A-Za-z0-9_]*$/;

  function libDescription(comment, name) {
    // '-- Chaino standard library: lib.neopixel (WS2812 driver ...)' -> 'WS2812 driver ...'
    const tag = `lib.${name}`;
    const at = comment.indexOf(tag);
    if (at < 0) return comment;
    const rest = comment.slice(at + tag.length).trim();
    const paren = /^\((.*)\)$/.exec(rest);
    if (paren) return paren[1].trim();
    return rest.replace(/^[\s:\-—]+/, '') || comment;
  }

  function parseLibHeader(text, name) {
    // The leading '--' comment block: first line is the description, the first
    // 'import lib.<name> ...' usage line is the import to insert.
    const prefix = `import lib.${name}`;
    let description = '';
    let importLine = '';
    const lines = String(text || '').replace(/^\uFEFF/, '').split(/\r?\n/);
    for (let i = 0; i < lines.length; i++) {
      const m = /^\s*--(.*)$/.exec(lines[i]);
      if (!m) break;
      const c = m[1].trim();
      if (i === 0) description = libDescription(c, name);
      if (!importLine && c.startsWith(prefix)) {
        const rest = c.slice(prefix.length);
        if (rest === '' || /^[\s(]/.test(rest)) importLine = c.split(/\s--/)[0].trim();
      }
    }
    return { description, importLine: importLine || prefix };
  }

  async function collectLibs(dir, source) {
    let entries;
    try {
      entries = await invoke('ws_read_tree', { root: dir });
    } catch (_) {
      return []; // no lib/ folder
    }
    const out = [];
    for (const e of entries || []) {
      if (!e.is_dir || !LIB_NAME_RE.test(e.name)) continue;
      const main = (e.children || []).find((c) => !c.is_dir && c.name === 'main.sf');
      if (!main) continue;
      let text = '';
      try {
        text = await invoke('ws_read_file', { path: main.path });
      } catch (_) {
        text = '';
      }
      const { description, importLine } = parseLibHeader(text, e.name);
      out.push({ name: e.name, description, importLine, source, path: main.path, overrides: false });
    }
    out.sort((a, b) => a.name.toLowerCase().localeCompare(b.name.toLowerCase()));
    return out;
  }

  async function loadLibs() {
    const seq = ++libLoadSeq;
    if (!cachedLibs.length) {
      elLibBody.innerHTML = '';
      const loading = document.createElement('div');
      loading.className = 'lib-hint';
      loading.textContent = '라이브러리 목록을 읽는 중...';
      elLibBody.appendChild(loading);
    }
    const bundledDir = envInfo && envInfo.lib_dir;
    const projectDir = workspaceRoot ? workspaceRoot.replace(/[\\/]+$/, '') + '\\lib' : null;
    const [project, bundled] = await Promise.all([
      projectDir ? collectLibs(projectDir, 'project') : [],
      bundledDir ? collectLibs(bundledDir, 'bundled') : [],
    ]);
    if (seq !== libLoadSeq) return; // a newer load finished first
    const projectNames = new Set(project.map((l) => l.name.toLowerCase()));
    for (const l of project) {
      l.overrides = bundled.some((b) => b.name.toLowerCase() === l.name.toLowerCase());
    }
    cachedLibs = project.concat(bundled.filter((b) => !projectNames.has(b.name.toLowerCase())));
    renderLibSidebar();
  }

  function renderLibSidebar() {
    elLibBody.innerHTML = '';
    const hint = document.createElement('div');
    hint.className = 'lib-hint';
    hint.textContent = '누르면 열려 있는 .sf 파일의 맨 윗줄에 import 문이 추가됩니다.';
    elLibBody.appendChild(hint);
    if (!cachedLibs.length) {
      const empty = document.createElement('div');
      empty.className = 'lib-hint';
      empty.textContent = envInfo && envInfo.lib_dir
        ? `사용할 수 있는 라이브러리가 없습니다 (${envInfo.lib_dir})`
        : 'Chaino 라이브러리 폴더를 찾지 못했습니다.';
      elLibBody.appendChild(empty);
      return;
    }
    const groups = [
      ['project', '프로젝트 lib/'],
      ['bundled', 'Chaino 기본 라이브러리'],
    ];
    for (const [source, label] of groups) {
      const items = cachedLibs.filter((l) => l.source === source);
      if (!items.length) continue;
      const title = document.createElement('div');
      title.className = 'example-group-title';
      title.textContent = label;
      elLibBody.appendChild(title);
      for (const lib of items) {
        const btn = document.createElement('button');
        btn.type = 'button';
        btn.className = 'lib-btn';
        btn.title = `${lib.importLine}\n${lib.path}`;
        const name = document.createElement('span');
        name.className = 'lib-name';
        name.textContent = lib.name;
        if (lib.overrides) {
          const tag = document.createElement('span');
          tag.className = 'lib-tag';
          tag.textContent = '기본 라이브러리 대신 사용';
          name.appendChild(tag);
        }
        const code = document.createElement('span');
        code.className = 'lib-import';
        code.textContent = lib.importLine;
        btn.append(name, code);
        if (lib.description) {
          const desc = document.createElement('span');
          desc.className = 'lib-desc';
          desc.textContent = lib.description;
          btn.appendChild(desc);
        }
        btn.addEventListener('click', () => insertLibImport(lib));
        elLibBody.appendChild(btn);
      }
    }
  }

  function insertLibImport(lib) {
    const t = activePath ? tabs.get(activePath) : null;
    if (!editor || !monacoApi || !t || !activePath.toLowerCase().endsWith('.sf')) {
      setStatus('import 문을 넣을 .sf 파일을 먼저 여세요.');
      return;
    }
    const model = t.model;
    const lines = model.getLinesContent();
    // Any existing 'import lib.<name>' (with an alias or a (names) list) counts.
    const already = new RegExp(`^\\s*import\\s+lib\\.${lib.name}(?![\\w.])`);
    const hit = lines.findIndex((l) => already.test(l));
    if (hit >= 0) {
      const ln = hit + 1;
      editor.revealLineInCenterIfOutsideViewport(ln);
      editor.setSelection(new monacoApi.Range(ln, 1, ln, model.getLineMaxColumn(ln)));
      editor.focus();
      setStatus(`이미 import되어 있습니다 (${ln}번째 줄): ${lines[hit].trim()}`);
      return;
    }
    editor.pushUndoStop();
    editor.executeEdits('chaino-lib-import', [
      { range: new monacoApi.Range(1, 1, 1, 1), text: lib.importLine + model.getEOL() },
    ]);
    editor.pushUndoStop();
    editor.focus();
    setStatus(`import 추가 (1번째 줄): ${lib.importLine}`);
  }

  for (const b of document.querySelectorAll('#activitybar .ab-btn')) {
    b.addEventListener('click', () => {
      if (!elSidebar.hidden && activeSideView === b.dataset.view) {
        elSidebar.hidden = true;
        $('split-side').hidden = true;
        btnToggleSidebar.classList.remove('on');
        if (editor) editor.layout();
      } else {
        switchSideView(b.dataset.view);
      }
    });
  }

  function setupSplitters() {
    const splitSide = $('split-side');
    splitSide.addEventListener('mousedown', (e) => {
      e.preventDefault();
      document.body.classList.add('dragging-col');
      splitSide.classList.add('dragging');
      const startX = e.clientX;
      const startW = elSidebar.getBoundingClientRect().width;
      const onMove = (ev) => {
        const w = Math.max(180, Math.min(520, startW + (ev.clientX - startX)));
        elSidebar.style.width = `${w}px`;
        if (editor) editor.layout();
      };
      const onUp = () => {
        document.body.classList.remove('dragging-col');
        splitSide.classList.remove('dragging');
        window.removeEventListener('mousemove', onMove);
        window.removeEventListener('mouseup', onUp);
      };
      window.addEventListener('mousemove', onMove);
      window.addEventListener('mouseup', onUp);
    });

    const splitPanel = $('split-panel');
    splitPanel.addEventListener('mousedown', (e) => {
      e.preventDefault();
      document.body.classList.add('dragging-row');
      splitPanel.classList.add('dragging');
      const startY = e.clientY;
      const startH = elPanel.getBoundingClientRect().height;
      const onMove = (ev) => {
        const h = Math.max(100, Math.min(520, startH - (ev.clientY - startY)));
        elPanel.style.height = `${h}px`;
        if (editor) editor.layout();
      };
      const onUp = () => {
        document.body.classList.remove('dragging-row');
        splitPanel.classList.remove('dragging');
        window.removeEventListener('mousemove', onMove);
        window.removeEventListener('mouseup', onUp);
      };
      window.addEventListener('mousemove', onMove);
      window.addEventListener('mouseup', onUp);
    });
  }

  // ---------------- Menu Bar ----------------
  function closeSubmenu() {
    elMenuSubmenu.hidden = true;
    elMenuSubmenu.innerHTML = '';
    for (const b of elMenuDropdown.querySelectorAll('.menu-item.sub-open')) {
      b.classList.remove('sub-open');
    }
  }

  function closeMenus() {
    openMenuId = null;
    closeSubmenu();
    elMenuDropdown.hidden = true;
    for (const b of elMenubarItems.querySelectorAll('.menu-trigger')) b.classList.remove('open');
  }

  function showSubmenu(anchorBtn, subItems) {
    closeSubmenu();
    anchorBtn.classList.add('sub-open');
    elMenuSubmenu.innerHTML = '';
    for (const sub of subItems) {
      if (sub.sep) {
        const sep = document.createElement('div');
        sep.className = 'menu-sep';
        elMenuSubmenu.appendChild(sep);
        continue;
      }
      const btn = document.createElement('button');
      btn.className = 'menu-item';
      btn.disabled = sub.enabled === false;
      const left = document.createElement('span');
      left.textContent = sub.label;
      btn.appendChild(left);
      if (sub.detail) {
        const det = document.createElement('span');
        det.className = 'menu-detail';
        det.textContent = sub.detail;
        btn.appendChild(det);
      }
      btn.addEventListener('click', (ev) => {
        ev.stopPropagation();
        closeMenus();
        sub.action && sub.action();
      });
      elMenuSubmenu.appendChild(btn);
    }
    elMenuSubmenu.hidden = false;
    const ar = anchorBtn.getBoundingClientRect();
    const sw = elMenuSubmenu.offsetWidth;
    const sh = elMenuSubmenu.offsetHeight;
    let left = ar.right - 2;
    if (left + sw > window.innerWidth - 6) {
      left = Math.max(6, ar.left - sw + 2);
    }
    let top = ar.top - 4;
    if (top + sh > window.innerHeight - 6) {
      top = Math.max(30, window.innerHeight - sh - 6);
    }
    elMenuSubmenu.style.left = `${left}px`;
    elMenuSubmenu.style.top = `${top}px`;
  }

  function buildMenubar() {
    const menus = [
      {
        id: 'file',
        label: '파일',
        items: () => [
          { label: '폴더 열기...', shortcut: 'Ctrl+O', action: promptOpenFolder },
          { label: '새 Chaino 프로젝트...', action: promptNewProject },
          { label: '새 파일...', shortcut: 'Ctrl+N', enabled: !!workspaceRoot, action: promptNewFile },
          { sep: true },
          { label: '저장', shortcut: 'Ctrl+S', enabled: !!(activePath && tabs.get(activePath)?.dirty), action: () => saveTab() },
          { label: '모두 저장', action: saveAllDirty },
        ],
      },
      {
        id: 'run',
        label: '실행',
        items: () => {
          const canRun = !!getRunnableFile() && !isRunning;
          return [
            { label: '보드에서 실행 (Upload + Run)', shortcut: 'F5', enabled: canRun, action: () => runActive(false) },
            { label: 'PC 시뮬레이터에서 실행', shortcut: 'Ctrl+F5', enabled: canRun, action: () => runActive(true) },
            { label: '컴파일 검사 (.sf → .sfc)', shortcut: 'F7', enabled: canRun, action: compileActive },
            { sep: true },
            { label: '실행 정지 (STOP)', shortcut: 'Shift+F5', enabled: !btnStop.disabled, action: stopBoard },
          ];
        },
      },
      {
        id: 'chaino',
        label: 'Chaino',
        items: () => {
          const isSofia = !!(lastBoardStatus && lastBoardStatus.status === 'sofia');
          return [
            { label: 'USB 연결 및 체인 상태...', action: openStatusModal },
            { label: 'Chaino 펌웨어 저장 (.uf2)...', action: () => openFlashModal() },
            {
              label: 'Custom Firmware 빌드 (.uf2)',
              enabled: !!workspaceRoot,
              action: async () => {
                if (!(await saveAllDirty())) return;
                showPanelTab('output');
                appendOutput(`[chaino] Custom Firmware 빌드 시작: ${workspaceRoot}\n`, 'info');
                try {
                  const r = await invoke('chaino_build_firmware', { projectDir: workspaceRoot });
                  if (r.stderr) appendOutput(`${r.stderr.trimEnd()}\n`, 'stderr');
                  appendOutput(`[chaino] ${r.message}\n`, r.ok ? 'info' : 'stderr');
                  if (Array.isArray(r.diagnostics)) setDiagnostics(r.diagnostics);
                  if (r.ok) await refreshTree();
                } catch (err) {
                  appendOutput(`[chaino] Custom Firmware 빌드 오류: ${err}\n`, 'stderr');
                }
              },
            },
            { label: '보드 & I²C 체인 패널 열기', action: () => switchSideView('board') },
            { label: '라이브러리 패널 열기', action: () => switchSideView('lib') },
            { sep: true },
            { label: '보드 실행 중단 (STOP)', enabled: isSofia, action: stopBoard },
            {
              label: 'Flash 슬롯 초기화',
              enabled: isSofia,
              action: async () => {
                const r = await invoke('chaino_erase', { port: lastBoardStatus.port });
                appendOutput(`[chaino] ${r.message}\n`, r.ok ? 'info' : 'stderr');
                showPanelTab('output');
              },
            },
            {
              label: 'BOOTSEL 모드로 재부팅',
              enabled: isSofia,
              action: async () => {
                const r = await invoke('chaino_bootsel', { port: lastBoardStatus.port });
                appendOutput(`[chaino] ${r.message}\n`, r.ok ? 'info' : 'stderr');
                showPanelTab('output');
              },
            },
          ];
        },
      },
      {
        id: 'api-manual',
        label: 'API메뉴얼',
        items: () => {
          if (!cachedManuals.length) {
            return [{ label: '메뉴얼 불러오기...', action: loadManuals }];
          }
          return cachedManuals.map((man) => ({
            label: man.label,
            detail: man.title,
            action: () => openManual(man),
          }));
        },
      },
      {
        id: 'examples',
        label: '예제',
        items: () => {
          const groups = groupExamples(cachedExamples);
          if (!groups.length) {
            return [{ label: '예제 없음 (새로 고침)', action: loadExamples }];
          }
          return groups.map((grp) => ({
            label: grp.label,
            detail: `${grp.items.length}개`,
            submenu: grp.items.map((ex) => ({
              label: ex.title,
              detail: shortExampleDesc(ex.description),
              action: () => openExample(ex),
            })),
          }));
        },
      },
      {
        id: 'help',
        label: '도움말',
        items: () => [
          {
            label: 'Chaino 통합 명세서 보기 (에디터)',
            action: () => {
              if (envInfo && envInfo.spec_md) {
                openFile(envInfo.spec_md, null, { displayName: 'chaino모듈-명세.md', mdMode: 'view' });
              }
            },
          },
          {
            label: '단축키 안내',
            action: () => {
              const wrap = document.createElement('div');
              const tbl = document.createElement('table');
              tbl.className = 'chaino-table';
              for (const [k, v] of [
                ['F5', '실제 Chaino 보드에 업로드 후 실행'],
                ['Ctrl+F5', 'PC 시뮬레이터에서 실행'],
                ['F7', '보드 없이 컴파일 검사 (.sf → .sfc)'],
                ['Shift+F5', '실행 정지 (STOP)'],
                ['Ctrl+S', '현재 파일 저장'],
                ['Ctrl+Shift+V', 'Markdown 보기 / 원문 전환'],
              ]) {
                const tr = document.createElement('tr');
                const th = document.createElement('th');
                const td = document.createElement('td');
                th.textContent = k;
                td.textContent = v;
                tr.append(th, td);
                tbl.appendChild(tr);
              }
              wrap.appendChild(tbl);
              openModal({
                title: '단축키 안내',
                bodyEl: wrap,
                actions: [{ label: '닫기', primary: true, onClick: closeModal }],
              });
            },
          },
        ],
      },
    ];

    for (const m of menus) {
      const btn = document.createElement('button');
      btn.className = 'menu-trigger';
      btn.textContent = m.label;
      btn.addEventListener('click', (e) => {
        e.stopPropagation();
        if (openMenuId === m.id) {
          closeMenus();
          return;
        }
        closeMenus();
        openMenuId = m.id;
        btn.classList.add('open');
        const rect = btn.getBoundingClientRect();
        elMenuDropdown.style.left = `${rect.left}px`;
        elMenuDropdown.style.top = `${rect.bottom + 1}px`;
        elMenuDropdown.innerHTML = '';
        for (const it of m.items()) {
          if (it.sep) {
            const sep = document.createElement('div');
            sep.className = 'menu-sep';
            elMenuDropdown.appendChild(sep);
            continue;
          }
          const itemBtn = document.createElement('button');
          itemBtn.className = 'menu-item';
          itemBtn.disabled = it.enabled === false;
          const left = document.createElement('span');
          left.textContent = it.label;
          itemBtn.appendChild(left);
          if (it.detail) {
            const det = document.createElement('span');
            det.className = 'menu-detail';
            det.textContent = it.detail;
            itemBtn.appendChild(det);
          }
          if (it.shortcut) {
            const sc = document.createElement('span');
            sc.className = 'menu-shortcut';
            sc.textContent = it.shortcut;
            itemBtn.appendChild(sc);
          }
          if (Array.isArray(it.submenu)) {
            const arrow = document.createElement('span');
            arrow.className = 'menu-arrow';
            arrow.textContent = '▸';
            itemBtn.appendChild(arrow);
            itemBtn.addEventListener('mouseenter', () => showSubmenu(itemBtn, it.submenu));
            itemBtn.addEventListener('click', (ev) => {
              ev.stopPropagation();
              showSubmenu(itemBtn, it.submenu);
            });
          } else {
            itemBtn.addEventListener('mouseenter', () => closeSubmenu());
            itemBtn.addEventListener('click', () => {
              closeMenus();
              it.action && it.action();
            });
          }
          elMenuDropdown.appendChild(itemBtn);
        }
        elMenuDropdown.hidden = false;
      });
      menuTriggers.set(m.id, btn);
      elMenubarItems.appendChild(btn);
    }
    document.addEventListener('click', () => closeMenus());
  }

  // ---------------- Wire UI Events & Shortcuts ----------------
  btnOpenFolder.addEventListener('click', promptOpenFolder);
  $('welcome-open').addEventListener('click', promptOpenFolder);
  btnNewProject.addEventListener('click', promptNewProject);
  $('welcome-new').addEventListener('click', promptNewProject);
  $('welcome-examples').addEventListener('click', (e) => {
    e.stopPropagation();
    const trigger = menuTriggers.get('examples');
    if (trigger) trigger.click();
  });
  $('welcome-flash').addEventListener('click', () => openFlashModal());
  btnMdView.addEventListener('click', () => setActiveMdMode('view'));
  btnMdEdit.addEventListener('click', () => setActiveMdMode('edit'));
  btnNewFile.addEventListener('click', promptNewFile);
  btnSave.addEventListener('click', () => saveTab());
  btnRunBoard.addEventListener('click', () => runActive(false));
  btnRunSim.addEventListener('click', () => runActive(true));
  btnCompile.addEventListener('click', compileActive);
  btnStop.addEventListener('click', stopBoard);
  btnChainoStatus.addEventListener('click', openStatusModal);
  btnChainoFlash.addEventListener('click', () => openFlashModal());
  btnClearOutput.addEventListener('click', clearOutput);
  $('btn-refresh-tree').addEventListener('click', refreshTree);
  $('btn-refresh-board').addEventListener('click', () => refreshStatus(false));
  $('btn-refresh-lib').addEventListener('click', loadLibs);

  btnToggleSidebar.addEventListener('click', () => {
    const show = elSidebar.hidden;
    elSidebar.hidden = !show;
    $('split-side').hidden = !show;
    btnToggleSidebar.classList.toggle('on', show);
    if (editor) editor.layout();
  });
  btnTogglePanel.addEventListener('click', () => {
    const show = elPanel.hidden;
    elPanel.hidden = !show;
    $('split-panel').hidden = !show;
    btnTogglePanel.classList.toggle('on', show);
    if (editor) editor.layout();
  });
  for (const b of document.querySelectorAll('#panel-tabs button')) {
    b.addEventListener('click', () => showPanelTab(b.dataset.tab));
  }

  window.addEventListener('keydown', (e) => {
    if (e.key === 'Escape') {
      if (!modalBackdrop.hidden) {
        closeModal();
        return;
      }
      if (openMenuId) {
        closeMenus();
        return;
      }
    }
    if (e.ctrlKey && !e.shiftKey && e.key.toLowerCase() === 's') {
      e.preventDefault();
      saveTab();
    } else if (e.ctrlKey && !e.shiftKey && e.key.toLowerCase() === 'o') {
      e.preventDefault();
      promptOpenFolder();
    } else if (e.ctrlKey && !e.shiftKey && e.key.toLowerCase() === 'n') {
      e.preventDefault();
      promptNewFile();
    } else if (e.ctrlKey && !e.shiftKey && e.key.toLowerCase() === 'b') {
      e.preventDefault();
      btnToggleSidebar.click();
    } else if (e.ctrlKey && !e.shiftKey && e.key.toLowerCase() === 'j') {
      e.preventDefault();
      btnTogglePanel.click();
    } else if (e.ctrlKey && e.shiftKey && e.key.toLowerCase() === 'v') {
      const t = activePath ? tabs.get(activePath) : null;
      if (t && t.isMd) {
        e.preventDefault();
        setActiveMdMode(t.mdMode === 'view' ? 'edit' : 'view');
      }
    } else if (e.key === 'F5' && e.shiftKey) {
      e.preventDefault();
      if (!btnStop.disabled) stopBoard();
    } else if (e.key === 'F5' && e.ctrlKey) {
      e.preventDefault();
      if (!btnRunSim.disabled) runActive(true);
    } else if (e.key === 'F5' && !e.ctrlKey && !e.shiftKey) {
      e.preventDefault();
      if (!btnRunBoard.disabled) runActive(false);
    } else if (e.key === 'F7') {
      e.preventDefault();
      if (!btnCompile.disabled) compileActive();
    }
  });

  // ---------------- Tauri Event Streams ----------------
  await listen('chaino:output', (ev) => {
    const p = ev.payload || {};
    appendOutput(p.text || '', p.stream || 'stdout');
  });

  await listen('chaino:diagnostics', (ev) => {
    const p = ev.payload || {};
    setDiagnostics(p.diagnostics || []);
  });

  await listen('chaino:board-status', (ev) => {
    const p = ev.payload || {};
    const usedKb = ((p.mem_used || 0) / 1024).toFixed(1);
    const peakKb = ((p.mem_peak || 0) / 1024).toFixed(1);
    elMemBadge.textContent = `${p.state || ''} · VM ${usedKb} KB (peak ${peakKb} KB)`;
  });

  await listen('chaino:run-state', (ev) => {
    const p = ev.payload || {};
    isRunning = !!p.running;
    if (isRunning) {
      setStatus(p.mode === 'sim' ? '시뮬레이터 실행 중...' : 'Chaino 보드 실행 중...', true);
    } else {
      setStatus(p.exit_code === 0 ? '실행 완료' : `실행 종료 (코드 ${p.exit_code})`, false);
      if (p.mode === 'board') {
        setTimeout(() => refreshStatus(true), 400);
      }
    }
    updateButtons();
  });

  // ---------------- Boot ----------------
  buildMenubar();
  setupSplitters();
  await initMonaco();
  try {
    envInfo = await invoke('get_env_info');
  } catch (_) {
    envInfo = null;
  }
  updateStatusRight();
  await refreshTree();
  await Promise.all([loadExamples(), loadManuals()]);
  refreshStatus(true);
})();
