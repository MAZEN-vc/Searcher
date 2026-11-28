// Main WebView2 application controller

import { bridge } from './bridge.js';
import {
  state,
  mergeSettings,
  syncLayoutFromSettings,
  escapeHtml,
  formatBytes,
  getActiveChip,
  getChipIconSvg,
  getIconUrl,
  applyThemeAndAppearance,
  showToast,
} from './state.js';
import { evaluateQuickCalc, extractDirectPathCandidate } from './calculator.js';
import { ResultsView } from './results_view.js';
import { PreviewPane } from './preview_pane.js';
import { ContextMenu } from './context_menu.js';
import { SettingsModal } from './settings_modal.js';

const els = {
  titlebar: document.getElementById('titlebar'),
  titlebarStatusPill: document.getElementById('titlebar-status-pill'),
  btnToggleSidebar: document.getElementById('btn-toggle-sidebar'),
  btnTogglePreviewTitlebar: document.getElementById('btn-toggle-preview-titlebar'),
  btnModeCompact: document.getElementById('btn-mode-compact'),
  btnOpenSettingsTitlebar: document.getElementById('btn-open-settings-titlebar'),
  btnWinMin: document.getElementById('btn-win-min'),
  btnWinMax: document.getElementById('btn-win-max'),
  btnWinHide: document.getElementById('btn-win-hide'),

  compactDragHandle: document.getElementById('compact-drag-handle'),
  searchInput: document.getElementById('search-input'),
  searchSpinner: document.getElementById('search-spinner'),
  searchIconSvg: document.getElementById('search-icon-svg'),
  btnClearQuery: document.getElementById('btn-clear-query'),
  btnToggleChipsCompact: document.getElementById('btn-toggle-chips-compact'),
  btnToggleHidden: document.getElementById('btn-toggle-hidden'),
  btnToggleModeInline: document.getElementById('btn-toggle-mode-inline'),
  btnOpenSettingsInline: document.getElementById('btn-open-settings-inline'),

  noticeBanner: document.getElementById('notice-banner'),
  noticeBannerText: document.getElementById('notice-banner-text'),
  noticeBannerDismiss: document.getElementById('notice-banner-dismiss'),
  updateBanner: document.getElementById('update-banner'),

  filterChipsBar: document.getElementById('filter-chips-bar'),
  compactIdlePanel: document.getElementById('compact-idle-panel'),
  quickUtilityCard: document.getElementById('quick-utility-card'),

  sidebar: document.getElementById('sidebar'),
  sidebarPinsSection: document.getElementById('sidebar-pins-section'),
  sidebarPinsList: document.getElementById('sidebar-pins-list'),
  sidebarDrivesList: document.getElementById('sidebar-drives-list'),
  sidebarRecentSection: document.getElementById('sidebar-recent-section'),
  sidebarRecentList: document.getElementById('sidebar-recent-list'),

  resultsColumnsHeader: document.getElementById('results-columns-header'),
  resultsScroll: document.getElementById('results-scroll'),
  resultsSpacer: document.getElementById('results-spacer'),
  resultsViewport: document.getElementById('results-viewport'),
  resultsEmpty: document.getElementById('results-empty'),

  previewPane: document.getElementById('preview-pane'),
  previewContent: document.getElementById('preview-content'),

  footerBar: document.getElementById('footer-bar'),
  indexStatusDot: document.getElementById('index-status-dot'),
  indexStatusText: document.getElementById('index-status-text'),
  resultsStatsSep: document.getElementById('results-stats-sep'),
  resultsStats: document.getElementById('results-stats'),
  hydrationHint: document.getElementById('hydration-hint'),
  elevationBadge: document.getElementById('elevation-badge'),
  hintEnterAction: document.getElementById('hint-enter-action'),
  hintAltAction: document.getElementById('hint-alt-action'),
  hintModeAction: document.getElementById('hint-mode-action'),

  contextMenuEl: document.getElementById('context-menu'),
  confirmModalEl: document.getElementById('confirm-modal'),
  confirmTitle: document.getElementById('confirm-title'),
  confirmMessage: document.getElementById('confirm-message'),
  confirmDetail: document.getElementById('confirm-detail'),
  confirmOkBtn: document.getElementById('confirm-ok-btn'),
  confirmCancelBtn: document.getElementById('confirm-cancel-btn'),
  confirmCloseX: document.getElementById('confirm-close-x'),

  settingsModalEl: document.getElementById('settings-modal'),
  settingsPanelEl: document.getElementById('settings-panel'),
  settingsTabsEl: document.getElementById('settings-tabs'),
  settingsWarningEl: document.getElementById('settings-hotkey-warning'),
  settingsSaveBtn: document.getElementById('settings-save-btn'),
  settingsCancelBtn: document.getElementById('settings-cancel-btn'),
  settingsCloseX: document.getElementById('settings-close-x'),
};

let searchDebounceTimer = null;
let pendingConfirmAction = null;
let compactIdleDismissed = false;
let columnSaveDebounceTimer = null;
let statPathDebounceTimer = null;
let statPathToken = 0;
let activeCalcResult = null;
let activeDirectPath = null;
let lastPreviewMaxBytes = state.settings.previewMaxBytes;
let initCompleted = false;
let pendingOpenSettingsTab = null;
let pendingOpenSettingsHideOnClose = false;
let pendingInitialSearchQuery = null;
let updateBannerDismissed = false;
let updateInstalling = false;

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

// --- Components ---
const previewPane = new PreviewPane({
  paneEl: els.previewPane,
  contentEl: els.previewContent,
  onAction: (act, hit) => executeAction(act, hit),
  onTogglePin: (path, label) => handleTogglePin(path, label),
});

const contextMenu = new ContextMenu({
  el: els.contextMenuEl,
  onAction: (act, hit) => executeAction(act, hit),
  onTogglePin: (path, label) => handleTogglePin(path, label),
  onRequestDelete: (hit) => requestDeleteHit(hit),
});

const resultsView = new ResultsView({
  headerEl: els.resultsColumnsHeader,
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
  onSortChange: (sortBy, sortAsc) => {
    state.sortBy = sortBy;
    state.sortAsc = sortAsc;
    resultsView.renderColumnHeader();
    triggerSearch(true);
  },
  onNeedMetadata: async (ids) => {
    try {
      const res = await bridge.requestMetadata(ids);
      if (Array.isArray(res?.items) && res.items.length > 0) {
        resultsView.updateMetadata(res.items);
      }
    } catch {
      // Non-fatal metadata hydration failure
    }
  },
  onColumnWidthsChange: (widths) => {
    state.settings.columnWidths = {
      path: widths.path,
      size: widths.size,
      modified: widths.modified,
      type: widths.type,
    };
    scheduleSaveLayoutSettings();
  },
});

const settingsModal = new SettingsModal({
  modalEl: els.settingsModalEl,
  panelEl: els.settingsPanelEl,
  tabsEl: els.settingsTabsEl,
  warningEl: els.settingsWarningEl,
  saveBtn: els.settingsSaveBtn,
  cancelBtn: els.settingsCancelBtn,
  closeXBtn: els.settingsCloseX,
  onBeforeOpen: () => {
    contextMenu.close();
    document.body.classList.add('settings-open');
    bridge.resizeCompact(650);
  },
  onClosed: ({ hideWindow } = {}) => {
    document.body.classList.remove('settings-open');
    applyThemeAndAppearance(state.settings);
    if (hideWindow) {
      bridge.windowControl('hide');
      return;
    }
    syncPaneVisibility();
    updateCompactHeight();
    els.searchInput.focus();
  },
  onSaved: () => {
    syncAfterSettingsChange();
  },
  onOpenConfirm: openConfirmDialog,
  onStartUpdate: (info) => startUpdateInstall(info),
});

