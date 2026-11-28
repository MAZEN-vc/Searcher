// Desktop Widget WebView2 controller

import { bridge } from './bridge.js';
import {
  state,
  mergeSettings,
  escapeHtml,
  formatBytes,
  getIconUrl,
  applyThemeAndAppearance,
  showToast,
  WIDGET_SECTION_META,
  normalizeWidgetSectionOrder,
} from './state.js';
import { evaluateQuickCalc } from './calculator.js';
import { ResultsView } from './results_view.js';
import { ContextMenu } from './context_menu.js';

const FOLDER_SVG = `<svg width="16" height="16" viewBox="0 0 24 24" fill="none"><path d="M3 6.5A2.5 2.5 0 0 1 5.5 4h3.9c.7 0 1.35.3 1.8.82l1.1 1.28c.28.32.68.5 1.1.5H18.5A2.5 2.5 0 0 1 21 9.1v8.4a2.5 2.5 0 0 1-2.5 2.5h-13A2.5 2.5 0 0 1 3 17.5v-11z" fill="var(--accent)" fill-opacity="0.88"/></svg>`;
const FILE_SVG = `<svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><path d="M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8z"/><polyline points="14 2 14 8 20 8"/></svg>`;

const ACTION_ICONS = {
  open: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M18 13v6a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2h6"/><polyline points="15 4 20 4 20 9"/><line x1="10" y1="14" x2="20" y2="4"/></svg>`,
  reveal: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M21 19a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h4.5l2 2.5H19a2 2 0 0 1 2 2z"/></svg>`,
  copyPath: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="9" y="9" width="12" height="12" rx="2"/><path d="M5 15H4a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v1"/></svg>`,
  terminal: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><polyline points="4 17 10 11 4 5"/><line x1="12" y1="19" x2="20" y2="19"/></svg>`,
};

const els = {
  resizeHandles: document.getElementById('widget-resize-handles'),
  dragHandle: document.getElementById('widget-drag-handle'),
  lockPill: document.getElementById('widget-lock-pill'),
  btnLock: document.getElementById('btn-widget-lock'),
  iconLockOpen: document.getElementById('icon-lock-open'),
  iconLockClosed: document.getElementById('icon-lock-closed'),
  btnExpand: document.getElementById('btn-widget-expand'),
  btnSettings: document.getElementById('btn-widget-settings'),
  btnHide: document.getElementById('btn-widget-hide'),

  searchIcon: document.getElementById('widget-search-icon'),
  searchSpinner: document.getElementById('widget-search-spinner'),
  searchInput: document.getElementById('widget-search-input'),
  btnClear: document.getElementById('btn-widget-clear'),

  idlePanel: document.getElementById('widget-idle-panel'),
  resultsPane: document.getElementById('widget-results-pane'),
  columnsHeader: document.getElementById('widget-columns-header'),
  resultsScroll: document.getElementById('widget-results-scroll'),
  resultsSpacer: document.getElementById('widget-results-spacer'),
  resultsViewport: document.getElementById('widget-results-viewport'),
  resultsEmpty: document.getElementById('widget-results-empty'),

  statusDot: document.getElementById('widget-status-dot'),
  statusText: document.getElementById('widget-status-text'),
  resultsStats: document.getElementById('widget-results-stats'),

  contextMenuEl: document.getElementById('context-menu'),
  confirmModalEl: document.getElementById('confirm-modal'),
  confirmTitle: document.getElementById('confirm-title'),
  confirmMessage: document.getElementById('confirm-message'),
  confirmDetail: document.getElementById('confirm-detail'),
  confirmOkBtn: document.getElementById('confirm-ok-btn'),
  confirmCancelBtn: document.getElementById('confirm-cancel-btn'),
  confirmCloseX: document.getElementById('confirm-close-x'),
};

state.windowMode = 'widget';

let searchDebounceTimer = null;
let pendingConfirmAction = null;
let frecentItems = [];
let frecentRefreshPending = false;
let frecentRefreshQueued = false;
let dragSectionId = null;
let activeCalcResult = null;
let drivesRefreshTimer = null;

const calcCardEl = document.createElement('div');
calcCardEl.id = 'widget-calc-card';
calcCardEl.className = 'quick-utility-card widget-calc-card hidden';
if (els.resultsPane) {
  els.resultsPane.prepend(calcCardEl);
}

// --- Confirmation Dialog ---
function openConfirmDialog({ title, message, detail = '', confirmLabel = 'Confirm', danger = true, onConfirm }) {
  els.confirmTitle.textContent = title || 'Confirm';
  els.confirmMessage.textContent = message || '';
  if (detail) {
    els.confirmDetail.textContent = detail;
    els.confirmDetail.classList.remove('hidden');
  } else {
    els.confirmDetail.classList.add('hidden');
  }
  els.confirmOkBtn.textContent = confirmLabel;
  els.confirmOkBtn.className = `btn ${danger ? 'btn-danger' : 'btn-primary'}`;
  pendingConfirmAction = onConfirm;
  els.confirmModalEl.classList.remove('hidden');
  els.confirmOkBtn.focus();
}

function closeConfirmDialog() {
  els.confirmModalEl.classList.add('hidden');
  pendingConfirmAction = null;
}

