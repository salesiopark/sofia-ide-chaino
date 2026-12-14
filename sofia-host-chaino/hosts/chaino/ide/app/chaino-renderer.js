// Chaino renderer plugin for sofia-ide:
// Adds a draggable Chaino toolbar group and Chaino menu for:
//   (1) USB connection status (Sofia CDC Master/Slave, BOOTSEL, other boards)
//   (2) I2C chain scan & slave address configuration
//   (3) Flashing sofia-chaino-hana.uf2 / sofia-chaino-pico.uf2 directly from the IDE
/* global window, document */
'use strict';

function setupChaino(ide) {
  const { appendOutput, closeModal, openModal, showPanel } = ide;
  const ask = (channel) => (...args) => ide.S.plugin.invoke(channel, ...args);
  const api = {
    status: ask('chaino:status'),
    flashUf2: ask('chaino:flashFirmware'),
    pickUf2: ask('chaino:pickFirmware'),
    stop: ask('chaino:stop'),
    erase: ask('chaino:erase'),
    bootsel: ask('chaino:bootsel'),
    scanI2c: ask('chaino:scanI2c'),
    setAddr: ask('chaino:setAddr'),
    uf2Info: ask('chaino:firmwareInfo'),
  };

  let lastStatus = null;
  let pendingRefresh = null;

  const EMPTY_STATUS = {
    status: 'disconnected',
    status_detail: 'disconnected',
    connected: false,
    uf2_ready: false,
    uf2_path: '',
    uf2_size: 0,
    uf2_variants: {},
    ports: [],
    bootsel_drives: [],
    devices: [],
    foreign_boards: [],
    message: 'Chaino USB 상태를 확인하지 못했습니다.',
  };

  const group = ide.toolbarGroup();
  const statusBtn = document.createElement('button');
  statusBtn.id = 'btn-chaino-status';
  statusBtn.className = 'tb-btn chaino-btn';
  statusBtn.title = 'Chaino USB 연결 상태 확인 (클릭하여 새로고침 및 상세 보기)';
  statusBtn.innerHTML = '<span class="chaino-dot dot-off" aria-hidden="true"></span><span class="chaino-label">Chaino 확인 중...</span>';

  const flashBtn = document.createElement('button');
  flashBtn.id = 'btn-chaino-flash';
  flashBtn.className = 'tb-btn tb-tool chaino-btn';
  flashBtn.title = 'Chaino RP2040 보드에 Sofia 펌웨어(.uf2)를 저장한다';
  flashBtn.textContent = '⬇ 펌웨어 저장';

  group.appendChild(statusBtn);
  group.appendChild(flashBtn);

  function shortBoardName(label) {
    if (!label) return '다른 보드';
    const idx = label.indexOf('(');
    return (idx > 0 ? label.slice(0, idx) : label).trim();
  }

  function confidenceLabel(conf) {
    if (conf === 'exact') return '확정';
    if (conf === 'likely') return '추정';
    if (conf === 'ambiguous') return '미확인';
    return '알 수 없음';
  }

  function updateToolbarBadge(st) {
    lastStatus = st || EMPTY_STATUS;
    const dot = statusBtn.querySelector('.chaino-dot');
    const lbl = statusBtn.querySelector('.chaino-label');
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
      const tag = isSlave ? `SLAVE ${inf.chain_addr_hex || ''}`.trim() : st.port;
      lbl.textContent = `Chaino: ${tag}`;
      statusBtn.title = st.message || `Chaino 연결됨 (${st.port})`;
    } else if (st.status === 'bootsel') {
      dot.classList.add('dot-bootsel');
      lbl.textContent = `Chaino: BOOTSEL (${st.drive})`;
      statusBtn.title = st.message || `BOOTSEL 드라이브 감지 (${st.drive})`;
    } else if (detail === 'busy') {
      dot.classList.add('dot-warn');
      lbl.textContent = `Chaino: 점유됨 (${st.port || 'COM'})`;
      statusBtn.title = st.message || 'Chaino 포트가 다른 프로그램에서 사용 중입니다.';
    } else if (detail === 'bootsel_unmounted') {
      dot.classList.add('dot-bootsel');
      lbl.textContent = 'Chaino: BOOTSEL 대기';
      statusBtn.title = st.message || 'BOOTSEL 드라이브 마운트 대기 중';
    } else if (detail === 'rp2040_other_fw') {
      dot.classList.add('dot-warn');
      lbl.textContent = 'Chaino: 펌웨어 미설치';
      statusBtn.title = st.message || 'RP2040 감지됨 (Sofia 펌웨어 미설치)';
    } else if (detail === 'foreign') {
      dot.classList.add('dot-warn');
      const first = (st.foreign_boards && st.foreign_boards[0]) || '다른 보드';
      lbl.textContent = `Chaino 없음 · ${shortBoardName(first)} 감지`;
      statusBtn.title = st.message || 'RP2040이 아닌 다른 보드가 연결되어 있습니다.';
    } else if (detail === 'uart_bridge') {
      dot.classList.add('dot-warn');
      const bridges = (st.devices || []).filter((d) => d.family === 'uart_bridge');
      lbl.textContent = `Chaino 없음 · USB-UART ${bridges.length || 1}개`;
      statusBtn.title = st.message || 'USB-UART 브리지가 감지되었습니다 (보드 미확인).';
    } else if (st.status === 'serial_other') {
      dot.classList.add('dot-warn');
      lbl.textContent = 'Chaino 없음 · 시리얼 감지';
      statusBtn.title = st.message || '시리얼 포트 감지됨 (RP2040 미식별)';
    } else {
      dot.classList.add('dot-off');
      lbl.textContent = 'Chaino: 미연결';
      statusBtn.title = st.message || '연결된 Chaino 보드 없음';
    }
  }

  async function refreshStatus(silent = false) {
    if (pendingRefresh) return pendingRefresh;
    const lbl = statusBtn.querySelector('.chaino-label');
    if (!silent) lbl.textContent = 'Chaino 확인 중...';
    pendingRefresh = (async () => {
      try {
        const st = (await api.status()) || EMPTY_STATUS;
        updateToolbarBadge(st);
        return st;
      } catch (err) {
        const fallback = Object.assign({}, EMPTY_STATUS, {
          message: (err && err.message) || 'Chaino USB 상태 확인에 실패했습니다.',
        });
        updateToolbarBadge(fallback);
        return fallback;
      } finally {
        pendingRefresh = null;
      }
    })();
    return pendingRefresh;
  }

  function makeInfoRows(st) {
    const rows = [];
    const detail = st.status_detail || st.status;
    if (st.status === 'sofia' && st.info) {
      const inf = st.info;
      const slotName = inf.active_slot === 0 ? 'Slot A' : inf.active_slot === 1 ? 'Slot B' : '없음';
      const activeHex = inf.chain_addr_hex || '0x40';
      const savedHex = inf.saved_addr_hex || activeHex;
      const addrDisp = savedHex !== activeHex
        ? `현재 ${activeHex} → 재부팅 후 ${savedHex}`
        : activeHex;
      const roleLabel = inf.role === 'slave' || inf.state === 'SLAVE'
        ? `SLAVE (I²C 주소: ${addrDisp})`
        : `MASTER (저장 주소: ${addrDisp})`;
      rows.push(['연결 상태', '정상 연결 (Chaino Sofia 펌웨어)']);
      rows.push(['USB 포트', st.port]);
      rows.push(['보드 프로필', inf.board || 'rp2040']);
      rows.push(['동작 역할', roleLabel]);
      rows.push(['펌웨어 버전', inf.fw_version]);
      rows.push(['보드 ID', inf.board_id]);
      rows.push(['실행 상태', `${inf.state} (활성 슬롯: ${slotName})`]);
      rows.push(['VM 메모리 풀', `${Math.round(inf.vm_pool_bytes / 1024)} KB (최대 로드 .sfc: ${Math.round(inf.max_loadable_sfc_bytes / 1024)} KB)`]);
      rows.push(['Host API 해시', `0x${(inf.host_api_hash >>> 0).toString(16).toUpperCase().padStart(8, '0')}`]);
    } else if (st.status === 'bootsel') {
      rows.push(['연결 상태', 'RP2040 BOOTSEL 모드 (펌웨어 저장 준비 완료)']);
      rows.push(['드라이브', st.drive]);
      rows.push(['안내', '아래 [펌웨어 저장] 버튼을 누르면 Chaino 펌웨어(.uf2)가 보드에 기록됩니다.']);
    } else if (detail === 'busy') {
      rows.push(['연결 상태', 'Chaino 감지됨 (포트 점유 또는 접근 불가)']);
      rows.push(['USB 포트', st.port || '알 수 없음']);
      rows.push(['안내', '시리얼 모니터나 다른 프로그램이 포트를 사용 중인지 확인해 주세요.']);
    } else if (detail === 'rp2040_other_fw') {
      rows.push(['연결 상태', 'RP2040 감지됨 (Sofia 펌웨어 미설치)']);
      rows.push(['안내', 'BOOTSEL 버튼을 누른 채 USB를 연결한 뒤 Chaino 펌웨어를 저장해 주세요.']);
    } else if (detail === 'foreign') {
      rows.push(['연결 상태', 'Chaino 미연결 (다른 보드 감지됨)']);
      rows.push(['감지된 보드', (st.foreign_boards || []).join(', ') || '알 수 없음']);
      rows.push(['안내', '현재 연결된 보드는 RP2040이 아닙니다. Chaino 보드를 연결해 주세요.']);
    } else if (detail === 'uart_bridge') {
      rows.push(['연결 상태', 'Chaino 미연결 (외장 USB-UART 브리지 감지됨)']);
      rows.push(['안내', '자동 리셋 방지를 위해 브리지 포트를 열지 않았습니다. Chaino 보드를 연결해 주세요.']);
    } else {
      rows.push(['연결 상태', '미연결']);
      rows.push(['안내', 'Chaino 보드를 USB로 연결해 주세요. 최초 펌웨어 설치 시 BOOTSEL 버튼을 누른 채 연결합니다.']);
    }
    return rows;
  }

  function buildDevicesSection(devices) {
    if (!Array.isArray(devices) || !devices.length) return null;
    const sec = document.createElement('div');
    sec.className = 'chaino-devices';

    const title = document.createElement('div');
    title.className = 'chaino-section-title';
    title.textContent = `감지된 USB 보드 / 포트 (${devices.length})`;
    sec.appendChild(title);

    const tbl = document.createElement('table');
    tbl.className = 'chaino-dev-table';
    const thead = document.createElement('thead');
    const hr = document.createElement('tr');
    for (const h of ['포트 / 모드', '판별', '근거', '확실도']) {
      const th = document.createElement('th');
      th.textContent = h;
      hr.appendChild(th);
    }
    thead.appendChild(hr);
    tbl.appendChild(thead);

    const tbody = document.createElement('tbody');
    for (const d of devices) {
      const tr = document.createElement('tr');
      const portText = (d.ports && d.ports.length)
        ? d.ports.join(', ')
        : (d.drive ? d.drive : (d.mode === 'bootloader' ? 'HID 부트로더' : (d.mode || '-')));
      const statusSuffix = d.probe_error === 'busy' ? ' (점유됨)' : '';
      const cells = [
        portText + statusSuffix,
        d.label || d.family || '알 수 없음',
        d.reason || (d.vid_hex && d.pid_hex ? `USB ${d.vid_hex}:${d.pid_hex}` : '-'),
        confidenceLabel(d.confidence),
      ];
      cells.forEach((txt, idx) => {
        const td = document.createElement('td');
        if (idx === 3) {
          const badge = document.createElement('span');
          badge.className = `chaino-conf conf-${d.confidence || 'unknown'}`;
          badge.textContent = txt;
          td.appendChild(badge);
        } else {
          td.textContent = txt;
        }
        tr.appendChild(td);
      });
      tbody.appendChild(tr);
    }
    tbl.appendChild(tbody);
    sec.appendChild(tbl);
    return sec;
  }

  function buildChainControlSection(st) {
    if (st.status !== 'sofia') return null;
    const inf = st.info || {};
    const isSlave = inf.role === 'slave' || inf.state === 'SLAVE';
    const isRunning = inf.state === 'RUNNING';
    const sec = document.createElement('div');
    sec.className = 'chaino-devices';

    const title = document.createElement('div');
    title.className = 'chaino-section-title';
    title.textContent = isSlave ? '슬레이브 I²C 주소 설정' : 'I²C 체인 관리';
    sec.appendChild(title);

    const row = document.createElement('div');
    row.className = 'chaino-inline';

    const addrInput = document.createElement('input');
    addrInput.type = 'text';
    addrInput.className = 'chaino-input';
    addrInput.placeholder = '예: 0x41';
    addrInput.value = inf.saved_addr_hex || inf.chain_addr_hex || '0x40';
    addrInput.disabled = isRunning;

    const setSelfBtn = document.createElement('button');
    setSelfBtn.className = 'tb-btn';
    setSelfBtn.textContent = '이 보드 주소 저장';
    setSelfBtn.disabled = isRunning;
    if (isRunning) setSelfBtn.title = '프로그램 실행 중에는 주소를 변경할 수 없습니다 (먼저 중단하세요)';

    const logEl = document.createElement('div');
    logEl.className = 'chaino-path';
    if (isRunning) {
      logEl.textContent = '프로그램이 실행 중입니다. 체인 스캔 및 주소 변경은 실행을 중단한 뒤 사용할 수 있습니다.';
    }

    setSelfBtn.addEventListener('click', async () => {
      const val = addrInput.value.trim();
      if (!val) return;
      logEl.textContent = '주소 저장 중...';
      const r = await api.setAddr({ port: st.port, newAddr: val });
      logEl.textContent = r.message || (r.ok ? '저장 완료' : '저장 실패');
      if (r.ok) await refreshStatus(true);
    });

    row.appendChild(addrInput);
    row.appendChild(setSelfBtn);

    if (!isSlave) {
      const scanBtn = document.createElement('button');
      scanBtn.className = 'tb-btn';
      scanBtn.textContent = '체인 스캔';
      scanBtn.disabled = isRunning;
      if (isRunning) scanBtn.title = '프로그램 실행 중에는 체인을 스캔할 수 없습니다 (먼저 중단하세요)';
      scanBtn.addEventListener('click', async () => {
        logEl.textContent = 'I²C 체인 스캔 중...';
        const r = await api.scanI2c(st.port);
        if (!r.ok) {
          logEl.textContent = r.message || '스캔 실패';
        } else if (!r.nodes || !r.nodes.length) {
          logEl.textContent = '연결된 슬레이브 노드가 없습니다.';
        } else {
          const listText = r.nodes.map((n) => `${n.addr_hex} (${n.who})`).join(', ');
          if (r.truncated) {
            const total = r.total || r.nodes.length;
            logEl.textContent = `감지된 슬레이브 (${r.nodes.length}/${total}대 표시 — USB 스캔 최대 ${r.nodes.length}대 제한, 전체 목록은 ch.scan() 사용): ${listText}`;
          } else {
            logEl.textContent = `감지된 슬레이브 (${r.nodes.length}대): ${listText}`;
          }
        }
      });
      row.appendChild(scanBtn);
    }

    sec.appendChild(row);
    sec.appendChild(logEl);
    return sec;
  }

  async function openStatusModal() {
    const st = (await refreshStatus(false)) || EMPTY_STATUS;
    const detail = st.status_detail || st.status;
    const wrap = document.createElement('div');
    wrap.className = 'chaino-modal';

    const banner = document.createElement('div');
    banner.className = `chaino-banner status-${st.status || 'disconnected'}`;
    banner.textContent = st.message || '상태를 확인했습니다.';
    wrap.appendChild(banner);

    const table = document.createElement('table');
    table.className = 'chaino-table';
    for (const [k, v] of makeInfoRows(st)) {
      const tr = document.createElement('tr');
      const th = document.createElement('th');
      const td = document.createElement('td');
      th.textContent = k;
      td.textContent = v;
      tr.appendChild(th);
      tr.appendChild(td);
      table.appendChild(tr);
    }
    wrap.appendChild(table);

    const chainSec = buildChainControlSection(st);
    if (chainSec) wrap.appendChild(chainSec);

    const devSec = buildDevicesSection(st.devices);
    if (devSec) wrap.appendChild(devSec);

    const canFlashPrimary = st.status === 'bootsel' || detail === 'rp2040_other_fw';
    const actions = [
      { label: '다시 확인', onClick: () => openStatusModal() },
      { label: '펌웨어 저장...', primary: canFlashPrimary, onClick: () => { closeModal(); openFlashModal(); } },
      { label: '닫기', primary: !canFlashPrimary, onClick: () => closeModal() },
    ];
    openModal({ title: 'Chaino USB 연결 상태', bodyEl: wrap, actions });
  }

  async function openFlashModal(customUf2Path = null, selectedBoard = 'hana') {
    const st = (await refreshStatus(false)) || EMPTY_STATUS;
    const detail = st.status_detail || st.status;
    const variants = st.uf2_variants || {};
    const vInfo = variants[selectedBoard] || {};
    const uf2File = customUf2Path || vInfo.path || st.uf2_path;
    const hasUf2 = customUf2Path ? true : Boolean(vInfo.ready !== undefined ? vInfo.ready : st.uf2_ready);
    const isRp2040Target = st.status === 'bootsel' || st.status === 'sofia' || detail === 'rp2040_other_fw' || detail === 'bootsel_unmounted';
    const isForeignOnly = detail === 'foreign' || detail === 'uart_bridge';

    const wrap = document.createElement('div');
    wrap.className = 'chaino-modal';

    const msgBox = document.createElement('div');
    msgBox.className = `chaino-banner status-${st.status || 'disconnected'}`;
    if (!hasUf2) {
      msgBox.textContent = `내장된 sofia-chaino-${selectedBoard}.uf2 파일이 없습니다. [UF2 파일 선택]을 누르거나 build.py --uf2로 빌드해 주세요.`;
    } else if (st.status === 'bootsel') {
      msgBox.textContent = `RP2040 BOOTSEL 드라이브(${st.drive})가 감지되었습니다. 지금 바로 Chaino 펌웨어를 저장할 수 있습니다.`;
    } else if (st.status === 'sofia') {
      msgBox.textContent = `Chaino 펌웨어가 실행 중인 보드(${st.port})가 감지되었습니다. 저장을 누르면 자동으로 BOOTSEL로 재부팅 후 새 펌웨어를 기록합니다.`;
    } else if (isForeignOnly) {
      msgBox.textContent = `${st.message}\nRP2040 전용 펌웨어(.uf2)는 다른 보드에 저장할 수 없습니다.`;
    } else {
      msgBox.textContent = '1) 보드의 BOOTSEL 버튼을 누른 상태에서 USB 케이블을 연결하세요.\n2) RPI-RP2 드라이브가 나타나면 [연결 다시 확인] 또는 [펌웨어 저장]을 누르세요.';
    }
    wrap.appendChild(msgBox);

    if (!customUf2Path) {
      const boardRow = document.createElement('div');
      boardRow.className = 'chaino-inline';
      const lbl = document.createElement('span');
      lbl.className = 'chaino-section-title';
      lbl.textContent = '보드 프로필:';
      const sel = document.createElement('select');
      sel.className = 'chaino-input';
      for (const [val, txt] of [['hana', 'Chaino_Hana (RP2040-Zero)'], ['pico', 'Raspberry Pi Pico']]) {
        const opt = document.createElement('option');
        opt.value = val;
        opt.textContent = txt;
        if (val === selectedBoard) opt.selected = true;
        sel.appendChild(opt);
      }
      sel.addEventListener('change', () => openFlashModal(null, sel.value));
      boardRow.appendChild(lbl);
      boardRow.appendChild(sel);
      wrap.appendChild(boardRow);
    }

    if (isForeignOnly) {
      const devSec = buildDevicesSection(st.devices);
      if (devSec) wrap.appendChild(devSec);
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
      logEl.textContent = '펌웨어를 Chaino 보드에 저장하는 중입니다... (재부팅 포함 최대 10초 소요)';
      appendOutput('[chaino] Sofia 펌웨어(.uf2) 저장 시작...\n');
      showPanel('output');
      const res = await api.flashUf2({
        board: customUf2Path ? null : selectedBoard,
        uf2Path: uf2File,
        port: st.status === 'sofia' ? st.port : null,
      });
      logEl.textContent = res.message || (res.ok ? '저장 완료' : '저장 실패');
      appendOutput(`[chaino] ${res.message}\n`, res.ok ? undefined : 'stderr');
      await refreshStatus(true);
    }

    openModal({
      title: 'Chaino에 Sofia 펌웨어 저장 (.uf2)',
      bodyEl: wrap,
      actions: [
        {
          label: 'UF2 파일 선택...',
          onClick: async () => {
            const picked = await api.pickUf2();
            if (picked) openFlashModal(picked, selectedBoard);
          },
        },
        { label: '연결 다시 확인', primary: !isRp2040Target, onClick: () => openFlashModal(customUf2Path, selectedBoard) },
        { label: '펌웨어 저장', primary: hasUf2 && isRp2040Target, onClick: () => { if (hasUf2) doFlash(); } },
        { label: '닫기', onClick: () => closeModal() },
      ],
    });
  }

  statusBtn.addEventListener('click', () => openStatusModal());
  flashBtn.addEventListener('click', () => openFlashModal());

  ide.addMenu({
    id: 'chaino',
    label: 'Chaino',
    items: () => {
      const isSofia = !!(lastStatus && lastStatus.status === 'sofia');
      return [
        { id: 'chaino.status', label: 'USB 연결 및 체인 상태...', action: () => openStatusModal() },
        { id: 'chaino.flash', label: 'Chaino 펌웨어 저장 (.uf2)...', action: () => openFlashModal() },
        { sep: true },
        {
          id: 'chaino.stop',
          label: '보드 실행 중단 (STOP)',
          enabled: isSofia,
          title: isSofia ? '' : 'Chaino 보드가 연결되어 있어야 합니다',
          action: async () => {
            const r = await api.stop(lastStatus && lastStatus.port);
            appendOutput(`[chaino] ${r.message || (r.ok ? '중단됨' : '중단 실패')}\n`, r.ok ? undefined : 'stderr');
            showPanel('output');
          },
        },
        {
          id: 'chaino.erase',
          label: 'Flash 슬롯 초기화',
          enabled: isSofia,
          title: isSofia ? '' : 'Chaino 보드가 연결되어 있어야 합니다',
          action: async () => {
            const r = await api.erase(lastStatus && lastStatus.port);
            appendOutput(`[chaino] ${r.message || (r.ok ? '초기화 완료' : '초기화 실패')}\n`, r.ok ? undefined : 'stderr');
            showPanel('output');
          },
        },
      ];
    },
  }, 'examples');

  ide.addProjectTemplate({ id: 'chaino', label: 'Chaino 보드 (main.sf + config.sf)', example: 'my-chaino' });
  ide.addRunNote('chaino', '(Chaino 보드 Flash에 .sfc 업로드 및 실행 중. Shift+F5로 중단한다)\n');

  setTimeout(() => { refreshStatus(true); }, 600);

  Object.assign(ide.testHooks, {
    chainoRefresh: refreshStatus,
    chainoStatus: () => lastStatus,
    chainoOpenStatus: openStatusModal,
    chainoOpenFlash: openFlashModal,
  });
}

window.SofiaIde.register({ id: 'chaino', name: 'Chaino', setup: setupChaino });