// --- UI Sync Helpers ---
function scheduleSaveLayoutSettings() {
  if (columnSaveDebounceTimer) {
    clearTimeout(columnSaveDebounceTimer);
  }
  columnSaveDebounceTimer = setTimeout(() => {
    columnSaveDebounceTimer = null;
    saveLayoutSettingsNow();
  }, 300);
}

async function saveLayoutSettingsNow() {
  if (columnSaveDebounceTimer) {
    clearTimeout(columnSaveDebounceTimer);
    columnSaveDebounceTimer = null;
  }
  if (!bridge.hasNativeBridge()) return;
  try {
    const res = await bridge.saveSettings(state.settings);
    if (res?.settings && !settingsModal.isOpen()) {
      state.settings = mergeSettings(res.settings);
      syncLayoutFromSettings(state.settings);
    }
  } catch {
    // Keep local layout state on transient failure
  }
}

function syncAfterSettingsChange() {
  if (state.settings.previewMaxBytes !== lastPreviewMaxBytes) {
    lastPreviewMaxBytes = state.settings.previewMaxBytes;
    previewPane.clearCache();
  }
  syncLayoutFromSettings(state.settings);
  applyThemeAndAppearance(state.settings);
  renderFilterChips();
  renderSidebar();
  renderCompactIdlePanel();
  resultsView.refresh();
  previewPane.refreshCurrent();
  syncPaneVisibility();
  updateShortcutHintsUi();
  updateToolbarButtonsUi();
  updateHydrationHintUi();
  if (state.query.trim() || state.activeChipId !== 'all') {
    triggerSearch(true);
  } else {
    updateCompactHeight();
  }
}

function syncPaneVisibility() {
  const isExpanded = state.windowMode === 'expanded';
  const showSidebar = isExpanded && state.settings.showPinnedAndRecent && !state.sidebarCollapsed;
  const showPreview = isExpanded && state.settings.showPreviewPane && !state.previewCollapsed;

  els.sidebar.classList.toggle('collapsed', !showSidebar);
  els.previewPane.classList.toggle('collapsed', !showPreview);

  els.btnToggleSidebar.classList.toggle('active', showSidebar);
  els.btnTogglePreviewTitlebar.classList.toggle('active', showPreview);

  // Filter chips visibility:
  // - Expanded mode: shown whenever settings.showFilterChips is true
  // - Compact mode: only shown when user toggles quick filters (#btn-toggle-chips-compact) or activates a chip
  const compactHasDropdown = hasCompactDropdown();
  const showChips = state.settings.showFilterChips &&
    (isExpanded || state.compactDropdownOpen || state.activeChipId !== 'all');
  els.filterChipsBar.classList.toggle('hidden', !showChips);

  // Compact idle panel: only in compact mode when query & chip are idle and pins/recent exist
  const hasIdleItems = hasPinsOrRecent();
  const showIdlePanel = !isExpanded && compactHasDropdown && !state.query.trim() && state.activeChipId === 'all' && hasIdleItems;
  els.compactIdlePanel.classList.toggle('hidden', !showIdlePanel);

  // Footer in compact mode only shows when dropdown is open
  els.footerBar.classList.toggle('hidden', !isExpanded && !compactHasDropdown);
  document.body.classList.toggle('compact-dropdown-open', !isExpanded && compactHasDropdown);
  document.body.classList.toggle('compact-idle-open', showIdlePanel);
  document.body.classList.toggle('calc-explicit-active', !!activeCalcResult?.explicit);
}

function hasPinsOrRecent() {
  if (!state.settings.showPinnedAndRecent) return false;
  const pins = state.settings.pinnedFolders || [];
  const recent = state.settings.recentSearches || [];
  return pins.length > 0 || recent.length > 0;
}

function hasCompactDropdown() {
  if (state.windowMode !== 'compact') return false;
  if (state.query.trim().length > 0) return true;
  if (state.activeChipId !== 'all') return true;
  if (state.compactDropdownOpen) return true;
  if (!compactIdleDismissed && state.settings.showPinnedAndRecent && (state.settings.pinnedFolders || []).length > 0) {
    return true;
  }
  return false;
}

function updateCompactHeight() {
  if (state.windowMode !== 'compact') return;
  if (settingsModal.isOpen()) {
    bridge.resizeCompact(650);
    return;
  }

  syncPaneVisibility();

  const baseBarH = 56;
  const noticeH = els.noticeBanner.classList.contains('hidden') ? 0 : (els.noticeBanner.offsetHeight || 34);
  const updateH = (!els.updateBanner || els.updateBanner.classList.contains('hidden')) ? 0 : (els.updateBanner.offsetHeight || 52);
  if (!hasCompactDropdown()) {
    const idleHeight = baseBarH + noticeH + updateH;
    state.lastCompactHeight = idleHeight;
    bridge.resizeCompact(idleHeight);
    return;
  }

  const chipsH = els.filterChipsBar.classList.contains('hidden') ? 0 : (els.filterChipsBar.offsetHeight || 36);
  const utilH = els.quickUtilityCard.classList.contains('hidden') ? 0 : (els.quickUtilityCard.offsetHeight || 58);
  const footerH = els.footerBar.classList.contains('hidden') ? 0 : (els.footerBar.offsetHeight || 28);

  let bodyH = 0;
  if (!els.compactIdlePanel.classList.contains('hidden')) {
    bodyH = Math.min(260, els.compactIdlePanel.scrollHeight || 110);
  } else if (activeCalcResult?.explicit) {
    bodyH = 0;
  } else if (state.hits.length > 0) {
    const rowH = resultsView.virtualList.rowHeight || 46;
    const maxVisibleRows = Math.min(state.hits.length, 6);
    bodyH = maxVisibleRows * rowH + 6;
  } else {
    bodyH = 88;
  }

  const totalH = Math.max(baseBarH, Math.min(480, baseBarH + noticeH + updateH + chipsH + utilH + bodyH + footerH));
  state.lastCompactHeight = totalH;
  bridge.resizeCompact(totalH);
}

function updateToolbarButtonsUi() {
  els.btnToggleHidden.classList.toggle('active', !!state.settings.showHiddenFiles);
  els.btnToggleChipsCompact.classList.toggle('active', !!state.compactDropdownOpen);
  els.btnClearQuery.classList.toggle('hidden', state.query.length === 0);
}

function updateShortcutHintsUi() {
  const enterAct = state.settings.defaultEnterAction === 'open' ? 'Open' : 'Reveal';
  const altAct = state.settings.defaultEnterAction === 'open' ? 'Reveal' : 'Open';
  if (els.hintEnterAction) els.hintEnterAction.textContent = enterAct;
  if (els.hintAltAction) els.hintAltAction.textContent = altAct;
  if (els.hintModeAction) els.hintModeAction.textContent = 'Compact';
}