els.confirmCancelBtn.addEventListener('click', closeConfirmDialog);
els.confirmCloseX.addEventListener('click', closeConfirmDialog);
els.confirmModalEl.addEventListener('mousedown', (e) => {
  if (e.target === els.confirmModalEl) closeConfirmDialog();
});
els.confirmOkBtn.addEventListener('click', async () => {
  const fn = pendingConfirmAction;
  closeConfirmDialog();
  if (fn) {
    try {
      await fn();
    } catch (err) {
      showToast(err?.message || 'Action failed', 'error', 3500);
    }
  }
});

// --- Shared Components ---
const contextMenu = new ContextMenu({
  el: els.contextMenuEl,
  onAction: (act, hit) => executeAction(act, hit),
  onTogglePin: (path, label) => handleTogglePin(path, label),
  onRequestDelete: (hit) => requestDeleteHit(hit),
});

const resultsView = new ResultsView({
  headerEl: els.columnsHeader,
  scrollEl: els.resultsScroll,
  spacerEl: els.resultsSpacer,
  viewportEl: els.resultsViewport,
  emptyEl: els.resultsEmpty,
  onSelect: (idx, opts) => selectIndex(idx, opts),
  onActivate: (hit) => {
    const act = state.settings.defaultDoubleClickAction || 'reveal';
    executeAction(act, hit);
  },
  onAction: (act, hit) => executeAction(act, hit),
  onContextMenu: (hit, x, y) => contextMenu.open(hit, x, y),
  onSortChange: () => {},
  onNeedMetadata: async (ids) => {
    try {
      const res = await bridge.requestMetadata(ids);
      if (Array.isArray(res?.items) && res.items.length > 0) {
        resultsView.updateMetadata(res.items);
      }
    } catch {
      // Ignore transient metadata hydration errors
    }
  },
});

// --- UI Helpers ---
function updateHeaderUi() {
  const locked = !!state.settings.widget?.locked;
  document.body.classList.toggle('widget-locked', locked);
  els.btnLock.classList.toggle('active', locked);
  els.btnLock.title = locked ? 'Unlock position & size' : 'Lock position & size';
  els.iconLockOpen.classList.toggle('hidden', locked);
  els.iconLockClosed.classList.toggle('hidden', !locked);
  els.lockPill.classList.toggle('hidden', !locked);
  els.dragHandle.classList.toggle('locked', locked);
  els.dragHandle.title = locked ? 'Widget is locked' : 'Drag to move widget (hold Alt for free placement)';
}

function updateSearchChrome() {
  const hasQuery = state.query.trim().length > 0;
  els.btnClear.classList.toggle('hidden', state.query.length === 0);
  els.idlePanel.classList.toggle('hidden', hasQuery);
  els.resultsPane.classList.toggle('hidden', !hasQuery);
  if (!hasQuery) {
    els.resultsStats.textContent = '';
  }
}

function setSpinner(active) {
  els.searchSpinner.classList.toggle('hidden', !active);
  els.searchIcon.classList.toggle('hidden', active);
}

function updateIndexStatusUi() {
  const st = state.indexStatus || {};
  const count = Number(st.totalItems ?? st.indexedCount ?? st.totalEntries ?? st.count ?? 0);
  const phase = String(st.phase || st.stateText || st.state || (st.ready ? 'ready' : 'indexing')).toLowerCase();
  const isBusy = typeof st.indexing === 'boolean'
    ? st.indexing
    : (phase.includes('scan') || phase.includes('index') || phase.includes('enum') || phase.includes('load') || phase.includes('init'));

  els.statusDot.classList.toggle('busy', isBusy);
  els.statusDot.classList.toggle('ready', !isBusy);

  if (isBusy) {
    const vol = st.activeVolume || st.activeLabel || '';
    els.statusText.textContent = count > 0
      ? `Indexing${vol ? ` ${vol}` : ''} (${count.toLocaleString()})...`
      : `Indexing${vol ? ` ${vol}` : ''}...`;
  } else if (phase === 'error' && st.message) {
    els.statusText.textContent = st.message;
  } else {
    els.statusText.textContent = `${count.toLocaleString()} items indexed`;
  }
}

function updateResultStatsUi() {
  if (!state.query.trim()) {
    els.resultsStats.textContent = '';
    return;
  }
  if (activeCalcResult?.explicit) {
    els.resultsStats.textContent = 'Calculator';
    return;
  }
  const shown = state.hits.length;
  const total = state.totalMatches || shown;
  const ms = typeof state.elapsedMs === 'number' ? state.elapsedMs.toFixed(1) : '0.0';
  els.resultsStats.textContent = total > shown
    ? `${shown.toLocaleString()} / ${total.toLocaleString()} (${ms} ms)`
    : `${total.toLocaleString()} ${total === 1 ? 'match' : 'matches'} (${ms} ms)`;
}

function persistWidgetState() {
  bridge.widgetControl({
    op: 'saveWidgetState',
    widget: state.settings.widget,
  }).catch(() => {});
}