function updateIndexStatusUi() {
  const st = state.indexStatus || {};
  const count = Number(st.totalItems ?? st.indexedCount ?? st.totalEntries ?? st.count ?? 0);
  const phase = String(st.phase || st.stateText || st.state || (st.ready ? 'ready' : 'indexing')).toLowerCase();
  const isBusy = typeof st.indexing === 'boolean'
    ? st.indexing
    : (phase.includes('scan') || phase.includes('index') || phase.includes('enum') || phase.includes('load') || phase.includes('init'));

  els.indexStatusDot.classList.toggle('busy', isBusy);
  els.indexStatusDot.classList.toggle('ready', !isBusy);

  let text = '';
  if (st.message && isBusy) {
    text = st.message;
  } else if (isBusy) {
    const vol = st.activeVolume || st.activeLabel || st.currentDrive || '';
    text = count > 0
      ? `Indexing${vol ? ` ${vol}` : ''} (${count.toLocaleString()} items)...`
      : `Indexing${vol ? ` ${vol}` : ''}...`;
  } else if (phase === 'error' && st.message) {
    text = st.message;
  } else {
    text = `${count.toLocaleString()} items indexed`;
  }
  els.indexStatusText.textContent = text;

  if (isBusy) {
    els.titlebarStatusPill.textContent = 'Indexing...';
    els.titlebarStatusPill.classList.remove('hidden');
  } else {
    els.titlebarStatusPill.classList.add('hidden');
  }

  els.elevationBadge.classList.toggle('hidden', !state.isElevated);
  if (st.needsElevationForNtfs && !state.isElevated) {
    els.indexStatusText.title = 'Running in folder-crawler mode. Install No-UAC Elevated Task in Settings for instant NTFS USN indexing.';
  } else {
    els.indexStatusText.title = '';
  }
  updateHydrationHintUi();
}

function updateHydrationHintUi() {
  if (!els.hydrationHint) return;
  const st = state.indexStatus || {};
  const combined = `${state.query || ''} ${getActiveChip()?.query || ''}`;
  const usesMetaFilter = /\b(size|dm|datemodified):/i.test(combined);
  if (st.metadataHydrating && usesMetaFilter) {
    const hydrated = Number(st.hydratedItems || 0);
    const total = Number(st.totalFileItems || 0);
    let msg = 'Hydrating sizes & dates…';
    if (total > 0) {
      const pct = Math.min(100, Math.round((hydrated / total) * 100));
      msg = `Hydrating metadata (${pct}%)…`;
    }
    els.hydrationHint.textContent = msg;
    els.hydrationHint.title = 'Background metadata hydration is indexing file sizes and modified dates; results may update as hydration completes.';
    els.hydrationHint.classList.remove('hidden');
  } else {
    els.hydrationHint.textContent = '';
    els.hydrationHint.classList.add('hidden');
  }
}

function updateResultStatsUi() {
  const hasSearch = state.query.trim().length > 0 || state.activeChipId !== 'all';
  if (!hasSearch) {
    els.resultsStatsSep.classList.add('hidden');
    els.resultsStats.textContent = '';
    return;
  }

  els.resultsStatsSep.classList.remove('hidden');
  if (activeCalcResult?.explicit) {
    els.resultsStats.textContent = 'Calculator';
    return;
  }

  const shown = state.hits.length;
  const total = state.totalMatches || shown;
  const ms = typeof state.elapsedMs === 'number' ? state.elapsedMs.toFixed(1) : '0.0';
  els.resultsStats.textContent = total > shown
    ? `${shown.toLocaleString()} of ${total.toLocaleString()} matches (${ms} ms)`
    : `${total.toLocaleString()} ${total === 1 ? 'match' : 'matches'} (${ms} ms)`;
}

// --- Render Filter Chips, Sidebar, Compact Idle Panel ---
function renderFilterChips() {
  const chips = (state.settings.filterChips || []).filter((c) => c.enabled !== false);
  if (!chips.some((c) => c.id === state.activeChipId)) {
    state.activeChipId = chips[0]?.id || 'all';
  }

  els.filterChipsBar.innerHTML = chips
    .map((chip) => {
      const active = chip.id === state.activeChipId;
      const iconHtml = getChipIconSvg(chip.icon);
      return `
        <button class="filter-chip ${active ? 'active' : ''}" data-chip-id="${escapeHtml(chip.id)}" type="button" title="${escapeHtml(chip.query || 'Show all file types')}">
          ${iconHtml ? `<span class="chip-icon">${iconHtml}</span>` : ''}
          <span class="chip-label">${escapeHtml(chip.label)}</span>
        </button>
      `;
    })
    .join('');

  els.filterChipsBar.querySelectorAll('.filter-chip').forEach((btn) => {
    btn.addEventListener('click', () => {
      const id = btn.dataset.chipId;
      state.activeChipId = state.activeChipId === id && id !== 'all' ? 'all' : id;
      renderFilterChips();
      triggerSearch(true);
      els.searchInput.focus();
    });
  });
}

function renderSidebar() {
  const pins = state.settings.pinnedFolders || [];
  const recent = state.settings.recentSearches || [];
  const drives = state.detectedDrives || [];

  els.sidebarPinsSection.classList.toggle('hidden', pins.length === 0);
  els.sidebarPinsList.innerHTML = pins
    .map((pin) => `
      <div class="sidebar-item" data-pin-path="${escapeHtml(pin.path)}">
        <button class="sidebar-item-btn" type="button" title="${escapeHtml(pin.path)}">
          <span class="sb-icon">📌</span>
          <span class="sb-label">${escapeHtml(pin.label || pin.path)}</span>
        </button>
        <button class="sidebar-item-unpin" data-unpin-path="${escapeHtml(pin.path)}" type="button" title="Unpin">×</button>
      </div>
    `)
    .join('');

  els.sidebarDrivesList.innerHTML = drives
    .map((dr) => {
      const letter = typeof dr === 'string' ? dr : (dr.letter || dr.path || dr.root || '');
      const label = typeof dr === 'string'
        ? dr
        : (dr.label ? `${letter} (${dr.label})` : letter);
      const cleanLetter = letter.replace(/[:\\\/]+$/, '');
      return `
        <button class="sidebar-item-btn drive-btn" data-drive-filter="drive:${escapeHtml(cleanLetter)}" type="button" title="Search ${escapeHtml(letter)}">
          <span class="sb-icon">💾</span>
          <span class="sb-label">${escapeHtml(label)}</span>
        </button>
      `;
    })
    .join('');

  els.sidebarRecentSection.classList.toggle('hidden', recent.length === 0);
  els.sidebarRecentList.innerHTML = recent
    .map((q) => `
      <button class="sidebar-item-btn recent-btn" data-recent-query="${escapeHtml(q)}" type="button" title="${escapeHtml(q)}">
        <span class="sb-icon">🕒</span>
        <span class="sb-label">${escapeHtml(q)}</span>
      </button>
    `)
    .join('');

  els.sidebarPinsList.querySelectorAll('.sidebar-item-btn').forEach((btn) => {
    btn.addEventListener('click', () => {
      const path = btn.closest('.sidebar-item').dataset.pinPath;
      setQueryAndSearch(`path:"${path}" `);
    });
  });
  els.sidebarPinsList.querySelectorAll('[data-unpin-path]').forEach((btn) => {
    btn.addEventListener('click', (e) => {
      e.stopPropagation();
      handleTogglePin(btn.dataset.unpinPath, '');
    });
  });
  els.sidebarDrivesList.querySelectorAll('[data-drive-filter]').forEach((btn) => {
    btn.addEventListener('click', () => {
      setQueryAndSearch(`${btn.dataset.driveFilter} `);
    });
  });
  els.sidebarRecentList.querySelectorAll('[data-recent-query]').forEach((btn) => {
    btn.addEventListener('click', () => {
      setQueryAndSearch(btn.dataset.recentQuery);
    });
  });
}

function renderCompactIdlePanel() {
  const pins = state.settings.pinnedFolders || [];
  const recent = state.settings.recentSearches || [];
  if (!pins.length && !recent.length) {
    els.compactIdlePanel.innerHTML = '';
    return;
  }

  let html = '';
  if (pins.length > 0) {
    html += `
      <div class="idle-group">
        <div class="idle-group-title">Pinned Folders</div>
        <div class="idle-pills">
          ${pins.map((p) => `
            <button class="idle-pill" data-idle-pin="${escapeHtml(p.path)}" type="button" title="${escapeHtml(p.path)}">
              <span>📌</span>
              <span>${escapeHtml(p.label || p.path)}</span>
            </button>
          `).join('')}
        </div>
      </div>
    `;
  }
  if (recent.length > 0) {
    html += `
      <div class="idle-group">
        <div class="idle-group-title">Recent Searches</div>
        <div class="idle-pills">
          ${recent.slice(0, 6).map((q) => `
            <button class="idle-pill" data-idle-recent="${escapeHtml(q)}" type="button">
              <span>🕒</span>
              <span>${escapeHtml(q)}</span>
            </button>
          `).join('')}
        </div>
      </div>
    `;
  }

  els.compactIdlePanel.innerHTML = html;
  els.compactIdlePanel.querySelectorAll('[data-idle-pin]').forEach((btn) => {
    btn.addEventListener('click', () => setQueryAndSearch(`path:"${btn.dataset.idlePin}" `));
  });
  els.compactIdlePanel.querySelectorAll('[data-idle-recent]').forEach((btn) => {
    btn.addEventListener('click', () => setQueryAndSearch(btn.dataset.idleRecent));
  });
}

// --- Quick Utility Card (Calculator & Direct Path Jump) ---
async function copyTextWithFeedback(text, successMsg = 'Copied to clipboard') {
  const val = String(text ?? '');
  try {
    await bridge.copyText(val);
    showToast(successMsg, 'success');
  } catch {
    try {
      await navigator.clipboard.writeText(val);
      showToast(successMsg, 'success');
    } catch (err) {
      showToast(`Copy failed: ${err?.message || 'Clipboard unavailable'}`, 'error', 3000);
    }
  }
}

function clearStatPathPending() {
  if (statPathDebounceTimer) {
    clearTimeout(statPathDebounceTimer);
    statPathDebounceTimer = null;
  }
  statPathToken++;
}

function hideQuickUtilityCard() {
  if (!els.quickUtilityCard.classList.contains('hidden')) {
    els.quickUtilityCard.classList.add('hidden');
    els.quickUtilityCard.innerHTML = '';
    updateCompactHeight();
  }
}

function renderCalculatorCard(calc) {
  els.quickUtilityCard.innerHTML = `
    <div class="quick-util-row quick-util-calc">
      <div class="quick-util-badge" aria-hidden="true">=</div>
      <div class="quick-util-main">
        <div class="quick-util-value mono">${escapeHtml(calc.formatted)}</div>
        <div class="quick-util-detail">${escapeHtml(calc.detail)}${calc.explicit ? ' · Enter to copy' : ''}</div>
      </div>
      <div class="quick-util-actions">
        <button class="btn btn-sm btn-primary" data-util-copy-calc="1" type="button">Copy Result</button>
      </div>
    </div>
  `;
  els.quickUtilityCard.classList.remove('hidden');
  els.quickUtilityCard.querySelector('[data-util-copy-calc]')?.addEventListener('click', () => {
    copyTextWithFeedback(calc.rawValue, `Copied ${calc.rawValue}`);
    els.searchInput.focus();
  });
  updateCompactHeight();
}

function renderDirectPathCard(info) {
  const targetHit = {
    id: 0,
    fullPath: info.fullPath,
    isDir: !!info.isDir,
    name: info.name || info.fullPath,
    ext: info.ext || '',
  };
  const metaLabel = info.isDir ? 'Folder' : formatBytes(info.size);
  const iconHtml = state.settings.showIcons
    ? `<img class="quick-util-icon-img" src="${escapeHtml(getIconUrl(targetHit, 'sm'))}" alt="" /><span class="quick-util-icon-fallback" style="display:none">${info.isDir ? '📁' : '📄'}</span>`
    : `<span class="quick-util-icon-fallback">${info.isDir ? '📁' : '📄'}</span>`;

  els.quickUtilityCard.innerHTML = `
    <div class="quick-util-row quick-util-path">
      <div class="quick-util-path-icon">${iconHtml}</div>
      <div class="quick-util-main">
        <div class="quick-util-value-line">
          <span class="quick-util-title">${escapeHtml(targetHit.name)}</span>
          <span class="row-badge">${escapeHtml(metaLabel)}</span>
        </div>
        <div class="quick-util-detail mono" title="${escapeHtml(info.fullPath)}">${escapeHtml(info.fullPath)}</div>
      </div>
      <div class="quick-util-actions">
        <button class="btn btn-sm btn-primary" data-util-act="open" type="button">Open</button>
        <button class="btn btn-sm btn-secondary" data-util-act="reveal" type="button">Reveal</button>
        <button class="btn btn-sm btn-secondary" data-util-act="terminal" type="button">Terminal</button>
        <button class="btn btn-sm btn-secondary" data-util-act="copyPath" type="button">Copy Path</button>
      </div>
    </div>
  `;
  els.quickUtilityCard.classList.remove('hidden');
  const iconImg = els.quickUtilityCard.querySelector('.quick-util-icon-img');
  const iconFallback = els.quickUtilityCard.querySelector('.quick-util-icon-fallback');
  if (iconImg) {
    iconImg.addEventListener('error', () => {
      iconImg.style.display = 'none';
      if (iconFallback) iconFallback.style.display = 'inline-flex';
    });
  }
  els.quickUtilityCard.querySelectorAll('[data-util-act]').forEach((btn) => {
    btn.addEventListener('click', () => {
      executeAction(btn.dataset.utilAct, targetHit);
    });
  });
  updateCompactHeight();
}

function evaluateQueryUtilities(query) {
  const calc = evaluateQuickCalc(query);
  if (calc) {
    clearStatPathPending();
    activeDirectPath = null;
    activeCalcResult = calc;
    document.body.classList.toggle('calc-explicit-active', !!calc.explicit);
    renderCalculatorCard(calc);
    return { calc, pathCand: null };
  }

  activeCalcResult = null;
  document.body.classList.remove('calc-explicit-active');

  const cand = extractDirectPathCandidate(query);
  if (cand) {
    if (activeDirectPath && activeDirectPath.queryCand === cand) {
      return { calc: null, pathCand: cand };
    }
    clearStatPathPending();
    activeDirectPath = null;
    hideQuickUtilityCard();
    const token = ++statPathToken;
    statPathDebounceTimer = setTimeout(async () => {
      statPathDebounceTimer = null;
      if (!bridge.hasNativeBridge()) return;
      try {
        const res = await bridge.statPath(cand);
        if (token !== statPathToken) return;
        if (evaluateQuickCalc(state.query) || extractDirectPathCandidate(state.query) !== cand) {
          return;
        }
        if (res?.exists) {
          activeDirectPath = { ...res, queryCand: cand };
          renderDirectPathCard(activeDirectPath);
        } else {
          activeDirectPath = null;
          hideQuickUtilityCard();
        }
      } catch {
        if (token !== statPathToken) return;
        activeDirectPath = null;
        hideQuickUtilityCard();
      }
    }, 100);
    return { calc: null, pathCand: cand };
  }

  clearStatPathPending();
  activeDirectPath = null;
  hideQuickUtilityCard();
  return { calc: null, pathCand: null };
}

function getDirectPathHit() {
  if (!activeDirectPath || !activeDirectPath.exists) return null;
  return {
    id: 0,
    fullPath: activeDirectPath.fullPath,
    isDir: !!activeDirectPath.isDir,
    name: activeDirectPath.name || activeDirectPath.fullPath,
  };
}

// --- Search & Selection ---
function setQueryAndSearch(text) {
  state.query = text;
  els.searchInput.value = text;
  updateToolbarButtonsUi();
  triggerSearch(true);
  els.searchInput.focus();
  els.searchInput.setSelectionRange(text.length, text.length);
}