// --- Idle Sections Rendering ---
function normalizePathKey(p) {
  let s = String(p || '').trim().replace(/\//g, '\\').toLowerCase();
  while (s.length > 3 && s.endsWith('\\')) {
    s = s.slice(0, -1);
  }
  return s;
}

function isDriveRootPath(p) {
  return /^[a-z]:[\\/]*$/i.test(String(p || '').trim());
}

function getVisibleFrecentItems() {
  const pinnedSet = new Set(
    (state.settings.pinnedFolders || []).map((p) => normalizePathKey(p.path)).filter(Boolean)
  );
  return frecentItems.filter((item) => {
    const fullPath = item?.fullPath || '';
    if (isDriveRootPath(fullPath)) return false;
    if (pinnedSet.size > 0 && pinnedSet.has(normalizePathKey(fullPath))) return false;
    return true;
  });
}

function renderPinnedBody() {
  const pins = state.settings.pinnedFolders || [];
  if (pins.length === 0) {
    return `<div class="widget-sec-empty">No pinned folders yet — right-click a folder to pin it.</div>`;
  }
  return `
    <div class="widget-pin-list">
      ${pins.map((p) => `
        <div class="widget-pin-item">
          <button class="widget-pin-btn" data-pin-open="${escapeHtml(p.path)}" type="button" title="Open ${escapeHtml(p.path)}">
            <span>📌</span>
            <span class="widget-pin-label">${escapeHtml(p.label || p.path)}</span>
          </button>
          <button class="widget-pin-search" data-pin-search="${escapeHtml(p.path)}" type="button" title="Search inside ${escapeHtml(p.path)}">🔍</button>
          <button class="widget-pin-remove" data-pin-remove="${escapeHtml(p.path)}" type="button" title="Unpin">×</button>
        </div>
      `).join('')}
    </div>
  `;
}

function renderFrecentBody(items = getVisibleFrecentItems()) {
  if (!items.length) {
    return `<div class="widget-sec-empty">Recently opened files will appear here.</div>`;
  }
  return items.map((item, idx) => {
    const iconUrl = getIconUrl(item, 'sm');
    const fallbackSvg = item.isDir ? FOLDER_SVG : FILE_SVG;
    return `
      <div class="widget-frecent-row" data-frecent-idx="${idx}" title="${escapeHtml(item.fullPath || '')}">
        <div class="widget-frecent-icon-wrap">
          ${state.settings.showIcons ? `<img class="widget-frecent-icon" src="${escapeHtml(iconUrl)}" alt="" decoding="async" style="display:none" />` : ''}
          <span class="row-icon-fallback">${fallbackSvg}</span>
        </div>
        <div class="widget-frecent-main">
          <div class="widget-frecent-name">${escapeHtml(item.name || item.fullPath)}</div>
          <div class="widget-frecent-path">${escapeHtml(item.parentPath || '')}</div>
        </div>
        <div class="row-hover-actions">
          <button class="row-act-btn" data-act="open" type="button" title="Open">${ACTION_ICONS.open}</button>
          <button class="row-act-btn" data-act="reveal" type="button" title="Reveal in Explorer">${ACTION_ICONS.reveal}</button>
          <button class="row-act-btn" data-act="copyPath" type="button" title="Copy Path">${ACTION_ICONS.copyPath}</button>
          <button class="row-act-btn" data-act="terminal" type="button" title="Open Terminal Here">${ACTION_ICONS.terminal}</button>
        </div>
      </div>
    `;
  }).join('');
}

function renderRecentSearchesBody() {
  const recents = (state.settings.recentSearches || []).slice(0, 5);
  if (!recents.length) {
    return `<div class="widget-sec-empty">Recent searches will appear here.</div>`;
  }
  return `
    <div class="widget-recent-list">
      ${recents.map((q) => `
        <button class="widget-recent-pill" data-recent-q="${escapeHtml(q)}" type="button" title="${escapeHtml(q)}">
          <span>🕒</span>
          <span class="widget-recent-text">${escapeHtml(q)}</span>
        </button>
      `).join('')}
    </div>
  `;
}

function renderDrivesBody() {
  const drives = state.detectedDrives || [];
  if (!drives.length) {
    return `<div class="widget-sec-empty">No fixed drives detected.</div>`;
  }
  return drives.map((d) => {
    const letter = typeof d === 'string' ? d : (d.letter || '');
    const label = typeof d === 'object' && d?.label ? `${letter} (${d.label})` : letter;
    const total = Number(d?.totalBytes || 0);
    const free = Number(d?.freeBytes || 0);
    const usedPct = total > 0 ? Math.max(0, Math.min(100, Math.round(((total - free) / total) * 100))) : 0;
    const barClass = usedPct >= 92 ? 'crit' : (usedPct >= 80 ? 'warn' : '');
    const spaceText = total > 0 ? `${formatBytes(free)} free of ${formatBytes(total)}` : '';
    const rootPath = letter.endsWith('\\') ? letter : `${letter}\\`;
    return `
      <div class="widget-drive-card" data-drive-open="${escapeHtml(rootPath)}" role="button" tabindex="0" title="Open ${escapeHtml(rootPath)}">
        <div class="widget-drive-top">
          <span class="widget-drive-name">💾 ${escapeHtml(label)}</span>
          <span class="widget-drive-space">${escapeHtml(spaceText)}</span>
        </div>
        ${total > 0 ? `
          <div class="widget-drive-bar-track">
            <div class="widget-drive-bar-fill ${barClass}" style="width:${usedPct}%"></div>
          </div>
        ` : ''}
      </div>
    `;
  }).join('');
}

function renderIdlePanel() {
  const w = state.settings.widget || {};
  const order = normalizeWidgetSectionOrder(w.sectionOrder);
  const vis = w.sectionVisible || {};
  const collapsed = w.sectionCollapsed || {};
  const labelMap = new Map(WIDGET_SECTION_META.map((m) => [m.id, m.label]));

  const visibleSections = order.filter((id) => vis[id] !== false);
  if (visibleSections.length === 0) {
    els.idlePanel.innerHTML = `<div class="widget-idle-empty">All sections are hidden. Enable sections in Widget Settings.</div>`;
    return;
  }

  const visibleFrecent = getVisibleFrecentItems();
  const bodyRenderers = {
    pinned: { render: renderPinnedBody, count: (state.settings.pinnedFolders || []).length },
    frecent: { render: () => renderFrecentBody(visibleFrecent), count: visibleFrecent.length },
    recentSearches: { render: renderRecentSearchesBody, count: Math.min(5, (state.settings.recentSearches || []).length) },
    drives: { render: renderDrivesBody, count: (state.detectedDrives || []).length },
  };

  els.idlePanel.innerHTML = visibleSections.map((secId) => {
    const isCollapsed = !!collapsed[secId];
    const info = bodyRenderers[secId];
    const title = labelMap.get(secId) || secId;
    return `
      <section class="widget-section ${isCollapsed ? 'collapsed' : ''}" data-sec-id="${escapeHtml(secId)}">
        <div class="widget-sec-header" draggable="true" data-sec-hdr="${escapeHtml(secId)}">
          <span class="widget-sec-grip" title="Drag to reorder">⋮⋮</span>
          <span class="widget-sec-chevron">${isCollapsed ? '▸' : '▾'}</span>
          <span class="widget-sec-title">${escapeHtml(title)}</span>
          <span class="widget-sec-count">${info.count > 0 ? info.count : ''}</span>
        </div>
        <div class="widget-sec-body">${info.render()}</div>
      </section>
    `;
  }).join('');

  bindIdlePanelEvents(visibleFrecent);
}

function bindIdlePanelEvents(visibleFrecent = getVisibleFrecentItems()) {
  // Image load handlers for frecent icons
  els.idlePanel.querySelectorAll('.widget-frecent-icon').forEach((img) => {
    const fallback = img.parentElement?.querySelector('.row-icon-fallback');
    const showImg = () => {
      img.style.display = 'block';
      if (fallback) fallback.style.display = 'none';
    };
    const showFallback = () => {
      img.style.display = 'none';
      if (fallback) fallback.style.display = 'flex';
    };
    img.addEventListener('load', showImg);
    img.addEventListener('error', showFallback);
    if (img.complete && img.naturalWidth > 0) showImg();
  });

  // Collapse toggle & drag-to-reorder on section headers
  els.idlePanel.querySelectorAll('.widget-sec-header').forEach((hdr) => {
    const secId = hdr.dataset.secHdr;
    const secEl = hdr.closest('.widget-section');

    hdr.addEventListener('click', (e) => {
      if (e.target.closest('.widget-sec-grip')) return;
      if (!state.settings.widget.sectionCollapsed) {
        state.settings.widget.sectionCollapsed = {};
      }
      const next = !state.settings.widget.sectionCollapsed[secId];
      state.settings.widget.sectionCollapsed[secId] = next;
      secEl.classList.toggle('collapsed', next);
      hdr.querySelector('.widget-sec-chevron').textContent = next ? '▸' : '▾';
      persistWidgetState();
    });

    hdr.addEventListener('dragstart', (e) => {
      dragSectionId = secId;
      secEl.classList.add('dragging');
      if (e.dataTransfer) {
        e.dataTransfer.effectAllowed = 'move';
        e.dataTransfer.setData('text/plain', secId);
      }
    });

    hdr.addEventListener('dragend', () => {
      dragSectionId = null;
      els.idlePanel.querySelectorAll('.widget-section').forEach((el) => {
        el.classList.remove('dragging', 'drag-over');
      });
    });
  });

  els.idlePanel.querySelectorAll('.widget-section').forEach((secEl) => {
    const targetId = secEl.dataset.secId;

    secEl.addEventListener('dragover', (e) => {
      if (!dragSectionId || dragSectionId === targetId) return;
      e.preventDefault();
      secEl.classList.add('drag-over');
    });

    secEl.addEventListener('dragleave', () => {
      secEl.classList.remove('drag-over');
    });

    secEl.addEventListener('drop', (e) => {
      e.preventDefault();
      secEl.classList.remove('drag-over');
      if (!dragSectionId || dragSectionId === targetId) return;

      const order = normalizeWidgetSectionOrder(state.settings.widget.sectionOrder);
      const fromIdx = order.indexOf(dragSectionId);
      const toIdx = order.indexOf(targetId);
      if (fromIdx === -1 || toIdx === -1) return;

      order.splice(fromIdx, 1);
      order.splice(toIdx, 0, dragSectionId);
      state.settings.widget.sectionOrder = order;
      dragSectionId = null;
      renderIdlePanel();
      persistWidgetState();
    });
  });

  // Pinned folders: open in Explorer / search inside / unpin
  els.idlePanel.querySelectorAll('[data-pin-open]').forEach((btn) => {
    btn.addEventListener('click', () => {
      const path = btn.dataset.pinOpen;
      executeAction('open', { id: 0, fullPath: path, isDir: true, name: path });
    });
  });
  els.idlePanel.querySelectorAll('[data-pin-search]').forEach((btn) => {
    btn.addEventListener('click', (e) => {
      e.stopPropagation();
      setQueryAndSearch(`path:"${btn.dataset.pinSearch}" `);
    });
  });
  els.idlePanel.querySelectorAll('[data-pin-remove]').forEach((btn) => {
    btn.addEventListener('click', (e) => {
      e.stopPropagation();
      handleTogglePin(btn.dataset.pinRemove, '');
    });
  });

  // Frecent rows: hover action buttons, row click, right-click context menu
  els.idlePanel.querySelectorAll('.widget-frecent-row').forEach((row) => {
    const item = visibleFrecent[Number(row.dataset.frecentIdx)];
    if (!item) return;

    row.addEventListener('click', (e) => {
      const actBtn = e.target.closest('.row-act-btn');
      if (actBtn) {
        e.stopPropagation();
        executeAction(actBtn.dataset.act, item);
        return;
      }
      const defAct = state.settings.defaultEnterAction || 'reveal';
      executeAction(defAct, item);
    });

    row.addEventListener('contextmenu', (e) => {
      e.preventDefault();
      contextMenu.open(item, e.clientX, e.clientY);
    });
  });

  // Recent searches: click to re-run
  els.idlePanel.querySelectorAll('[data-recent-q]').forEach((btn) => {
    btn.addEventListener('click', () => {
      setQueryAndSearch(btn.dataset.recentQ);
    });
  });

  // Drives: click card to open in Explorer
  els.idlePanel.querySelectorAll('[data-drive-open]').forEach((card) => {
    card.addEventListener('click', () => {
      const path = card.dataset.driveOpen;
      executeAction('open', { id: 0, fullPath: path, isDir: true, name: path });
    });
    card.addEventListener('keydown', (e) => {
      if (e.key === 'Enter' || e.key === ' ') {
        e.preventDefault();
        const path = card.dataset.driveOpen;
        executeAction('open', { id: 0, fullPath: path, isDir: true, name: path });
      }
    });
  });
}

// --- Search & Results ---
async function copyCalcResult(value) {
  const text = String(value ?? '');
  try {
    await bridge.copyText(text);
    showToast(`Copied ${text}`, 'success');
  } catch {
    try {
      await navigator.clipboard.writeText(text);
      showToast(`Copied ${text}`, 'success');
    } catch (err) {
      showToast(`Copy failed: ${err?.message || 'Clipboard unavailable'}`, 'error');
    }
  }
}

function renderWidgetCalcCard(calc) {
  if (!calc) {
    calcCardEl.classList.add('hidden');
    calcCardEl.innerHTML = '';
    els.resultsPane.classList.remove('widget-calc-explicit');
    return;
  }
  calcCardEl.innerHTML = `
    <div class="quick-util-row quick-util-calc">
      <div class="quick-util-badge" aria-hidden="true">=</div>
      <div class="quick-util-main">
        <div class="quick-util-value mono">${escapeHtml(calc.formatted)}</div>
        <div class="quick-util-detail">${escapeHtml(calc.detail)}${calc.explicit ? ' · Enter to copy' : ''}</div>
      </div>
      <div class="quick-util-actions">
        <button class="btn btn-sm btn-primary" data-widget-copy-calc="1" type="button">Copy</button>
      </div>
    </div>
  `;
  calcCardEl.classList.remove('hidden');
  els.resultsPane.classList.toggle('widget-calc-explicit', !!calc.explicit);
  calcCardEl.querySelector('[data-widget-copy-calc]')?.addEventListener('click', () => {
    copyCalcResult(calc.rawValue);
    els.searchInput.focus();
  });
}

function setQueryAndSearch(text) {
  state.query = text;
  els.searchInput.value = text;
  updateSearchChrome();
  triggerSearch(true);
  els.searchInput.focus();
  els.searchInput.setSelectionRange(text.length, text.length);
}

function triggerSearch(immediate = false) {
  if (searchDebounceTimer) {
    clearTimeout(searchDebounceTimer);
    searchDebounceTimer = null;
  }

  const query = state.query;
  const calc = evaluateQuickCalc(query);
  activeCalcResult = calc;
  renderWidgetCalcCard(calc);

  if (!query.trim() || calc?.explicit) {
    state.latestSearchRequestId = ++state.requestIdCounter;
    state.isSearching = false;
    setSpinner(false);
    state.hits = [];
    state.totalMatches = 0;
    state.elapsedMs = 0;
    state.selectedIndex = -1;
    state.selectedId = 0;
    resultsView.setItems([]);
    updateSearchChrome();
    updateResultStatsUi();
    return;
  }

  updateSearchChrome();

  const run = () => {
    const reqId = ++state.requestIdCounter;
    state.latestSearchRequestId = reqId;
    state.isSearching = true;
    setSpinner(true);
    bridge.search({
      requestId: reqId,
      query,
      chipQuery: '',
      sortBy: 'relevance',
      sortAsc: false,
    });
  };

  if (immediate) {
    run();
  } else {
    const delayMs = query.trim().length <= 1 ? 60 : 35;
    searchDebounceTimer = setTimeout(run, delayMs);
  }
}

function selectIndex(idx, { scrollIntoView = true, smooth = false } = {}) {
  if (state.hits.length === 0) {
    state.selectedIndex = -1;
    state.selectedId = 0;
    resultsView.setSelectedIndex(-1);
    return;
  }
  const clamped = Math.max(0, Math.min(state.hits.length - 1, idx));
  state.selectedIndex = clamped;
  const hit = state.hits[clamped];
  state.selectedId = hit ? hit.id : 0;
  resultsView.setSelectedIndex(clamped, { scrollIntoView, smooth });
}

function getSelectedHit() {
  if (state.selectedIndex >= 0 && state.selectedIndex < state.hits.length) {
    return state.hits[state.selectedIndex];
  }
  return null;
}

// --- Actions ---
async function refreshFrecent({ render = true } = {}) {
  if (!bridge.hasNativeBridge()) return;
  if (frecentRefreshPending) {
    frecentRefreshQueued = true;
    return;
  }
  frecentRefreshPending = true;
  try {
    do {
      frecentRefreshQueued = false;
      const res = await bridge.getFrecent(8);
      frecentItems = Array.isArray(res?.items) ? res.items : [];
      if (render) {
        renderIdlePanel();
      }
    } while (frecentRefreshQueued);
  } catch {
    // Non-fatal
  } finally {
    frecentRefreshPending = false;
  }
}

async function refreshDrives({ render = true } = {}) {
  if (!bridge.hasNativeBridge()) return;
  try {
    const res = await bridge.getDrives();
    if (Array.isArray(res?.drives)) {
      const changed = JSON.stringify(state.detectedDrives) !== JSON.stringify(res.drives);
      state.detectedDrives = res.drives;
      if (render && changed) {
        renderIdlePanel();
      }
    }
  } catch {
    // Non-fatal
  }
}

async function executeAction(action, hit) {
  if (!hit) return;
  try {
    const res = await bridge.action({
      action,
      id: hit.id || 0,
      fullPath: hit.fullPath || '',
      isDir: !!hit.isDir,
    });

    if (action === 'copyPath') {
      showToast('Copied path to clipboard', 'success');
      return;
    }
    if (action === 'copyFile') {
      showToast('Copied file to clipboard', 'success');
      return;
    }
    if (action === 'delete') {
      const deletedId = res?.deletedId ?? hit.id;
      const nextIdx = resultsView.removeItemById(deletedId);
      state.totalMatches = Math.max(0, state.totalMatches - 1);
      selectIndex(nextIdx, { scrollIntoView: false });
      updateResultStatsUi();
      showToast(`Moved "${hit.name}" to Recycle Bin`, 'info');
      refreshFrecent();
      return;
    }

    if (action === 'open' || action === 'reveal' || action === 'revealParent' || action === 'terminal') {
      const trimmed = state.query.trim();
      if (trimmed) {
        bridge.addRecentSearch(trimmed);
      }
    }
  } catch (err) {
    showToast(`Action failed: ${err?.message || action}`, 'error', 3500);
  }
}

function requestDeleteHit(hit) {
  if (!hit) return;
  openConfirmDialog({
    title: 'Delete to Recycle Bin',
    message: `Move "${hit.name}" to the Windows Recycle Bin?`,
    detail: hit.fullPath,
    confirmLabel: 'Move to Recycle Bin',
    danger: true,
    onConfirm: () => executeAction('delete', hit),
  });
}

async function handleTogglePin(path, label) {
  if (!path) return;
  try {
    const res = await bridge.togglePin(path, label || path.split(/[\\/]/).filter(Boolean).pop() || path);
    if (Array.isArray(res?.pinnedFolders)) {
      state.settings.pinnedFolders = res.pinnedFolders;
    }
    renderIdlePanel();
    showToast('Updated pinned folders', 'info');
  } catch (err) {
    showToast(`Failed to update pin: ${err.message}`, 'error');
  }
}

async function toggleHiddenFiles() {
  state.settings.showHiddenFiles = !state.settings.showHiddenFiles;
  showToast(state.settings.showHiddenFiles ? 'Showing hidden files' : 'Hiding hidden files', 'info', 1800);
  try {
    const res = await bridge.saveSettings(state.settings);
    if (res?.settings) state.settings = mergeSettings(res.settings);
  } catch {
    // Ignore transient failure
  }
  if (state.query.trim()) {
    triggerSearch(true);
  }
}

function openInMainWindow() {
  bridge.widgetControl({ op: 'openInMain', query: state.query }).catch(() => {});
}

// --- Event Bindings ---
function bindDomEvents() {
  els.resizeHandles?.addEventListener('mousedown', (e) => {
    if (e.button !== 0 || state.settings.widget?.locked) return;
    const handle = e.target.closest('[data-resize]');
    if (!handle) return;
    e.preventDefault();
    bridge.widgetControl({ op: 'startResize', edge: handle.dataset.resize }).catch(() => {});
  });

  els.dragHandle.addEventListener('mousedown', (e) => {
    if (e.button !== 0 || state.settings.widget?.locked) return;
    e.preventDefault();
    bridge.widgetControl({ op: 'startDrag' }).catch(() => {});
  });

  // Allow dragging the widget from any non-interactive background area
  document.getElementById('widget-shell')?.addEventListener('mousedown', (e) => {
    if (e.button !== 0 || e.defaultPrevented || state.settings.widget?.locked) return;
    if (
      e.target.closest(
        'button, input, textarea, select, a, [role="button"], .rz-handle, .widget-search-box, .widget-sec-header, .widget-pin-item, .widget-frecent-row, .widget-recent-pill, .widget-drive-card, .result-row, .quick-utility-card, .context-menu, .modal-backdrop'
      )
    ) {
      return;
    }
    e.preventDefault();
    bridge.widgetControl({ op: 'startDrag' }).catch(() => {});
  });

  els.btnLock.addEventListener('click', () => {
    bridge.widgetControl({ op: 'toggleLock' }).catch(() => {});
  });

  els.btnExpand.addEventListener('click', openInMainWindow);

  els.btnSettings.addEventListener('click', () => {
    bridge.widgetControl({ op: 'openSettings', tab: 'widget' }).catch(() => {});
  });

  els.btnHide.addEventListener('click', () => {
    bridge.widgetControl({ op: 'hide' }).catch(() => {});
  });

  els.searchInput.addEventListener('input', () => {
    state.query = els.searchInput.value;
    triggerSearch(false);
  });

  els.btnClear.addEventListener('click', () => {
    setQueryAndSearch('');
  });

  els.resultsEmpty.addEventListener('click', (e) => {
    const act = e.target.closest('[data-empty-act]');
    if (act && act.dataset.emptyAct === 'toggleHidden') {
      toggleHiddenFiles();
    }
  });

  document.addEventListener('keydown', (e) => {
    if (!els.confirmModalEl.classList.contains('hidden')) {
      if (e.key === 'Escape') {
        e.preventDefault();
        closeConfirmDialog();
      } else if (e.key === 'Enter') {
        e.preventDefault();
        els.confirmOkBtn.click();
      }
      return;
    }

    if (contextMenu.isOpen() && contextMenu.handleKeyDown(e)) {
      return;
    }

    const activeEl = document.activeElement;
    const inSearchInput = activeEl === els.searchInput;
    const inEditable = inSearchInput || ['INPUT', 'TEXTAREA', 'SELECT'].includes(activeEl?.tagName);

    if (e.ctrlKey && !e.shiftKey && !e.altKey && e.key === 'Enter') {
      e.preventDefault();
      openInMainWindow();
      return;
    }

    if (e.key === 'ArrowDown' && state.hits.length > 0 && state.query.trim()) {
      e.preventDefault();
      selectIndex(state.selectedIndex + 1);
      return;
    }

    if (e.key === 'ArrowUp' && state.hits.length > 0 && state.query.trim()) {
      e.preventDefault();
      selectIndex(state.selectedIndex <= 0 ? 0 : state.selectedIndex - 1);
      return;
    }

    if (e.key === 'PageDown' && state.hits.length > 0 && state.query.trim()) {
      e.preventDefault();
      selectIndex(state.selectedIndex + resultsView.getPageSize());
      return;
    }

    if (e.key === 'PageUp' && state.hits.length > 0 && state.query.trim()) {
      e.preventDefault();
      selectIndex(state.selectedIndex - resultsView.getPageSize());
      return;
    }

    if (e.key === 'Home' && state.hits.length > 0 && state.query.trim() && (e.ctrlKey || !inSearchInput)) {
      e.preventDefault();
      selectIndex(0);
      return;
    }

    if (e.key === 'End' && state.hits.length > 0 && state.query.trim() && (e.ctrlKey || !inSearchInput)) {
      e.preventDefault();
      selectIndex(state.hits.length - 1);
      return;
    }

    if (e.key === 'Enter' && state.query.trim()) {
      if (activeCalcResult?.explicit && !e.ctrlKey && !e.altKey && !e.shiftKey) {
        e.preventDefault();
        copyCalcResult(activeCalcResult.rawValue);
        return;
      }
      const hit = getSelectedHit();
      if (hit) {
        e.preventDefault();
        const defAct = state.settings.defaultEnterAction || 'reveal';
        const altAct = defAct === 'reveal' ? 'open' : 'reveal';
        executeAction(e.shiftKey ? altAct : defAct, hit);
      }
      return;
    }

    if (e.ctrlKey && !e.shiftKey && !e.altKey && (e.key === 'h' || e.key === 'H')) {
      e.preventDefault();
      toggleHiddenFiles();
      return;
    }

    if (e.ctrlKey && !e.altKey && (e.key === 'c' || e.key === 'C') && state.query.trim()) {
      const hit = getSelectedHit();
      if (!hit) return;
      if (e.shiftKey) {
        e.preventDefault();
        executeAction('copyFile', hit);
        return;
      }
      if (inSearchInput && els.searchInput.selectionStart !== els.searchInput.selectionEnd) {
        return;
      }
      e.preventDefault();
      executeAction('copyPath', hit);
      return;
    }

    if (e.ctrlKey && !e.shiftKey && !e.altKey && (e.key === 'f' || e.key === 'F' || e.key === 'l' || e.key === 'L')) {
      e.preventDefault();
      els.searchInput.focus();
      els.searchInput.select();
      return;
    }

    if (e.key === 'Delete' && !inEditable && state.query.trim()) {
      const hit = getSelectedHit();
      if (hit) {
        e.preventDefault();
        requestDeleteHit(hit);
      }
      return;
    }

    if (e.key === 'Escape') {
      if (state.query.length > 0) {
        e.preventDefault();
        setQueryAndSearch('');
      }
      return;
    }

    if (!inEditable && !e.ctrlKey && !e.altKey && !e.metaKey && e.key.length === 1) {
      els.searchInput.focus();
    }
  });
}

// --- Native Push Events ---
function bindBridgeEvents() {
  bridge.on('indexStatus', (data) => {
    const prev = state.indexStatus || {};
    const prevCount = Number(prev.totalItems ?? prev.indexedCount ?? 0);
    const prevPhase = String(prev.phase || prev.stateText || prev.state || '').toLowerCase();
    const wasReady = (typeof prev.ready === 'boolean') ? prev.ready : (prevPhase === 'ready');

    state.indexStatus = { ...state.indexStatus, ...data };
    updateIndexStatusUi();

    const next = state.indexStatus;
    const nextCount = Number(next.totalItems ?? next.indexedCount ?? 0);
    const nextPhase = String(next.phase || next.stateText || next.state || '').toLowerCase();
    const isReady = (typeof next.ready === 'boolean') ? next.ready : (nextPhase === 'ready');

    if (state.query.trim() && ((!wasReady && isReady) || (prevCount === 0 && nextCount > 0 && state.hits.length === 0 && !state.isSearching))) {
      triggerSearch(true);
    }
    if (!wasReady && isReady) {
      Promise.all([
        refreshFrecent({ render: false }),
        refreshDrives({ render: false }),
      ]).then(() => {
        renderIdlePanel();
      });
    }
  });

  bridge.on('searchResults', (data) => {
    if (!data || data.requestId !== state.latestSearchRequestId) return;
    state.isSearching = false;
    setSpinner(false);
    state.hits = Array.isArray(data.hits) ? data.hits : [];
    state.totalMatches = data.totalMatches ?? state.hits.length;
    state.elapsedMs = data.elapsedMs ?? 0;

    resultsView.setItems(state.hits, { resetScroll: true });
    if (state.hits.length > 0) {
      selectIndex(0, { scrollIntoView: false });
    } else {
      selectIndex(-1, { scrollIntoView: false });
    }
    updateResultStatsUi();
  });

  bridge.on('systemThemeChanged', (data) => {
    if (data?.theme) {
      state.systemTheme = data.theme;
      if (state.settings.theme === 'system') {
        applyThemeAndAppearance(state.settings);
      }
    }
  });

  bridge.on('settingsChanged', (data) => {
    if (!data?.settings) return;
    const prev = state.settings;
    const searchChanged =
      prev.fuzzyEnabled !== data.settings.fuzzyEnabled ||
      prev.frecencyEnabled !== data.settings.frecencyEnabled ||
      prev.matchFullPathByDefault !== data.settings.matchFullPathByDefault ||
      prev.foldersFirst !== data.settings.foldersFirst ||
      prev.showHiddenFiles !== data.settings.showHiddenFiles ||
      prev.showSystemFiles !== data.settings.showSystemFiles ||
      prev.maxResults !== data.settings.maxResults;

    const prevW = prev.widget || {};
    const nextW = data.settings.widget || {};
    const idleChanged =
      prev.showIcons !== data.settings.showIcons ||
      JSON.stringify(prev.pinnedFolders || []) !== JSON.stringify(data.settings.pinnedFolders || []) ||
      JSON.stringify(prev.recentSearches || []) !== JSON.stringify(data.settings.recentSearches || []) ||
      JSON.stringify(prevW.sectionOrder || []) !== JSON.stringify(nextW.sectionOrder || []) ||
      JSON.stringify(prevW.sectionVisible || {}) !== JSON.stringify(nextW.sectionVisible || {}) ||
      JSON.stringify(prevW.sectionCollapsed || {}) !== JSON.stringify(nextW.sectionCollapsed || {});

    const resultsVisualChanged =
      state.hits.length > 0 ||
      prev.rowDensity !== data.settings.rowDensity ||
      prev.showIcons !== data.settings.showIcons ||
      JSON.stringify(prev.hoverActions || {}) !== JSON.stringify(data.settings.hoverActions || {});

    state.settings = mergeSettings(data.settings);
    applyThemeAndAppearance(state.settings);
    updateHeaderUi();
    if (resultsVisualChanged) {
      resultsView.refresh();
    }
    if (idleChanged) {
      renderIdlePanel();
    }
    if (searchChanged && state.query.trim()) {
      triggerSearch(true);
    }
  });

  bridge.on('frecencyChanged', () => {
    refreshFrecent();
  });

  bridge.on('drivesChanged', (data) => {
    if (Array.isArray(data?.drives)) {
      state.detectedDrives = data.drives;
      renderIdlePanel();
    }
  });
}

// --- Boot ---
async function bootstrap() {
  bindDomEvents();
  bindBridgeEvents();
  applyThemeAndAppearance(state.settings);
  updateHeaderUi();
  updateSearchChrome();

  if (!bridge.hasNativeBridge()) {
    renderIdlePanel();
    updateIndexStatusUi();
    return;
  }

  try {
    const initData = await bridge.init();
    if (initData.settings) state.settings = mergeSettings(initData.settings);
    if (initData.systemTheme) state.systemTheme = initData.systemTheme;
    if (Array.isArray(initData.detectedDrives)) state.detectedDrives = initData.detectedDrives;
    if (initData.status) state.indexStatus = { ...state.indexStatus, ...initData.status };

    state.windowMode = 'widget';
    applyThemeAndAppearance(state.settings);
    updateHeaderUi();
    updateIndexStatusUi();
    resultsView.refresh();
    renderIdlePanel();
    refreshFrecent();

    if (drivesRefreshTimer) clearInterval(drivesRefreshTimer);
    drivesRefreshTimer = setInterval(() => {
      if (document.visibilityState === 'visible' && state.settings.widget?.sectionVisible?.drives !== false) {
        refreshDrives();
      }
    }, 60000);
  } catch (err) {
    console.error('[widget] Init failed:', err);
    showToast(`Widget init failed: ${err.message}`, 'error', 4000);
  }
}

document.addEventListener('DOMContentLoaded', bootstrap);