function triggerSearch(immediate = false) {
  if (searchDebounceTimer) {
    clearTimeout(searchDebounceTimer);
    searchDebounceTimer = null;
  }

  const chip = getActiveChip();
  const chipQuery = chip && chip.id !== 'all' ? (chip.query || '') : '';
  const query = state.query;

  updateHydrationHintUi();
  const { calc } = evaluateQueryUtilities(query);

  if ((!query.trim() && !chipQuery.trim()) || calc?.explicit) {
    state.latestSearchRequestId = ++state.requestIdCounter;
    state.isSearching = false;
    setSpinner(false);
    state.hits = [];
    state.totalMatches = 0;
    state.elapsedMs = 0;
    state.selectedIndex = -1;
    state.selectedId = 0;
    resultsView.setItems([]);
    previewPane.setHit(null);
    updateResultStatsUi();
    updateCompactHeight();
    return;
  }

  const run = () => {
    const reqId = ++state.requestIdCounter;
    state.latestSearchRequestId = reqId;
    state.isSearching = true;
    setSpinner(true);
    bridge.search({
      requestId: reqId,
      query,
      chipQuery,
      sortBy: state.sortBy,
      sortAsc: state.sortAsc,
    });
  };

  if (immediate) {
    run();
  } else {
    const delayMs = query.trim().length <= 1 ? 60 : 35;
    searchDebounceTimer = setTimeout(run, delayMs);
  }
}

function setSpinner(active) {
  els.searchSpinner.classList.toggle('hidden', !active);
  els.searchIconSvg.classList.toggle('hidden', active);
}

function selectIndex(idx, { scrollIntoView = true, smooth = false } = {}) {
  if (state.hits.length === 0) {
    state.selectedIndex = -1;
    state.selectedId = 0;
    resultsView.setSelectedIndex(-1);
    previewPane.setHit(null);
    return;
  }

  const clamped = Math.max(0, Math.min(state.hits.length - 1, idx));
  state.selectedIndex = clamped;
  const hit = state.hits[clamped];
  state.selectedId = hit ? hit.id : 0;
  resultsView.setSelectedIndex(clamped, { scrollIntoView, smooth });
  previewPane.setHit(hit);
}

function getSelectedHit() {
  if (state.selectedIndex >= 0 && state.selectedIndex < state.hits.length) {
    return state.hits[state.selectedIndex];
  }
  return null;
}

// --- Native Actions ---
async function executeAction(action, hit) {
  if (!hit) return;
  try {
    const res = await bridge.action({
      action,
      id: hit.id,
      fullPath: hit.fullPath,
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
      previewPane.invalidateId(deletedId, hit.fullPath);
      const nextIdx = resultsView.removeItemById(deletedId);
      state.totalMatches = Math.max(0, state.totalMatches - 1);
      selectIndex(nextIdx, { scrollIntoView: false });
      updateResultStatsUi();
      updateCompactHeight();
      showToast(`Moved "${hit.name}" to Recycle Bin`, 'info');
      return;
    }

    if (action === 'open' || action === 'reveal' || action === 'revealParent' || action === 'terminal') {
      const trimmed = state.query.trim();
      if (trimmed) {
        bridge.addRecentSearch(trimmed);
        const recent = [trimmed, ...(state.settings.recentSearches || []).filter((q) => q !== trimmed)].slice(0, 12);
        state.settings.recentSearches = recent;
        renderSidebar();
        renderCompactIdlePanel();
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
    renderSidebar();
    renderCompactIdlePanel();
    previewPane.refreshCurrent();
    updateCompactHeight();
    showToast('Updated pinned folders', 'info');
  } catch (err) {
    showToast(`Failed to update pin: ${err.message}`, 'error');
  }
}

// --- Mode, Toggles & Window Controls ---
function applyWindowMode() {
  state.windowMode = 'compact';
  applyThemeAndAppearance(state.settings);
  resultsView.refresh();
  previewPane.refreshCurrent();
  syncPaneVisibility();
  updateShortcutHintsUi();
  updateCompactHeight();
  if (!settingsModal.isOpen()) {
    els.searchInput.focus();
  }
}

async function toggleHiddenFiles() {
  state.settings.showHiddenFiles = !state.settings.showHiddenFiles;
  updateToolbarButtonsUi();
  showToast(state.settings.showHiddenFiles ? 'Showing hidden files' : 'Hiding hidden files', 'info', 1800);
  try {
    const res = await bridge.saveSettings(state.settings);
    if (res?.settings) state.settings = mergeSettings(res.settings);
  } catch {
    // Keep local toggle active
  }
  if (state.query.trim() || state.activeChipId !== 'all') {
    triggerSearch(true);
  }
}

// --- Event Bindings ---
function bindDomEvents() {
  els.searchInput.addEventListener('input', () => {
    state.query = els.searchInput.value;
    updateToolbarButtonsUi();
    triggerSearch(false);
  });

  els.btnClearQuery.addEventListener('click', () => {
    setQueryAndSearch('');
  });

  els.btnToggleChipsCompact.addEventListener('click', () => {
    state.compactDropdownOpen = !state.compactDropdownOpen;
    updateToolbarButtonsUi();
    updateCompactHeight();
    els.searchInput.focus();
  });

  els.btnToggleHidden.addEventListener('click', toggleHiddenFiles);
  els.btnOpenSettingsInline.addEventListener('click', () => settingsModal.open('general', { hideOnClose: false }));
  els.btnOpenSettingsTitlebar?.addEventListener('click', () => settingsModal.open('general', { hideOnClose: false }));

  els.btnToggleSidebar?.addEventListener('click', () => {
    state.sidebarCollapsed = !state.sidebarCollapsed;
    state.settings.sidebarCollapsed = state.sidebarCollapsed;
    syncPaneVisibility();
    saveLayoutSettingsNow();
  });

  els.btnWinMin.addEventListener('click', () => bridge.windowControl('minimize'));
  els.btnWinMax.addEventListener('click', () => bridge.windowControl('maximize'));
  els.btnWinHide.addEventListener('click', () => bridge.windowControl('hide'));

  // Titlebar drag & double-click maximize
  els.titlebar.addEventListener('mousedown', (e) => {
    if (e.button !== 0) return;
    if (e.target.closest('button, input, .win-controls')) return;
    bridge.windowControl('startDrag');
  });
  els.titlebar.addEventListener('dblclick', (e) => {
    if (e.target.closest('button, input, .win-controls')) return;
    bridge.windowControl('maximize');
  });

  els.compactDragHandle.addEventListener('mousedown', (e) => {
    if (e.button !== 0) return;
    bridge.windowControl('startDrag');
  });

  els.noticeBannerDismiss.addEventListener('click', () => {
    els.noticeBanner.classList.add('hidden');
    updateCompactHeight();
  });

  // Empty state interactive helpers (syntax pills + show hidden link)
  els.resultsEmpty.addEventListener('click', (e) => {
    const pill = e.target.closest('[data-example]');
    if (pill) {
      setQueryAndSearch(`${pill.dataset.example} `);
      return;
    }
    const act = e.target.closest('[data-empty-act]');
    if (act && act.dataset.emptyAct === 'toggleHidden') {
      toggleHiddenFiles();
    }
  });

  // Global keyboard-first shortcuts
  document.addEventListener('keydown', (e) => {
    // 1. Confirm dialog takes precedence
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

    // 2. Context menu
    if (contextMenu.isOpen()) {
      if (contextMenu.handleKeyDown(e)) return;
    }

    // 3. Settings modal
    if (settingsModal.isOpen()) {
      if (e.key === 'Escape' && !settingsModal.recordingHotkey) {
        e.preventDefault();
        settingsModal.close(true);
      } else if ((e.ctrlKey || e.metaKey) && !e.altKey && !e.shiftKey && (e.key === 's' || e.key === 'S') && !settingsModal.recordingHotkey) {
        e.preventDefault();
        settingsModal.save();
      }
      return;
    }

    const activeEl = document.activeElement;
    const inSearchInput = activeEl === els.searchInput;
    const inEditable = inSearchInput || ['INPUT', 'TEXTAREA', 'SELECT'].includes(activeEl?.tagName);

    if (e.key === 'ArrowDown') {
      if (state.hits.length > 0) {
        e.preventDefault();
        selectIndex(state.selectedIndex + 1);
      }
      return;
    }

    if (e.key === 'ArrowUp') {
      if (state.hits.length > 0) {
        e.preventDefault();
        selectIndex(state.selectedIndex <= 0 ? 0 : state.selectedIndex - 1);
      }
      return;
    }

    if (e.key === 'PageDown') {
      if (state.hits.length > 0) {
        e.preventDefault();
        selectIndex(state.selectedIndex + resultsView.getPageSize());
      }
      return;
    }

    if (e.key === 'PageUp') {
      if (state.hits.length > 0) {
        e.preventDefault();
        selectIndex(state.selectedIndex - resultsView.getPageSize());
      }
      return;
    }

    if (e.key === 'Home') {
      if (state.hits.length > 0 && (e.ctrlKey || !inSearchInput || els.searchInput.value === '')) {
        e.preventDefault();
        selectIndex(0);
      }
      return;
    }

    if (e.key === 'End') {
      if (state.hits.length > 0 && (e.ctrlKey || !inSearchInput || els.searchInput.value === '')) {
        e.preventDefault();
        selectIndex(state.hits.length - 1);
      }
      return;
    }

    if (e.key === 'Enter') {
      if (activeCalcResult?.explicit && !e.ctrlKey && !e.altKey && !e.shiftKey) {
        e.preventDefault();
        copyTextWithFeedback(activeCalcResult.rawValue, `Copied ${activeCalcResult.rawValue}`);
        return;
      }
      const hit = getSelectedHit() || (state.hits.length === 0 ? getDirectPathHit() : null);
      if (hit) {
        e.preventDefault();
        if (e.altKey && !e.ctrlKey && !e.shiftKey) {
          executeAction('properties', hit);
        } else {
          const defAct = state.settings.defaultEnterAction || 'reveal';
          const altAct = defAct === 'reveal' ? 'open' : 'reveal';
          executeAction(e.ctrlKey ? altAct : defAct, hit);
        }
      }
      return;
    }

    if (e.ctrlKey && e.shiftKey && !e.altKey && (e.key === 't' || e.key === 'T')) {
      const hit = getSelectedHit() || (state.hits.length === 0 ? getDirectPathHit() : null);
      if (hit) {
        e.preventDefault();
        executeAction('terminal', hit);
      }
      return;
    }

    if (e.ctrlKey && !e.altKey && !e.shiftKey && !e.metaKey) {
      const chipDigit = /^[1-9]$/.test(e.key)
        ? e.key
        : (/^Digit([1-9])$/.test(e.code || '') ? e.code.slice(5) : null);
      if (chipDigit) {
        const chips = (state.settings.filterChips || []).filter((c) => c.enabled !== false);
        const chipIdx = Number(chipDigit) - 1;
        if (chipIdx >= 0 && chipIdx < chips.length) {
          e.preventDefault();
          state.activeChipId = chips[chipIdx].id;
          renderFilterChips();
          triggerSearch(true);
          els.searchInput.focus();
        }
        return;
      }
    }

    if (e.ctrlKey && !e.altKey && (e.key === 'c' || e.key === 'C')) {
      const hit = getSelectedHit();
      if (!hit) return;
      if (e.shiftKey) {
        e.preventDefault();
        executeAction('copyFile', hit);
        return;
      }
      // Allow copying highlighted query text if user selected text inside input
      if (inSearchInput && els.searchInput.selectionStart !== els.searchInput.selectionEnd) {
        return;
      }
      e.preventDefault();
      executeAction('copyPath', hit);
      return;
    }

    if (e.ctrlKey && !e.shiftKey && !e.altKey && (e.key === 'h' || e.key === 'H')) {
      e.preventDefault();
      toggleHiddenFiles();
      return;
    }

    if (e.ctrlKey && !e.shiftKey && !e.altKey && e.key === ',') {
      e.preventDefault();
      settingsModal.open('general', { hideOnClose: false });
      return;
    }

    if (e.ctrlKey && !e.shiftKey && !e.altKey && (e.key === 'f' || e.key === 'F' || e.key === 'l' || e.key === 'L')) {
      e.preventDefault();
      els.searchInput.focus();
      els.searchInput.select();
      return;
    }

    if (e.key === 'Delete' && !inEditable) {
      const hit = getSelectedHit();
      if (hit) {
        e.preventDefault();
        requestDeleteHit(hit);
      }
      return;
    }

    if (e.key === 'Escape') {
      e.preventDefault();
      if (state.query.length > 0 || state.activeChipId !== 'all' || state.compactDropdownOpen) {
        state.compactDropdownOpen = false;
        compactIdleDismissed = true;
        state.activeChipId = 'all';
        renderFilterChips();
        setQueryAndSearch('');
        updateToolbarButtonsUi();
        updateCompactHeight();
      } else if (!compactIdleDismissed && hasCompactDropdown()) {
        compactIdleDismissed = true;
        updateCompactHeight();
      } else {
        bridge.windowControl('hide');
      }
      return;
    }

    // Redirect printable typing to searchInput if user focused results list
    if (!inEditable && !e.ctrlKey && !e.altKey && !e.metaKey && e.key.length === 1) {
      els.searchInput.focus();
    }
  });
}

// --- App Update Banner & Install Flow ---
function normalizeUpdateInfo(raw) {
  const src = raw?.update || raw?.info || raw;
  if (!src || typeof src !== 'object') return null;
  return {
    status: String(src.status || ''),
    currentVersion: String(src.currentVersion || state.appVersion || '1.0.0'),
    latestVersion: String(src.latestVersion || ''),
    releaseNotes: String(src.releaseNotes || ''),
    releaseUrl: String(src.releaseUrl || ''),
    assetName: String(src.assetName || ''),
    assetUrl: String(src.assetUrl || ''),
    sha256Url: String(src.sha256Url || ''),
    error: String(src.error || ''),
  };
}

function isUpdateAvailableInfo(info) {
  if (!info || !info.latestVersion) return false;
  const st = info.status.toLowerCase();
  if (st === 'available' || st === 'update_available' || st === 'updateavailable') return true;
  if (st === 'up_to_date' || st === 'uptodate' || st === 'none' || st === 'error' || st === 'unconfigured' || st === 'not_configured') {
    return false;
  }
  return Boolean(info.assetUrl || info.releaseUrl);
}

function formatUpdateStage(progress) {
  if (!progress) return '';
  if (progress.message) return String(progress.message);
  const stage = String(progress.stage || progress.phase || progress.status || '').toLowerCase();
  if (stage.includes('download')) return 'Downloading update package...';
  if (stage.includes('verif') || stage.includes('hash') || stage.includes('sha')) return 'Verifying SHA-256 checksum...';
  if (stage.includes('extract') || stage.includes('stage')) return 'Extracting update...';
  if (stage.includes('apply') || stage.includes('restart') || stage.includes('launch')) return 'Applying update and restarting...';
  if (stage.includes('done') || stage.includes('complete')) return 'Update staged — restarting Searcher...';
  return 'Updating Searcher...';
}

async function startUpdateInstall(info) {
  const target = normalizeUpdateInfo(info || state.updateInfo);
  if (!target || !target.assetUrl) {
    if (target?.releaseUrl) {
      bridge.openExternalUrl(target.releaseUrl).catch(() => {});
    } else {
      showToast('No downloadable update package is available for this release.', 'warn', 3500);
    }
    return;
  }
  if (updateInstalling) return;
  updateInstalling = true;
  updateBannerDismissed = false;
  state.updateInfo = target;
  state.updateProgress = { stage: 'downloading', percent: 0, message: 'Starting update download...' };
  renderUpdateBanner();
  settingsModal.refreshUpdateUi?.();

  try {
    const res = await bridge.installUpdate(target);
    if (res?.error) {
      throw new Error(res.error);
    }
    if (res?.ok === false) {
      throw new Error('Failed to start update installation');
    }
  } catch (err) {
    updateInstalling = false;
    state.updateProgress = {
      stage: 'error',
      error: err?.message || 'Could not download or verify the update.',
    };
    renderUpdateBanner();
    settingsModal.refreshUpdateUi?.();
    showToast(`Update failed: ${state.updateProgress.error}`, 'error', 4500);
  }
}

function renderUpdateBanner() {
  if (!els.updateBanner) return;
  const info = state.updateInfo;
  const progress = state.updateProgress;
  const hasError = Boolean(progress && (String(progress.stage || '').toLowerCase() === 'error' || progress.error));
  const isBusy = Boolean(progress && !hasError);

  if (!info || !isUpdateAvailableInfo(info) || (updateBannerDismissed && !isBusy && !hasError)) {
    if (!els.updateBanner.classList.contains('hidden')) {
      els.updateBanner.classList.add('hidden');
      els.updateBanner.classList.remove('update-banner-error');
      els.updateBanner.innerHTML = '';
      updateCompactHeight();
    }
    return;
  }

  els.updateBanner.classList.toggle('update-banner-error', hasError);

  if (hasError) {
    const errMsg = progress.error || progress.message || 'Update download or verification failed.';
    els.updateBanner.innerHTML = `
      <div class="update-banner-row">
        <div class="update-banner-main">
          <div class="update-banner-title">Update failed — Version ${escapeHtml(info.latestVersion)}</div>
          <div class="update-banner-sub" title="${escapeHtml(errMsg)}">${escapeHtml(errMsg)}</div>
        </div>
        <div class="update-banner-actions">
          ${info.assetUrl ? `<button class="btn btn-sm btn-primary" data-upd-retry="1" type="button">Retry</button>` : ''}
          ${info.releaseUrl ? `<button class="btn btn-sm btn-secondary" data-upd-notes="1" type="button">View release notes</button>` : ''}
          <button class="btn btn-sm btn-ghost" data-upd-later="1" type="button">Dismiss</button>
        </div>
      </div>
    `;
  } else if (isBusy) {
    const pctNum = Number(progress.percent ?? progress.progress ?? -1);
    const hasPct = Number.isFinite(pctNum) && pctNum >= 0 && pctNum <= 100;
    const pctClamped = hasPct ? Math.round(pctNum) : 0;
    const stageText = formatUpdateStage(progress);
    els.updateBanner.innerHTML = `
      <div class="update-banner-row">
        <div class="update-banner-main">
          <div class="update-banner-title">Updating to Version ${escapeHtml(info.latestVersion)}</div>
          <div class="update-banner-sub">${escapeHtml(stageText)}</div>
        </div>
      </div>
      <div class="update-progress-wrap">
        <div class="update-progress-track">
          <div class="update-progress-fill ${hasPct ? '' : 'indeterminate'}" style="width:${pctClamped}%"></div>
        </div>
        ${hasPct ? `<span class="update-progress-pct mono">${pctClamped}%</span>` : ''}
      </div>
    `;
  } else {
    const subText = info.assetUrl
      ? `Currently running v${info.currentVersion}. Verified with SHA-256 before installing.`
      : `Currently running v${info.currentVersion}. Download this release from GitHub.`;
    els.updateBanner.innerHTML = `
      <div class="update-banner-row">
        <div class="update-banner-main">
          <div class="update-banner-title">Update available — Version ${escapeHtml(info.latestVersion)}</div>
          <div class="update-banner-sub">${escapeHtml(subText)}</div>
        </div>
        <div class="update-banner-actions">
          ${info.assetUrl ? `<button class="btn btn-sm btn-primary" data-upd-install="1" type="button">Update now</button>` : ''}
          ${info.releaseUrl ? `<button class="btn btn-sm btn-secondary" data-upd-notes="1" type="button">View release notes</button>` : ''}
          <button class="btn btn-sm btn-ghost" data-upd-later="1" type="button">Remind me later</button>
        </div>
      </div>
    `;
  }

  els.updateBanner.classList.remove('hidden');

  els.updateBanner.querySelector('[data-upd-install]')?.addEventListener('click', () => {
    startUpdateInstall(info);
  });
  els.updateBanner.querySelector('[data-upd-retry]')?.addEventListener('click', () => {
    startUpdateInstall(info);
  });
  els.updateBanner.querySelector('[data-upd-notes]')?.addEventListener('click', () => {
    if (info.releaseUrl) {
      bridge.openExternalUrl(info.releaseUrl).catch((err) => {
        showToast(`Could not open release notes: ${err?.message || 'Blocked URL'}`, 'error', 3500);
      });
    }
  });
  els.updateBanner.querySelector('[data-upd-later]')?.addEventListener('click', () => {
    updateBannerDismissed = true;
    if (hasError) {
      state.updateProgress = null;
    }
    renderUpdateBanner();
    settingsModal.refreshUpdateUi?.();
  });

  updateCompactHeight();
}

// --- Native Push Events ---
function bindBridgeEvents() {
  bridge.on('indexStatus', (data) => {
    const prev = state.indexStatus || {};
    const prevCount = Number(prev.totalItems ?? prev.indexedCount ?? prev.totalEntries ?? prev.count ?? 0);
    const prevPhase = String(prev.phase || prev.stateText || prev.state || '').toLowerCase();
    const wasReady = (typeof prev.ready === 'boolean') ? prev.ready : (prevPhase === 'ready');

    state.indexStatus = { ...state.indexStatus, ...data };
    updateIndexStatusUi();
    settingsModal.refreshHeaderBadges?.();

    const next = state.indexStatus;
    const nextCount = Number(next.totalItems ?? next.indexedCount ?? next.totalEntries ?? next.count ?? 0);
    const nextPhase = String(next.phase || next.stateText || next.state || '').toLowerCase();
    const isReady = (typeof next.ready === 'boolean') ? next.ready : (nextPhase === 'ready');

    if (!wasReady && isReady) {
      previewPane.clearCache();
    }

    const hasActiveSearch = state.query.trim().length > 0 || state.activeChipId !== 'all';
    if (hasActiveSearch && ((!wasReady && isReady) || (prevCount === 0 && nextCount > 0 && state.hits.length === 0 && !state.isSearching))) {
      triggerSearch(true);
    } else if (!wasReady && isReady && previewPane.currentHit) {
      previewPane.refreshCurrent();
    }
  });

  bridge.on('searchResults', (data) => {
    if (!data || data.requestId !== state.latestSearchRequestId) return;
    state.isSearching = false;
    setSpinner(false);
    state.hits = Array.isArray(data.hits) ? data.hits : [];
    state.totalMatches = data.totalMatches ?? state.hits.length;
    state.elapsedMs = data.elapsedMs ?? 0;

    updateCompactHeight();
    resultsView.setItems(state.hits, { resetScroll: true });
    if (state.hits.length > 0) {
      selectIndex(0, { scrollIntoView: false });
    } else {
      selectIndex(-1, { scrollIntoView: false });
    }
    updateResultStatsUi();
  });

  bridge.on('windowShown', () => {
    contextMenu.close();
    if (settingsModal.isOpen() || pendingOpenSettingsTab !== null) {
      return;
    }
    compactIdleDismissed = false;
    updateCompactHeight();
    requestAnimationFrame(() => {
      if (!settingsModal.isOpen()) {
        els.searchInput.focus();
        els.searchInput.select();
      }
    });
  });

  bridge.on('windowModeChanged', () => {
    applyWindowMode('compact');
  });

  bridge.on('systemThemeChanged', (data) => {
    if (data?.theme) {
      state.systemTheme = data.theme;
      if (state.settings.theme === 'system') {
        applyThemeAndAppearance(state.settings);
      }
    }
  });

  bridge.on('openSettings', (data) => {
    const tab = data?.tab || 'general';
    const hideOnClose = !!data?.hideOnClose;
    if (!initCompleted) {
      pendingOpenSettingsTab = tab;
      pendingOpenSettingsHideOnClose = hideOnClose;
      return;
    }
    settingsModal.open(tab, { hideOnClose });
  });

  bridge.on('settingsChanged', (data) => {
    if (!data?.settings) return;
    const nextSettings = mergeSettings(data.settings);
    if (JSON.stringify(nextSettings) === JSON.stringify(state.settings)) {
      return;
    }
    state.settings = nextSettings;
    syncLayoutFromSettings(state.settings);
    if (!settingsModal.isOpen()) {
      syncAfterSettingsChange();
    } else {
      renderSidebar();
      renderCompactIdlePanel();
    }
  });

  bridge.on('drivesChanged', (data) => {
    if (Array.isArray(data?.drives)) {
      state.detectedDrives = data.drives;
      renderSidebar();
    }
  });

  bridge.on('setSearchQuery', (data) => {
    if (typeof data?.query === 'string') {
      if (!initCompleted) {
        pendingInitialSearchQuery = data.query;
        return;
      }
      setQueryAndSearch(data.query);
    }
  });

  bridge.on('updateAvailable', (data) => {
    const info = normalizeUpdateInfo(data);
    if (!info) return;
    state.updateInfo = info;
    state.updateProgress = null;
    updateInstalling = false;
    updateBannerDismissed = Boolean(
      info.latestVersion &&
      state.settings.dismissedUpdateVersion &&
      state.settings.dismissedUpdateVersion === info.latestVersion
    );
    renderUpdateBanner();
    settingsModal.refreshUpdateUi?.();
  });

  bridge.on('updateProgress', (data) => {
    if (!data || typeof data !== 'object') return;
    state.updateProgress = { ...data };
    const stage = String(data.stage || data.phase || data.status || '').toLowerCase();
    if (stage === 'error' || data.error || stage === 'done' || stage === 'complete' || stage === 'restarting') {
      updateInstalling = false;
    }
    if (stage === 'error' || data.error) {
      updateBannerDismissed = false;
    }
    renderUpdateBanner();
    settingsModal.refreshUpdateUi?.();
  });
}

// --- Boot ---
async function bootstrap() {
  bindDomEvents();
  bindBridgeEvents();
  applyThemeAndAppearance(state.settings);

  if (!bridge.hasNativeBridge()) {
    // Graceful preview fallback if loaded outside WebView2
    renderFilterChips();
    renderSidebar();
    updateIndexStatusUi();
    updateShortcutHintsUi();
    syncPaneVisibility();
    initCompleted = true;
    if (pendingInitialSearchQuery !== null) {
      const q = pendingInitialSearchQuery;
      pendingInitialSearchQuery = null;
      setQueryAndSearch(q);
    }
    if (pendingOpenSettingsTab !== null) {
      const tab = pendingOpenSettingsTab;
      const hideOnClose = pendingOpenSettingsHideOnClose;
      pendingOpenSettingsTab = null;
      pendingOpenSettingsHideOnClose = false;
      settingsModal.open(tab, { hideOnClose });
    }
    return;
  }

  try {
    const initData = await bridge.init();
    if (initData.settings) state.settings = mergeSettings(initData.settings);
    syncLayoutFromSettings(state.settings);
    lastPreviewMaxBytes = state.settings.previewMaxBytes;
    if (initData.systemTheme) state.systemTheme = initData.systemTheme;
    if (initData.appName) state.appName = String(initData.appName);
    if (initData.appVersion) state.appVersion = String(initData.appVersion);
    if (typeof initData.githubRepo === 'string') state.githubRepo = initData.githubRepo;
    if (typeof initData.isPortable === 'boolean') state.isPortable = initData.isPortable;
    state.canInstallElevatedTask = initData.canInstallElevatedTask !== false;
    state.windowMode = 'compact';
    state.isElevated = !!initData.isElevated;
    state.elevatedTaskInstalled = !!initData.elevatedTaskInstalled;
    if (Array.isArray(initData.detectedDrives)) state.detectedDrives = initData.detectedDrives;
    if (initData.status) state.indexStatus = { ...state.indexStatus, ...initData.status };

    if (initData.hotkeyFallbackNotice) {
      els.noticeBannerText.textContent = initData.hotkeyFallbackNotice;
      els.noticeBanner.classList.remove('hidden');
    }

    applyThemeAndAppearance(state.settings);
    renderFilterChips();
    renderSidebar();
    renderCompactIdlePanel();
    resultsView.refresh();
    updateIndexStatusUi();
    updateShortcutHintsUi();
    updateToolbarButtonsUi();
    syncPaneVisibility();
    renderUpdateBanner();
    updateCompactHeight();
    initCompleted = true;

    if (pendingInitialSearchQuery !== null) {
      const q = pendingInitialSearchQuery;
      pendingInitialSearchQuery = null;
      setQueryAndSearch(q);
    } else if (pendingOpenSettingsTab === null) {
      els.searchInput.focus();
    }

    if (pendingOpenSettingsTab !== null) {
      const tab = pendingOpenSettingsTab;
      const hideOnClose = pendingOpenSettingsHideOnClose;
      pendingOpenSettingsTab = null;
      pendingOpenSettingsHideOnClose = false;
      settingsModal.open(tab, { hideOnClose });
    }
  } catch (err) {
    console.error('[app] Init failed:', err);
    const errMsg = err?.message || 'Unable to connect to Searcher backend';
    state.indexStatus = {
      ...state.indexStatus,
      phase: 'error',
      indexing: false,
      ready: false,
      message: 'Initialization failed',
    };
    els.noticeBannerText.textContent = `Searcher failed to initialize: ${errMsg}`;
    els.noticeBanner.classList.remove('hidden');
    applyThemeAndAppearance(state.settings);
    renderFilterChips();
    renderSidebar();
    renderCompactIdlePanel();
    updateIndexStatusUi();
    updateShortcutHintsUi();
    updateToolbarButtonsUi();
    syncPaneVisibility();
    updateCompactHeight();
    initCompleted = true;
    showToast(`Initialization failed: ${errMsg}`, 'error', 5000);

    if (pendingInitialSearchQuery !== null) {
      const q = pendingInitialSearchQuery;
      pendingInitialSearchQuery = null;
      setQueryAndSearch(q);
    }
    if (pendingOpenSettingsTab !== null) {
      const tab = pendingOpenSettingsTab;
      const hideOnClose = pendingOpenSettingsHideOnClose;
      pendingOpenSettingsTab = null;
      pendingOpenSettingsHideOnClose = false;
      settingsModal.open(tab, { hideOnClose });
    }
  }
}

document.addEventListener('DOMContentLoaded', bootstrap);
