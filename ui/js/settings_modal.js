// Full Tabbed Fluent Settings Modal matching AppSettings JSON schema

import { bridge } from './bridge.js';
import {
  state,
  cloneSettings,
  createDefaultSettings,
  mergeSettings,
  escapeHtml,
  formatBytes,
  getChipIconSvg,
  DEFAULT_FILTER_CHIPS,
  applyThemeAndAppearance,
  showToast,
  WIDGET_SECTION_META,
  normalizeWidgetSectionOrder,
} from './state.js';

const ACCENT_PRESETS = [
  { name: 'Windows Blue', hex: '#0078D4' },
  { name: 'Iris Purple', hex: '#6B69D6' },
  { name: 'Orchid', hex: '#8764B8' },
  { name: 'Teal', hex: '#0099BC' },
  { name: 'Mint', hex: '#00B294' },
  { name: 'Emerald', hex: '#107C10' },
  { name: 'Amber', hex: '#CA5010' },
  { name: 'Crimson', hex: '#E74856' },
];

const SPECIAL_VK_MAP = {
  Space: { vk: 0x20, label: 'Space' },
  Enter: { vk: 0x0d, label: 'Enter' },
  Tab: { vk: 0x09, label: 'Tab' },
  Backspace: { vk: 0x08, label: 'Backspace' },
  Insert: { vk: 0x2d, label: 'Insert' },
  Delete: { vk: 0x2e, label: 'Delete' },
  Home: { vk: 0x24, label: 'Home' },
  End: { vk: 0x23, label: 'End' },
  PageUp: { vk: 0x21, label: 'PgUp' },
  PageDown: { vk: 0x22, label: 'PgDn' },
  ArrowUp: { vk: 0x26, label: 'Up' },
  ArrowDown: { vk: 0x28, label: 'Down' },
  ArrowLeft: { vk: 0x25, label: 'Left' },
  ArrowRight: { vk: 0x27, label: 'Right' },
  Backquote: { vk: 0xc0, label: '`' },
  Minus: { vk: 0xbd, label: '-' },
  Equal: { vk: 0xbb, label: '=' },
  BracketLeft: { vk: 0xdb, label: '[' },
  BracketRight: { vk: 0xdd, label: ']' },
  Backslash: { vk: 0xdc, label: '\\' },
  Semicolon: { vk: 0xba, label: ';' },
  Quote: { vk: 0xde, label: "'" },
  Comma: { vk: 0xbc, label: ',' },
  Period: { vk: 0xbe, label: '.' },
  Slash: { vk: 0xbf, label: '/' },
};

function keyEventToWin32Hotkey(e) {
  const mods =
    (e.altKey ? 1 : 0) |
    (e.ctrlKey ? 2 : 0) |
    (e.shiftKey ? 4 : 0) |
    (e.metaKey ? 8 : 0);

  // Ignore bare modifier presses
  if (['Alt', 'Control', 'Shift', 'Meta', 'OS'].includes(e.key)) {
    return null;
  }

  let vk = 0;
  let keyLabel = '';
  const code = e.code || '';

  if (/^Key[A-Z]$/.test(code)) {
    const ch = code.slice(3);
    vk = ch.charCodeAt(0);
    keyLabel = ch;
  } else if (/^Digit[0-9]$/.test(code)) {
    const d = code.slice(5);
    vk = d.charCodeAt(0);
    keyLabel = d;
  } else if (/^F([1-9]|1[0-2])$/.test(code)) {
    const n = Number(code.slice(1));
    vk = 0x70 + (n - 1);
    keyLabel = code;
  } else if (SPECIAL_VK_MAP[code]) {
    vk = SPECIAL_VK_MAP[code].vk;
    keyLabel = SPECIAL_VK_MAP[code].label;
  } else if (e.keyCode >= 0x20 && e.keyCode <= 0xdf) {
    vk = e.keyCode;
    keyLabel = e.key.length === 1 ? e.key.toUpperCase() : e.key;
  }

  if (!vk || mods === 0) {
    return { invalid: true, reason: 'Include at least one modifier (Ctrl, Alt, Shift, or Win).' };
  }

  const parts = [];
  if (mods & 2) parts.push('Ctrl');
  if (mods & 1) parts.push('Alt');
  if (mods & 4) parts.push('Shift');
  if (mods & 8) parts.push('Win');
  parts.push(keyLabel);

  return {
    invalid: false,
    hotkeyModifiers: mods,
    hotkeyVk: vk,
    hotkeyDisplay: parts.join('+'),
  };
}

export class SettingsModal {
  constructor({
    modalEl,
    panelEl,
    tabsEl,
    warningEl,
    saveBtn,
    cancelBtn,
    closeXBtn,
    onSaved,
    onClosed,
    onOpenConfirm,
    onBeforeOpen,
    onStartUpdate,
  }) {
    this.modalEl = modalEl;
    this.panelEl = panelEl;
    this.tabsEl = tabsEl;
    this.warningEl = warningEl;
    this.saveBtn = saveBtn;
    this.cancelBtn = cancelBtn;
    this.closeXBtn = closeXBtn;
    this.onSaved = onSaved;
    this.onClosed = onClosed;
    this.onOpenConfirm = onOpenConfirm;
    this.onBeforeOpen = onBeforeOpen;
    this.onStartUpdate = onStartUpdate;

    this.activeTab = 'general';
    this.draft = null;
    this.initialWidgetSnapshot = null;
    this.widgetLivePreviewDirty = false;
    this.checkingUpdates = false;
    this.recordingHotkey = false;
    this.backupJsonText = '';
    this.hideOnClose = false;
    this.headerEl = this.modalEl.querySelector('#settings-header');
    this.headerBadgesEl = this.modalEl.querySelector('#settings-header-badges');
    this.dirtyIndicatorEl = this.modalEl.querySelector('#settings-dirty-indicator');
    this.navSearchInput = this.modalEl.querySelector('#settings-nav-search');
    this.filterQuery = '';

    this._bindChrome();
  }

  isOpen() {
    return !this.modalEl.classList.contains('hidden');
  }

  open(tab = 'general', { hideOnClose = false } = {}) {
    this.activeTab = tab === 'updates' ? 'about' : tab;
    this.hideOnClose = Boolean(hideOnClose);
    this.draft = cloneSettings(state.settings);
    this.initialWidgetSnapshot = cloneSettings(state.settings.widget || createDefaultSettings().widget);
    this.widgetLivePreviewDirty = false;
    this.recordingHotkey = false;
    this.filterQuery = '';
    if (this.navSearchInput) {
      this.navSearchInput.value = '';
    }
    this.warningEl.classList.add('hidden');
    this.warningEl.textContent = '';

    this.onBeforeOpen?.();
    this.modalEl.classList.remove('hidden');
    this._syncTabHighlight();
    this.refreshHeaderBadges();
    this.renderTab();
    this._updateDirtyIndicator();
  }

  close(revertPreview = true) {
    if (!this.isOpen()) return;
    this.recordingHotkey = false;
    const hideWindow = this.hideOnClose;
    this.hideOnClose = false;
    this.modalEl.classList.add('hidden');
    if (revertPreview) {
      if (this.widgetLivePreviewDirty && this.initialWidgetSnapshot) {
        const snapshot = cloneSettings(this.initialWidgetSnapshot);
        state.settings.widget = snapshot;
        bridge.widgetControl({ op: 'saveWidgetState', widget: snapshot }).catch(() => {});
        bridge.widgetControl({ op: snapshot.enabled !== false ? 'show' : 'hide' }).catch(() => {});
      }
      applyThemeAndAppearance(state.settings);
    }
    this.initialWidgetSnapshot = null;
    this.widgetLivePreviewDirty = false;
    this.draft = null;
    this.onClosed?.({ hideWindow });
  }

  _bindChrome() {
    this.headerEl?.addEventListener('mousedown', (e) => {
      if (e.button !== 0) return;
      if (e.target.closest('button, input, select, textarea, a')) return;
      bridge.windowControl('startDrag');
    });

    this.tabsEl.addEventListener('click', (e) => {
      const btn = e.target.closest('.settings-tab');
      if (!btn) return;
      this._commitPendingInputs();
      this.activeTab = btn.dataset.tab;
      this.recordingHotkey = false;
      this.filterQuery = '';
      if (this.navSearchInput) {
        this.navSearchInput.value = '';
      }
      this._syncTabHighlight();
      this.renderTab();
      this._updateDirtyIndicator();
    });

    this.navSearchInput?.addEventListener('input', () => {
      this.filterQuery = this.navSearchInput.value.trim().toLowerCase();
      this._applySearchFilter();
    });

    this.panelEl.addEventListener('input', () => {
      requestAnimationFrame(() => this._updateDirtyIndicator());
    });
    this.panelEl.addEventListener('change', () => {
      requestAnimationFrame(() => this._updateDirtyIndicator());
    });

    this.cancelBtn.addEventListener('click', () => this.close(true));
    this.closeXBtn.addEventListener('click', () => this.close(true));

    this.saveBtn.addEventListener('click', () => this.save());
  }

  _syncTabHighlight() {
    this.tabsEl.querySelectorAll('.settings-tab').forEach((btn) => {
      btn.classList.toggle('active', btn.dataset.tab === this.activeTab);
    });
  }

  refreshHeaderBadges() {
    if (!this.headerBadgesEl) return;
    const st = state.indexStatus || {};
    const count = Number(st.totalItems ?? st.indexedCount ?? st.totalEntries ?? st.count ?? 0);
    const engineLabel = st.usedNtfs ? 'NTFS USN' : 'Crawler';
    const privLabel = state.isElevated ? 'Admin' : 'Standard';
    const verLabel = `v${state.appVersion || '1.0.0'}`;
    this.headerBadgesEl.innerHTML = `
      <span class="pill-badge pill-neutral" title="Searcher version">${escapeHtml(verLabel)}</span>
      <span class="pill-badge pill-neutral" title="Total indexed files and folders">${count.toLocaleString()} items</span>
      <span class="pill-badge ${st.usedNtfs ? 'pill-success' : 'pill-neutral'}" title="Active indexing engine">${engineLabel}</span>
      <span class="pill-badge ${state.isElevated ? 'pill-success' : 'pill-neutral'}" title="Process elevation level">${privLabel}</span>
    `;
  }

  _updateDirtyIndicator() {
    if (!this.dirtyIndicatorEl || !this.draft) return;
    const compareDraft = cloneSettings(this.draft);
    const compareSaved = cloneSettings(state.settings);
    compareDraft.expandedBounds = compareSaved.expandedBounds;
    if (compareDraft.widget && compareSaved.widget) {
      compareDraft.widget.bounds = compareSaved.widget.bounds;
      compareDraft.widget.sectionCollapsed = compareSaved.widget.sectionCollapsed;
    }
    const isDirty = JSON.stringify(compareDraft) !== JSON.stringify(compareSaved);
    this.dirtyIndicatorEl.textContent = isDirty ? 'Unsaved changes' : 'All changes saved';
    this.dirtyIndicatorEl.classList.toggle('unsaved', isDirty);
  }

  _commitPendingInputs() {
    if (!this.draft) return;
    const dirInp = this.panelEl.querySelector('#set-dirname-input');
    if (dirInp) {
      const val = dirInp.value.trim();
      if (val) {
        if (!Array.isArray(this.draft.excludedDirNames)) {
          this.draft.excludedDirNames = [];
        }
        if (!this.draft.excludedDirNames.includes(val)) {
          this.draft.excludedDirNames.push(val);
        }
        dirInp.value = '';
      }
    }

    const maxResultsEl = this.panelEl.querySelector('#set-max-results');
    if (maxResultsEl) {
      const parsed = parseInt(maxResultsEl.value, 10);
      const fallback = Number(this.draft.maxResults) || 500;
      const clamped = Math.max(50, Math.min(5000, Number.isFinite(parsed) ? parsed : fallback));
      this.draft.maxResults = clamped;
      maxResultsEl.value = String(clamped);
    }
  }

  _syncLiveExternalFieldsToDraft() {
    if (!this.draft) return;
    if (state.settings.columnWidths && typeof state.settings.columnWidths === 'object') {
      this.draft.columnWidths = { ...state.settings.columnWidths };
    }
    this.draft.sidebarCollapsed = Boolean(state.settings.sidebarCollapsed);
    this.draft.previewCollapsed = Boolean(state.settings.previewCollapsed);
    if (state.settings.widget?.sectionCollapsed && this.draft.widget && typeof this.draft.widget === 'object') {
      this.draft.widget.sectionCollapsed = { ...state.settings.widget.sectionCollapsed };
    }
  }

  async _persistDraftBeforeAction() {
    if (!this.draft) return null;
    this._commitPendingInputs();
    this._syncLiveExternalFieldsToDraft();
    const res = await bridge.saveSettings(this.draft);
    const saved = mergeSettings(res.settings || this.draft);
    state.settings = saved;
    if (res.hotkeyRegistered === false) {
      this.draft.hotkeyModifiers = saved.hotkeyModifiers;
      this.draft.hotkeyVk = saved.hotkeyVk;
      this.draft.hotkeyDisplay = saved.hotkeyDisplay;
    }
    applyThemeAndAppearance(saved);
    this.onSaved?.(res);
    return res;
  }

  async save() {
    if (!this.draft) return;
    this._commitPendingInputs();
    this._syncLiveExternalFieldsToDraft();
    this.saveBtn.disabled = true;
    try {
      const res = await bridge.saveSettings(this.draft);
      const saved = mergeSettings(res.settings || this.draft);
      state.settings = saved;
      applyThemeAndAppearance(saved);

      if (res.hotkeyRegistered === false) {
        this.draft.hotkeyModifiers = saved.hotkeyModifiers;
        this.draft.hotkeyVk = saved.hotkeyVk;
        this.draft.hotkeyDisplay = saved.hotkeyDisplay;
        const warnMsg = res.hotkeyWarning || 'Could not register the requested hotkey. Restored previous shortcut.';
        this.warningEl.textContent = warnMsg;
        this.warningEl.classList.remove('hidden');
        showToast(warnMsg, 'warn', 4500);
        if (this.activeTab !== 'general') {
          this.activeTab = 'general';
          this._syncTabHighlight();
        }
        this.renderTab();
        this.onSaved?.(res);
        return;
      }

      this.warningEl.textContent = '';
      this.warningEl.classList.add('hidden');
      if (res.hotkeyWarning) {
        showToast(res.hotkeyWarning, 'warn', 4000);
      } else {
        showToast('Settings saved', 'success');
      }

      this.close(false);
      this.onSaved?.(res);
    } catch (err) {
      showToast(`Failed to save settings: ${err.message}`, 'error', 4000);
    } finally {
      this.saveBtn.disabled = false;
    }
  }

  renderTab(visitedTabs = null) {
    if (!this.draft) return;
    switch (this.activeTab) {
      case 'general':
        this._renderGeneral();
        break;
      case 'search':
        this._renderSearch();
        break;
      case 'indexing':
        this._renderIndexing();
        break;
      case 'appearance':
        this._renderAppearance();
        break;
      case 'widget':
        this._renderWidget();
        break;
      case 'chips':
        this._renderChips();
        break;
      case 'backup':
        this._renderBackup();
        break;
      case 'about':
        this._renderAbout();
        break;
    }
    this.panelEl.scrollTop = 0;
    if (this.filterQuery) {
      this._applySearchFilter(visitedTabs || new Set());
    }
  }

  _applySearchFilter(visitedTabs = new Set()) {
    visitedTabs.add(this.activeTab);
    const q = this.filterQuery;
    const rows = this.panelEl.querySelectorAll('.setting-row, .setting-block, .elevation-card, .drive-check-card, .chip-editor-row, .widget-section-row, .pin-manager-row, .about-hero-card, .about-update-card, .about-license-card');
    if (!q) {
      rows.forEach((r) => r.classList.remove('hidden'));
      this.panelEl.querySelectorAll('.settings-section').forEach((s) => s.classList.remove('hidden'));
      this.panelEl.querySelector('.settings-search-empty')?.remove();
      return;
    }

    // Check if another tab has a better match when current tab has 0 matches
    const TAB_KEYWORDS = {
      general: 'hotkey shortcut enter double click hide focus startup suspend ntfs usn elevated admin task uac program files',
      search: 'fuzzy frecency ranking full path folders hidden system max results hover action open reveal copy terminal pinned recent',
      indexing: 'drives volume disk rebuild extra folders excluded paths node_modules git lazy metadata hydration',
      appearance: 'theme dark light backdrop acrylic frosted glass solid accent color opacity density font size icons chips hints',
      widget: 'desktop widget lock position size opacity glass reset pinned recent files searches drives sections',
      chips: 'filter chips category shortcut custom icon query',
      backup: 'export import json backup restore clear history frecency reset defaults',
      about: 'update updates version about check startup github release notes license mit webview2 bsd copyright portable',
    };

    let visibleCount = 0;
    rows.forEach((r) => {
      const match = r.textContent.toLowerCase().includes(q);
      r.classList.toggle('hidden', !match);
      if (match) visibleCount++;
    });

    if (visibleCount === 0) {
      for (const [tabId, kw] of Object.entries(TAB_KEYWORDS)) {
        if (tabId !== this.activeTab && !visitedTabs.has(tabId) && kw.includes(q)) {
          this._commitPendingInputs();
          this.activeTab = tabId;
          this._syncTabHighlight();
          this.renderTab(visitedTabs);
          return;
        }
      }
    }

    this.panelEl.querySelectorAll('.settings-section').forEach((sec) => {
      const hasVisibleChild = Array.from(
        sec.querySelectorAll('.setting-row, .setting-block, .elevation-card, .drive-check-card, .chip-editor-row, .widget-section-row, .pin-manager-row, .about-hero-card, .about-update-card, .about-license-card')
      ).some((el) => !el.classList.contains('hidden'));
      const headerMatch = (sec.querySelector('h3')?.textContent || '').toLowerCase().includes(q);
      if (headerMatch) {
        sec.classList.remove('hidden');
        sec.querySelectorAll('.hidden').forEach((el) => el.classList.remove('hidden'));
        visibleCount++;
      } else {
        sec.classList.toggle('hidden', !hasVisibleChild);
      }
    });

    let emptyEl = this.panelEl.querySelector('.settings-search-empty');
    if (visibleCount === 0) {
      if (!emptyEl) {
        emptyEl = document.createElement('div');
        emptyEl.className = 'settings-search-empty';
        this.panelEl.appendChild(emptyEl);
      }
      emptyEl.textContent = `No settings matching "${this.navSearchInput?.value || q}" in this tab.`;
    } else if (emptyEl) {
      emptyEl.remove();
    }
  }

  _renderGeneral() {
    const d = this.draft;
    const st = state.indexStatus || {};
    const elevBadge = state.isElevated
      ? `<span class="pill-badge pill-success">Elevated (Admin)</span>`
      : `<span class="pill-badge pill-neutral">Standard User</span>`;
    const taskBadge = state.elevatedTaskInstalled
      ? `<span class="pill-badge pill-success">No-UAC Task Installed</span>`
      : `<span class="pill-badge pill-neutral">No-UAC Task Not Installed</span>`;
    const engineBadge = st.usedNtfs
      ? `<span class="pill-badge pill-success">Direct NTFS USN</span>`
      : `<span class="pill-badge pill-neutral">Folder Crawler</span>`;
    const startupDesc = state.elevatedTaskInstalled
      ? 'No-UAC Elevated Task already launches Searcher at Windows logon (standard startup entry is skipped to avoid duplicates).'
      : 'Launch Searcher minimized to the system tray when signing in.';
    const canInstallTask = state.canInstallElevatedTask !== false;

    this.panelEl.innerHTML = `
      <div class="settings-section">
        <h3>Global Hotkey & Floating Search Bar</h3>
        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Activation Hotkey</div>
            <div class="setting-desc">Global shortcut to summon or dismiss the floating search bar from anywhere.</div>
          </div>
          <div class="setting-control hotkey-recorder-wrap">
            <button id="set-hotkey-btn" class="hotkey-box" type="button">${escapeHtml(d.hotkeyDisplay || 'Alt+Space')}</button>
            <button id="set-hotkey-reset" class="btn btn-sm btn-secondary" type="button">Reset</button>
          </div>
        </div>

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Default Enter Key Action</div>
            <div class="setting-desc">Action executed when pressing Enter on a result (Ctrl+Enter runs the other).</div>
          </div>
          <select id="set-enter-action" class="fluent-select">
            <option value="reveal" ${d.defaultEnterAction === 'reveal' ? 'selected' : ''}>Reveal in Explorer</option>
            <option value="open" ${d.defaultEnterAction === 'open' ? 'selected' : ''}>Open Item</option>
          </select>
        </div>

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Default Double-Click Action</div>
            <div class="setting-desc">Action executed when double-clicking a result row.</div>
          </div>
          <select id="set-dbl-action" class="fluent-select">
            <option value="open" ${d.defaultDoubleClickAction === 'open' ? 'selected' : ''}>Open Item</option>
            <option value="reveal" ${d.defaultDoubleClickAction === 'reveal' ? 'selected' : ''}>Reveal in Explorer</option>
          </select>
        </div>

        ${this._toggleRow('set-hide-after', 'Hide floating search bar after executing action', 'Automatically dismiss the floating search bar after opening or revealing an item.', d.hideAfterAction)}
        ${this._toggleRow('set-hide-blur', 'Hide floating search bar when losing focus', 'Dismiss the floating search bar when clicking outside.', d.hideOnBlurCompact)}
        ${this._toggleRow('set-run-startup', 'Run at Windows startup', startupDesc, d.runAtStartup)}
        ${this._toggleRow('set-auto-suspend', 'Auto-suspend WebView when hidden', 'Free browser renderer memory after hiding (~10 seconds for floating search bar, ~5 seconds for desktop widget).', d.autoSuspendWebView)}
      </div>

      <div class="settings-section">
        <h3>NTFS Direct Indexing & Elevation</h3>
        <div class="elevation-card">
          <div class="elevation-status-row">
            <span>Current Privilege: ${elevBadge}</span>
            <span>Scheduled Task: ${taskBadge}</span>
            <span>Active Engine: ${engineBadge}</span>
          </div>
          <p class="setting-desc">
            Direct NTFS USN Journal scanning reads hundreds of thousands of files in under a second when elevated.
            Installing the scheduled task lets Searcher start elevated with zero UAC prompts.
          </p>
          ${!state.elevatedTaskInstalled && !canInstallTask ? `
            <div class="elevation-requirement-note">
              For security, the No-UAC Elevated Task can only be installed when Searcher is placed in a protected folder such as <code>C:\\Program Files\\Searcher</code>. Portable copies outside Program Files can still use <strong>Relaunch Elevated Now</strong> or standard folder-crawler mode.
            </div>
          ` : ''}
          <div class="elevation-actions">
            ${state.elevatedTaskInstalled
              ? `<button id="set-remove-task" class="btn btn-sm btn-secondary" type="button">Remove No-UAC Task</button>`
              : `<button id="set-install-task" class="btn btn-sm btn-primary" type="button" ${!canInstallTask ? 'disabled title="Move Searcher to Program Files to install the No-UAC scheduled task"' : ''}>Install No-UAC Elevated Task</button>`}
            ${!state.isElevated
              ? `<button id="set-relaunch-elevated" class="btn btn-sm btn-secondary" type="button">Relaunch Elevated Now</button>`
              : ''}
          </div>
        </div>
      </div>
    `;

    // Bind Hotkey Recorder
    const hkBtn = document.getElementById('set-hotkey-btn');
    hkBtn.addEventListener('click', () => {
      this.recordingHotkey = true;
      hkBtn.textContent = 'Press shortcut keys...';
      hkBtn.classList.add('recording');
    });
    hkBtn.addEventListener('keydown', (e) => {
      if (!this.recordingHotkey) return;
      e.preventDefault();
      e.stopPropagation();
      if (e.key === 'Escape') {
        this.recordingHotkey = false;
        hkBtn.classList.remove('recording');
        hkBtn.textContent = d.hotkeyDisplay || 'Alt+Space';
        return;
      }
      const parsed = keyEventToWin32Hotkey(e);
      if (!parsed) return;
      if (parsed.invalid) {
        showToast(parsed.reason, 'warn');
        return;
      }
      d.hotkeyModifiers = parsed.hotkeyModifiers;
      d.hotkeyVk = parsed.hotkeyVk;
      d.hotkeyDisplay = parsed.hotkeyDisplay;
      this.recordingHotkey = false;
      hkBtn.classList.remove('recording');
      hkBtn.textContent = d.hotkeyDisplay;
      this._updateDirtyIndicator();
    });
    hkBtn.addEventListener('blur', () => {
      if (this.recordingHotkey) {
        this.recordingHotkey = false;
        hkBtn.classList.remove('recording');
        hkBtn.textContent = d.hotkeyDisplay || 'Alt+Space';
      }
    });

    document.getElementById('set-hotkey-reset').addEventListener('click', () => {
      d.hotkeyModifiers = 1;
      d.hotkeyVk = 0x20;
      d.hotkeyDisplay = 'Alt+Space';
      hkBtn.textContent = 'Alt+Space';
      this.recordingHotkey = false;
      hkBtn.classList.remove('recording');
      this._updateDirtyIndicator();
    });

    document.getElementById('set-enter-action').addEventListener('change', (e) => { d.defaultEnterAction = e.target.value; });
    document.getElementById('set-dbl-action').addEventListener('change', (e) => { d.defaultDoubleClickAction = e.target.value; });

    this._bindToggle('set-hide-after', (v) => { d.hideAfterAction = v; });
    this._bindToggle('set-hide-blur', (v) => { d.hideOnBlurCompact = v; });
    this._bindToggle('set-run-startup', (v) => { d.runAtStartup = v; });
    this._bindToggle('set-auto-suspend', (v) => { d.autoSuspendWebView = v; });

    document.getElementById('set-install-task')?.addEventListener('click', async () => {
      try {
        await this._persistDraftBeforeAction();
        await bridge.setupElevatedTask();
        state.elevatedTaskInstalled = true;
        showToast('No-UAC elevated task installed', 'success');
        this._renderGeneral();
      } catch (err) {
        showToast(`Task setup failed: ${err.message}`, 'error', 4000);
      }
    });

    document.getElementById('set-remove-task')?.addEventListener('click', async () => {
      try {
        await this._persistDraftBeforeAction();
        await bridge.removeElevatedTask();
        state.elevatedTaskInstalled = false;
        showToast('Elevated task removed', 'info');
        this._renderGeneral();
      } catch (err) {
        showToast(`Failed to remove task: ${err.message}`, 'error', 4000);
      }
    });

    document.getElementById('set-relaunch-elevated')?.addEventListener('click', async () => {
      try {
        await this._persistDraftBeforeAction();
        await bridge.relaunchElevated();
      } catch (err) {
        showToast(`Relaunch failed: ${err.message}`, 'error', 4000);
      }
    });
  }

  _renderSearch() {
    const d = this.draft;
    const ha = d.hoverActions || {};
    const curMax = Number(d.maxResults) || 500;
    const maxPresets = [100, 250, 500, 1000, 2500];
    if (!Array.isArray(d.pinnedFolders)) d.pinnedFolders = [];
    if (!Array.isArray(d.recentSearches)) d.recentSearches = [];

    this.panelEl.innerHTML = `
      <div class="settings-section">
        <h3>Matching & Ranking</h3>
        ${this._toggleRow('set-fuzzy', 'Enable fuzzy subsequence matching', 'Match abbreviated or slightly misspelled queries (e.g. "srch" -> "Searcher").', d.fuzzyEnabled)}
        ${this._toggleRow('set-frecency', 'Frecency ranking boost', 'Prioritize files and folders you open frequently and recently.', d.frecencyEnabled)}
        ${this._toggleRow('set-match-full', 'Match full path by default', 'Search across parent directory names even without typing a backslash.', d.matchFullPathByDefault)}
        ${this._toggleRow('set-folders-first', 'Sort folders before files', 'Boost matching folders ahead of files with similar relevance.', d.foldersFirst)}
        ${this._toggleRow('set-show-hidden', 'Show hidden files', 'Include files and folders marked with the Windows Hidden attribute.', d.showHiddenFiles)}
        ${this._toggleRow('set-show-system', 'Show system files', 'Include protected Windows system files in search results.', d.showSystemFiles)}

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Maximum Results Returned</div>
            <div class="setting-desc">Upper bound on ranked search results per query (50 – 5000).</div>
          </div>
          <div class="setting-control">
            <div class="preset-pills">
              ${maxPresets.map((n) => `
                <button class="preset-pill ${curMax === n ? 'active' : ''}" data-max-preset="${n}" type="button">${n}</button>
              `).join('')}
            </div>
            <input id="set-max-results" class="fluent-input num-input" type="number" min="50" max="5000" step="50" value="${curMax}" />
          </div>
        </div>
      </div>

      <div class="settings-section">
        <h3>Row Inline Quick Action Buttons</h3>
        <p class="setting-desc">Choose which quick action buttons appear on hovered or selected result rows in the floating search bar and widget.</p>
        ${this._toggleRow('set-ha-open', 'Open button', 'Show quick Open action on rows.', ha.open !== false)}
        ${this._toggleRow('set-ha-reveal', 'Reveal in Explorer button', 'Show quick Reveal action on rows.', ha.reveal !== false)}
        ${this._toggleRow('set-ha-copy', 'Copy Path button', 'Show quick Copy Path action on rows.', ha.copyPath !== false)}
        ${this._toggleRow('set-ha-term', 'Open Terminal button', 'Show quick Open Terminal Here action on rows.', !!ha.terminal)}
      </div>

      <div class="settings-section">
        <div class="section-header-inline">
          <div>
            <h3>Pinned Folders (${d.pinnedFolders.length})</h3>
            <p class="setting-desc">Quick-access folders shown in the floating search bar idle drawer and desktop widget.</p>
          </div>
          <button id="set-add-pin" class="btn btn-sm btn-secondary" type="button">+ Pin Folder...</button>
        </div>
        <div class="path-list">
          ${d.pinnedFolders.length === 0
            ? `<div class="muted-note">No pinned folders yet — click "+ Pin Folder..." or right-click any folder result to pin it.</div>`
            : d.pinnedFolders.map((pin, idx) => `
              <div class="pin-manager-row" data-pin-idx="${idx}">
                <input class="fluent-input pin-label-inp" type="text" value="${escapeHtml(pin.label || '')}" placeholder="Label" title="Display label" />
                <span class="path-item-text" title="${escapeHtml(pin.path)}">${escapeHtml(pin.path)}</span>
                <button class="btn btn-sm btn-ghost danger-text" data-remove-pin="${idx}" type="button">Unpin</button>
              </div>
            `).join('')}
        </div>

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Recent Search Queries (${d.recentSearches.length})</div>
            <div class="setting-desc">${d.recentSearches.length > 0 ? `Recent: ${escapeHtml(d.recentSearches.slice(0, 5).join(', '))}` : 'No recent search history stored.'}</div>
          </div>
          <button id="set-clear-recent-inline" class="btn btn-sm btn-secondary" type="button" ${d.recentSearches.length === 0 ? 'disabled' : ''}>Clear Recent Searches</button>
        </div>
      </div>
    `;

    this._bindToggle('set-fuzzy', (v) => { d.fuzzyEnabled = v; });
    this._bindToggle('set-frecency', (v) => { d.frecencyEnabled = v; });
    this._bindToggle('set-match-full', (v) => { d.matchFullPathByDefault = v; });
    this._bindToggle('set-folders-first', (v) => { d.foldersFirst = v; });
    this._bindToggle('set-show-hidden', (v) => { d.showHiddenFiles = v; });
    this._bindToggle('set-show-system', (v) => { d.showSystemFiles = v; });

    const maxResultsInp = document.getElementById('set-max-results');
    const syncPresetHighlight = (val) => {
      this.panelEl.querySelectorAll('[data-max-preset]').forEach((btn) => {
        btn.classList.toggle('active', Number(btn.dataset.maxPreset) === val);
      });
    };
    this.panelEl.querySelectorAll('[data-max-preset]').forEach((btn) => {
      btn.addEventListener('click', () => {
        const val = Number(btn.dataset.maxPreset);
        d.maxResults = val;
        maxResultsInp.value = String(val);
        syncPresetHighlight(val);
        this._updateDirtyIndicator();
      });
    });
    maxResultsInp.addEventListener('input', (e) => {
      const parsed = parseInt(e.target.value, 10);
      if (Number.isFinite(parsed) && parsed >= 50 && parsed <= 5000) {
        d.maxResults = parsed;
        syncPresetHighlight(parsed);
      }
    });
    maxResultsInp.addEventListener('change', (e) => {
      const val = Math.max(50, Math.min(5000, parseInt(e.target.value, 10) || 500));
      d.maxResults = val;
      e.target.value = String(val);
      syncPresetHighlight(val);
    });

    this._bindToggle('set-ha-open', (v) => { d.hoverActions.open = v; });
    this._bindToggle('set-ha-reveal', (v) => { d.hoverActions.reveal = v; });
    this._bindToggle('set-ha-copy', (v) => { d.hoverActions.copyPath = v; });
    this._bindToggle('set-ha-term', (v) => { d.hoverActions.terminal = v; });

    document.getElementById('set-add-pin').addEventListener('click', async () => {
      try {
        const res = await bridge.pickFolder('Select Folder to Pin');
        if (res?.path) {
          const norm = res.path.toLowerCase();
          if (!d.pinnedFolders.some((p) => (p.path || '').toLowerCase() === norm)) {
            const leaf = res.path.split(/[\\/]/).filter(Boolean).pop() || res.path;
            d.pinnedFolders.push({ path: res.path, label: leaf });
            this._renderSearch();
            this._updateDirtyIndicator();
          }
        }
      } catch (err) {
        showToast(`Folder picker error: ${err.message}`, 'error');
      }
    });

    this.panelEl.querySelectorAll('.pin-manager-row').forEach((row) => {
      const idx = Number(row.dataset.pinIdx);
      const pin = d.pinnedFolders[idx];
      if (!pin) return;
      row.querySelector('.pin-label-inp').addEventListener('input', (e) => {
        pin.label = e.target.value;
      });
    });

    this.panelEl.querySelectorAll('[data-remove-pin]').forEach((btn) => {
      btn.addEventListener('click', () => {
        d.pinnedFolders.splice(Number(btn.dataset.removePin), 1);
        this._renderSearch();
        this._updateDirtyIndicator();
      });
    });

    document.getElementById('set-clear-recent-inline').addEventListener('click', () => {
      d.recentSearches = [];
      this._renderSearch();
      this._updateDirtyIndicator();
      showToast('Cleared recent searches in draft (click Save Changes to persist)', 'info');
    });
  }

  _renderIndexing() {
    const d = this.draft;
    const configuredDrives = Array.isArray(d.indexedDrives) ? d.indexedDrives : [];
    const isAutoAll = configuredDrives.length === 0;
    const driveSet = new Set(configuredDrives.map((x) => String(x).toUpperCase()));
    const driveMap = new Map();
    for (const dr of state.detectedDrives || []) {
      const key = typeof dr === 'string' ? dr : (dr.letter || dr.path || dr.root || '');
      if (!key) continue;
      const obj = typeof dr === 'object' && dr ? dr : {};
      driveMap.set(key.toUpperCase(), {
        value: key,
        label: obj.label || 'Local Disk',
        fsType: obj.fsType || 'NTFS',
        totalBytes: Number(obj.totalBytes || 0),
        freeBytes: Number(obj.freeBytes || 0),
      });
    }
    for (const savedDr of configuredDrives) {
      if (savedDr && !driveMap.has(String(savedDr).toUpperCase())) {
        driveMap.set(String(savedDr).toUpperCase(), {
          value: savedDr,
          label: 'Volume',
          fsType: '',
          totalBytes: 0,
          freeBytes: 0,
        });
      }
    }
    const allDrives = Array.from(driveMap.values());

    const drivesHtml = allDrives.length
      ? allDrives.map((drive, i) => {
          const checked = isAutoAll || driveSet.has(drive.value.toUpperCase());
          const total = drive.totalBytes;
          const free = drive.freeBytes;
          const usedPct = total > 0 ? Math.max(0, Math.min(100, Math.round(((total - free) / total) * 100))) : 0;
          const barClass = usedPct >= 92 ? 'crit' : (usedPct >= 80 ? 'warn' : '');
          const spaceText = total > 0 ? `${formatBytes(free)} free of ${formatBytes(total)}` : 'Fixed Volume';
          return `
            <label class="drive-check-card ${checked ? 'checked' : ''}">
              <div class="drive-card-top">
                <span class="drive-card-title">
                  <input type="checkbox" class="set-drive-cb" data-drive="${escapeHtml(drive.value)}" id="drive-cb-${i}" ${checked ? 'checked' : ''} />
                  <span>💾 ${escapeHtml(drive.value)} (${escapeHtml(drive.label)})</span>
                </span>
                ${drive.fsType ? `<span class="pill-badge pill-neutral">${escapeHtml(drive.fsType)}</span>` : ''}
              </div>
              <div class="drive-card-meta">
                <span>${escapeHtml(spaceText)}</span>
                ${total > 0 ? `<span>${usedPct}% used</span>` : ''}
              </div>
              ${total > 0 ? `
                <div class="drive-bar-track">
                  <div class="drive-bar-fill ${barClass}" style="width:${usedPct}%"></div>
                </div>
              ` : ''}
            </label>
          `;
        }).join('')
      : `<div class="muted-note">No fixed drives detected yet.</div>`;

    const drivesHeadingLabel = isAutoAll
      ? `All ${allDrives.length} detected`
      : `${configuredDrives.length} selected`;

    this.panelEl.innerHTML = `
      <div class="settings-section">
        <div class="section-header-inline">
          <div>
            <h3 id="set-indexed-drives-heading">Indexed Drives (${escapeHtml(drivesHeadingLabel)})</h3>
            <p class="setting-desc">Select drives to index automatically. Empty selection defaults to all detected local drives.</p>
          </div>
          <button id="set-rebuild-index" class="btn btn-sm btn-primary" type="button">Save &amp; Rebuild Index</button>
        </div>
        <div class="drives-grid">${drivesHtml}</div>
      </div>

      <div class="settings-section">
        <div class="section-header-inline">
          <div>
            <h3>Extra Indexed Folders (${(d.extraFolders || []).length})</h3>
            <p class="setting-desc">Additional folders (including network or OneDrive paths) watched for changes.</p>
          </div>
          <button id="set-add-extra" class="btn btn-sm btn-secondary" type="button">+ Add Folder...</button>
        </div>
        <div id="set-extra-list" class="path-list">${this._renderPathList(d.extraFolders, 'extra')}</div>
      </div>

      <div class="settings-section">
        <div class="section-header-inline">
          <div>
            <h3>Excluded Paths (${(d.excludedPaths || []).length})</h3>
            <p class="setting-desc">Folder paths completely skipped during indexing.</p>
          </div>
          <button id="set-add-excluded" class="btn btn-sm btn-secondary" type="button">+ Exclude Folder...</button>
        </div>
        <div id="set-excluded-list" class="path-list">${this._renderPathList(d.excludedPaths, 'excluded')}</div>
      </div>

      <div class="settings-section">
        <h3>Excluded Folder Names & Optimization</h3>
        ${this._toggleRow('set-excl-nm', 'Exclude node_modules directories', 'Skip JavaScript dependency trees for faster searches.', d.excludeNodeModules)}
        ${this._toggleRow('set-excl-git', 'Exclude .git directories', 'Skip internal Git repository metadata folders.', d.excludeGitDirs)}
        ${this._toggleRow('set-lazy-meta', 'Lazy metadata loading on NTFS', 'Hydrate file sizes and dates lazily for visible rows for sub-second startup.', d.lazyMetadataInNtfs)}
        ${this._toggleRow('set-bg-meta', 'Background metadata hydration', 'Gradually populate missing sizes and timestamps while idle.', d.backgroundMetadataHydration)}

        <div class="setting-block">
          <div class="section-header-inline">
            <div class="setting-label">Excluded Directory Names (${(d.excludedDirNames || []).length})</div>
            <button id="set-dirname-restore" class="btn btn-sm btn-ghost" type="button">Restore Defaults</button>
          </div>
          <div class="tag-input-row">
            <input id="set-dirname-input" class="fluent-input" type="text" placeholder="Add directory name (e.g. build, dist, .venv)" />
            <button id="set-dirname-add" class="btn btn-sm btn-secondary" type="button">Add</button>
          </div>
          <div id="set-dirnames-tags" class="tags-wrap">
            ${(d.excludedDirNames || []).map((name, idx) => `
              <span class="tag-pill">
                <span>${escapeHtml(name)}</span>
                <button class="tag-remove" data-remove-dirname="${idx}" type="button" title="Remove">×</button>
              </span>
            `).join('')}
          </div>
        </div>
      </div>
    `;

    const drivesHeadingEl = document.getElementById('set-indexed-drives-heading');
    this.panelEl.querySelectorAll('.set-drive-cb').forEach((cb) => {
      cb.addEventListener('change', () => {
        cb.closest('.drive-check-card')?.classList.toggle('checked', cb.checked);
        const chosen = [];
        this.panelEl.querySelectorAll('.set-drive-cb:checked').forEach((el) => chosen.push(el.dataset.drive));
        d.indexedDrives = chosen;
        if (drivesHeadingEl) {
          drivesHeadingEl.textContent = chosen.length === 0
            ? `Indexed Drives (All ${allDrives.length} detected)`
            : `Indexed Drives (${chosen.length} selected)`;
        }
        this._updateDirtyIndicator();
      });
    });

    document.getElementById('set-rebuild-index').addEventListener('click', async () => {
      try {
        await this._persistDraftBeforeAction();
        await bridge.rebuildIndex();
        showToast('Rebuilding index...', 'info');
      } catch (err) {
        showToast(`Rebuild failed: ${err.message}`, 'error');
      }
    });

    document.getElementById('set-add-extra').addEventListener('click', async () => {
      try {
        const res = await bridge.pickFolder('Select Extra Folder to Index');
        if (res?.path && !d.extraFolders.includes(res.path)) {
          d.extraFolders.push(res.path);
          this._renderIndexing();
          this._updateDirtyIndicator();
        }
      } catch (err) {
        showToast(`Folder picker error: ${err.message}`, 'error');
      }
    });

    document.getElementById('set-add-excluded').addEventListener('click', async () => {
      try {
        const res = await bridge.pickFolder('Select Folder to Exclude');
        if (res?.path && !d.excludedPaths.includes(res.path)) {
          d.excludedPaths.push(res.path);
          this._renderIndexing();
          this._updateDirtyIndicator();
        }
      } catch (err) {
        showToast(`Folder picker error: ${err.message}`, 'error');
      }
    });

    this.panelEl.querySelectorAll('[data-remove-path]').forEach((btn) => {
      btn.addEventListener('click', () => {
        const [kind, idxStr] = btn.dataset.removePath.split(':');
        const idx = Number(idxStr);
        if (kind === 'extra') d.extraFolders.splice(idx, 1);
        if (kind === 'excluded') d.excludedPaths.splice(idx, 1);
        this._renderIndexing();
        this._updateDirtyIndicator();
      });
    });

    const addDirName = () => {
      const inp = document.getElementById('set-dirname-input');
      const val = inp.value.trim();
      if (!val) return;
      if (!d.excludedDirNames.includes(val)) {
        d.excludedDirNames.push(val);
      }
      this._renderIndexing();
      this._updateDirtyIndicator();
    };

    document.getElementById('set-dirname-add').addEventListener('click', addDirName);
    document.getElementById('set-dirname-restore').addEventListener('click', () => {
      d.excludedDirNames = [...createDefaultSettings().excludedDirNames];
      this._renderIndexing();
      this._updateDirtyIndicator();
    });
    document.getElementById('set-dirname-input').addEventListener('keydown', (e) => {
      if (e.key === 'Enter') {
        e.preventDefault();
        addDirName();
        this._updateDirtyIndicator();
      }
    });

    this.panelEl.querySelectorAll('[data-remove-dirname]').forEach((btn) => {
      btn.addEventListener('click', () => {
        d.excludedDirNames.splice(Number(btn.dataset.removeDirname), 1);
        this._renderIndexing();
        this._updateDirtyIndicator();
      });
    });

    this._bindToggle('set-excl-nm', (v) => { d.excludeNodeModules = v; });
    this._bindToggle('set-excl-git', (v) => { d.excludeGitDirs = v; });
    this._bindToggle('set-lazy-meta', (v) => { d.lazyMetadataInNtfs = v; });
    this._bindToggle('set-bg-meta', (v) => { d.backgroundMetadataHydration = v; });
  }

  _renderPathList(arr, kind) {
    if (!arr || arr.length === 0) {
      return `<div class="muted-note">None configured.</div>`;
    }
    return arr
      .map((p, idx) => `
        <div class="path-item">
          <span class="path-item-text" title="${escapeHtml(p)}">${escapeHtml(p)}</span>
          <button class="btn btn-sm btn-ghost" data-remove-path="${kind}:${idx}" type="button">Remove</button>
        </div>
      `)
      .join('');
  }

  _renderAppearance() {
    const d = this.draft;
    let opPct = Number(d.opacity);
    if (Number.isNaN(opPct)) opPct = 0.92;
    if (opPct <= 1) opPct = Math.round(opPct * 100);

    this.panelEl.innerHTML = `
      <div class="settings-section">
        <h3>Theme & Material</h3>
        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Color Theme</div>
            <div class="setting-desc">Follow Windows dark/light preference or force a specific mode.</div>
          </div>
          <select id="set-theme" class="fluent-select">
            <option value="system" ${d.theme === 'system' ? 'selected' : ''}>Match Windows System</option>
            <option value="dark" ${d.theme === 'dark' ? 'selected' : ''}>Dark</option>
            <option value="light" ${d.theme === 'light' ? 'selected' : ''}>Light</option>
          </select>
        </div>

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Floating Search Bar Backdrop</div>
            <div class="setting-desc">Use blurred frosted Acrylic glass matching the desktop widget or an opaque solid surface.</div>
          </div>
          <select id="set-backdrop" class="fluent-select">
            <option value="acrylic" ${d.backdrop !== 'solid' ? 'selected' : ''}>Frosted Glass (Acrylic)</option>
            <option value="solid" ${d.backdrop === 'solid' ? 'selected' : ''}>Solid</option>
          </select>
        </div>

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Accent Color (<span id="set-accent-hex" class="mono">${escapeHtml((d.accentColor || '#0078D4').toUpperCase())}</span>)</div>
            <div class="setting-desc">Pick a preset or custom accent color for highlights and focus rings.</div>
          </div>
          <div class="accent-picker-wrap">
            ${ACCENT_PRESETS.map((p) => `
              <button
                class="accent-swatch ${(d.accentColor || '').toLowerCase() === p.hex.toLowerCase() ? 'active' : ''}"
                data-accent="${p.hex}"
                type="button"
                title="${p.name} (${p.hex})"
                style="background:${p.hex}"
              ></button>
            `).join('')}
            <input id="set-accent-custom" class="accent-color-input" type="color" value="${escapeHtml(d.accentColor || '#0078D4')}" title="Custom accent color" />
          </div>
        </div>

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Floating Search Bar Opacity (${opPct}%)</div>
            <div class="setting-desc">Adjust the glass tint opacity over the frosted Acrylic blur.</div>
          </div>
          <input id="set-opacity" class="fluent-range" type="range" min="60" max="100" step="1" value="${opPct}" />
        </div>

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Row Density</div>
            <div class="setting-desc">Control vertical spacing in search result lists.</div>
          </div>
          <select id="set-density" class="fluent-select">
            <option value="compact" ${d.rowDensity === 'compact' ? 'selected' : ''}>Compact</option>
            <option value="comfortable" ${d.rowDensity === 'comfortable' ? 'selected' : ''}>Comfortable</option>
            <option value="spacious" ${d.rowDensity === 'spacious' ? 'selected' : ''}>Spacious</option>
          </select>
        </div>

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Font Size (${Number(d.fontSize) || 13}px)</div>
            <div class="setting-desc">Base UI font size across the floating search bar and desktop widget.</div>
          </div>
          <input id="set-fontsize" class="fluent-range" type="range" min="11" max="18" step="1" value="${Number(d.fontSize) || 13}" />
        </div>
      </div>

      <div class="settings-section">
        <h3>Floating Search Bar Elements</h3>
        ${this._toggleRow('set-show-icons', 'Show native Windows file icons', 'Display shell file and folder icons next to results.', d.showIcons)}
        ${this._toggleRow('set-show-chips', 'Show filter chips strip', 'Display quick category filter pills below the search bar when toggled or active.', d.showFilterChips)}
        ${this._toggleRow('set-show-pins', 'Show pinned folders & recent searches drawer', 'Display pinned folders and search history when the floating search bar is opened.', d.showPinnedAndRecent)}
        ${this._toggleRow('set-show-hints', 'Show keyboard shortcut hints in footer', 'Display quick keybinding reminders along the bottom bar.', d.showShortcutHints)}
      </div>
    `;

    const applyPreview = () => applyThemeAndAppearance(d);
    const hexEl = document.getElementById('set-accent-hex');

    document.getElementById('set-theme').addEventListener('change', (e) => { d.theme = e.target.value; applyPreview(); });
    document.getElementById('set-backdrop').addEventListener('change', (e) => { d.backdrop = e.target.value; applyPreview(); });
    document.getElementById('set-density').addEventListener('change', (e) => { d.rowDensity = e.target.value; applyPreview(); });

    this.panelEl.querySelectorAll('.accent-swatch').forEach((sw) => {
      sw.addEventListener('click', () => {
        d.accentColor = sw.dataset.accent;
        document.getElementById('set-accent-custom').value = d.accentColor;
        if (hexEl) hexEl.textContent = d.accentColor.toUpperCase();
        this.panelEl.querySelectorAll('.accent-swatch').forEach((x) => x.classList.toggle('active', x === sw));
        applyPreview();
        this._updateDirtyIndicator();
      });
    });

    document.getElementById('set-accent-custom').addEventListener('input', (e) => {
      d.accentColor = e.target.value;
      if (hexEl) hexEl.textContent = d.accentColor.toUpperCase();
      this.panelEl.querySelectorAll('.accent-swatch').forEach((x) => x.classList.remove('active'));
      applyPreview();
    });

    document.getElementById('set-opacity').addEventListener('input', (e) => {
      const pct = Number(e.target.value);
      d.opacity = Number((pct / 100).toFixed(2));
      e.target.closest('.setting-row').querySelector('.setting-label').textContent = `Floating Search Bar Opacity (${pct}%)`;
      applyPreview();
    });

    document.getElementById('set-fontsize').addEventListener('input', (e) => {
      const px = Number(e.target.value);
      d.fontSize = px;
      e.target.closest('.setting-row').querySelector('.setting-label').textContent = `Font Size (${px}px)`;
      applyPreview();
    });

    this._bindToggle('set-show-icons', (v) => { d.showIcons = v; });
    this._bindToggle('set-show-chips', (v) => { d.showFilterChips = v; });
    this._bindToggle('set-show-pins', (v) => { d.showPinnedAndRecent = v; });
    this._bindToggle('set-show-hints', (v) => { d.showShortcutHints = v; });
  }

  _renderWidget() {
    const d = this.draft;
    if (!d.widget || typeof d.widget !== 'object') {
      d.widget = createDefaultSettings().widget;
    }
    const w = d.widget;
    w.sectionOrder = normalizeWidgetSectionOrder(w.sectionOrder);
    if (!w.sectionVisible) w.sectionVisible = createDefaultSettings().widget.sectionVisible;

    let opPct = Number(w.opacity);
    if (Number.isNaN(opPct)) opPct = 0.85;
    if (opPct <= 1) opPct = Math.round(opPct * 100);
    opPct = Math.max(30, Math.min(100, opPct));

    const labelMap = new Map(WIDGET_SECTION_META.map((m) => [m.id, m.label]));
    const bounds = w.bounds || { x: -1, y: -1, width: 360, height: 480 };
    const posText = (bounds.x === -1 || bounds.y === -1)
      ? 'Top-Right (Default)'
      : `${bounds.x}, ${bounds.y}`;
    const sizeText = `${bounds.width || 360} × ${bounds.height || 480} DIP`;

    this.panelEl.innerHTML = `
      <div class="settings-section">
        <h3>Desktop Widget Status & Quick Controls</h3>
        <div class="widget-preview-banner">
          <div class="widget-preview-meta">
            <div class="widget-preview-title">Searcher Desktop Widget (${w.enabled !== false ? 'Active on Desktop' : 'Hidden'})</div>
            <div class="widget-preview-sub">Size: <span id="widget-banner-size" class="mono">${escapeHtml(sizeText)}</span> · Position: <span id="widget-banner-pos" class="mono">${escapeHtml(posText)}</span> · Glass: <span id="widget-banner-op" class="mono">${opPct}%</span></div>
          </div>
          <div class="widget-preview-actions">
            <button id="set-widget-reset-pos" class="btn btn-sm btn-secondary" type="button">Reset Position &amp; Size</button>
          </div>
        </div>

        ${this._toggleRow('set-widget-enabled', 'Enable Desktop Widget', 'Show the persistent Searcher widget above the wallpaper and below app windows.', w.enabled !== false)}
        ${this._toggleRow('set-widget-locked', 'Lock widget position & size', 'Disable dragging and edge resizing while keeping buttons and search active.', !!w.locked)}

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Widget Frosted Glass Opacity (${opPct}%)</div>
            <div class="setting-desc">Adjust the background tint opacity over the acrylic desktop blur (live preview on desktop).</div>
          </div>
          <div class="setting-control" style="display:flex;align-items:center;gap:8px">
            <div class="preset-pills">
              ${[55, 70, 80, 90].map((p) => `
                <button class="preset-pill ${opPct === p ? 'active' : ''}" data-wop-preset="${p}" type="button">${p}%</button>
              `).join('')}
            </div>
            <input id="set-widget-opacity" class="fluent-range" type="range" min="30" max="100" step="1" value="${opPct}" />
          </div>
        </div>
      </div>

      <div class="settings-section">
        <h3>Idle Panel Sections</h3>
        <p class="setting-desc">Toggle sections shown when the widget search bar is empty, or drag rows to reorder them.</p>
        <div id="set-widget-sections" class="widget-sections-list">
          ${w.sectionOrder.map((secId, idx) => `
            <div class="widget-section-row" draggable="true" data-sec-id="${escapeHtml(secId)}" data-sec-idx="${idx}">
              <span class="widget-sec-grip" title="Drag to reorder">⋮⋮</span>
              <label class="switch small-switch" title="Show/Hide Section">
                <input type="checkbox" class="widget-sec-vis-cb" data-sec-id="${escapeHtml(secId)}" ${w.sectionVisible[secId] !== false ? 'checked' : ''} />
                <span class="slider"></span>
              </label>
              <span class="widget-sec-label">${escapeHtml(labelMap.get(secId) || secId)}</span>
              <div class="chip-order-btns">
                <button class="btn btn-sm btn-ghost widget-sec-up" type="button" ${idx === 0 ? 'disabled' : ''} title="Move Up">↑</button>
                <button class="btn btn-sm btn-ghost widget-sec-down" type="button" ${idx === w.sectionOrder.length - 1 ? 'disabled' : ''} title="Move Down">↓</button>
              </div>
            </div>
          `).join('')}
        </div>
      </div>
    `;

    const pushLiveWidgetPreview = () => {
      this.widgetLivePreviewDirty = true;
      applyThemeAndAppearance(d);
      bridge.widgetControl({ op: 'saveWidgetState', widget: w }).catch(() => {});
    };

    this._bindToggle('set-widget-enabled', (v) => {
      w.enabled = v;
      this.widgetLivePreviewDirty = true;
      bridge.widgetControl({ op: v ? 'show' : 'hide' }).catch(() => {});
      const titleEl = this.panelEl.querySelector('.widget-preview-title');
      if (titleEl) {
        titleEl.textContent = `Searcher Desktop Widget (${v ? 'Active on Desktop' : 'Hidden'})`;
      }
    });
    this._bindToggle('set-widget-locked', (v) => {
      w.locked = v;
      pushLiveWidgetPreview();
    });

    const wOpInput = document.getElementById('set-widget-opacity');
    const bannerOp = document.getElementById('widget-banner-op');
    const syncWopPresets = (pct) => {
      this.panelEl.querySelectorAll('[data-wop-preset]').forEach((btn) => {
        btn.classList.toggle('active', Number(btn.dataset.wopPreset) === pct);
      });
    };

    this.panelEl.querySelectorAll('[data-wop-preset]').forEach((btn) => {
      btn.addEventListener('click', () => {
        const pct = Number(btn.dataset.wopPreset);
        w.opacity = Number((pct / 100).toFixed(2));
        wOpInput.value = String(pct);
        wOpInput.closest('.setting-row').querySelector('.setting-label').textContent =
          `Widget Frosted Glass Opacity (${pct}%)`;
        if (bannerOp) bannerOp.textContent = `${pct}%`;
        syncWopPresets(pct);
        pushLiveWidgetPreview();
        this._updateDirtyIndicator();
      });
    });

    wOpInput.addEventListener('input', (e) => {
      const pct = Number(e.target.value);
      w.opacity = Number((pct / 100).toFixed(2));
      e.target.closest('.setting-row').querySelector('.setting-label').textContent =
        `Widget Frosted Glass Opacity (${pct}%)`;
      if (bannerOp) bannerOp.textContent = `${pct}%`;
      syncWopPresets(pct);
      pushLiveWidgetPreview();
    });

    document.getElementById('set-widget-reset-pos').addEventListener('click', async () => {
      try {
        const res = await bridge.widgetControl({ op: 'resetPosition' });
        const nextBounds = res?.settings?.widget?.bounds
          ? { ...res.settings.widget.bounds }
          : { x: -1, y: -1, width: 360, height: 480 };
        w.bounds = { ...nextBounds };
        w.locked = false;
        if (state.settings?.widget) {
          state.settings.widget.bounds = { ...nextBounds };
          state.settings.widget.locked = false;
        }
        const lockEl = document.getElementById('set-widget-locked');
        if (lockEl) lockEl.checked = false;
        const sizeEl = document.getElementById('widget-banner-size');
        const posEl = document.getElementById('widget-banner-pos');
        if (sizeEl) sizeEl.textContent = `${nextBounds.width || 360} × ${nextBounds.height || 480} DIP`;
        if (posEl) {
          posEl.textContent = (nextBounds.x === -1 || nextBounds.y === -1)
            ? 'Top-Right (Default)'
            : `${nextBounds.x}, ${nextBounds.y}`;
        }
        if (this.initialWidgetSnapshot) {
          this.initialWidgetSnapshot.bounds = { ...nextBounds };
        }
        showToast('Widget position reset to top-right', 'success');
      } catch (err) {
        showToast(`Failed to reset widget: ${err.message}`, 'error');
      }
    });

    let dragFromIdx = -1;
    const rows = this.panelEl.querySelectorAll('.widget-section-row');
    rows.forEach((row) => {
      const idx = Number(row.dataset.secIdx);
      const secId = row.dataset.secId;

      row.querySelector('.widget-sec-vis-cb').addEventListener('change', (e) => {
        w.sectionVisible[secId] = e.target.checked;
        pushLiveWidgetPreview();
      });

      row.querySelector('.widget-sec-up').addEventListener('click', () => {
        if (idx <= 0) return;
        [w.sectionOrder[idx - 1], w.sectionOrder[idx]] = [w.sectionOrder[idx], w.sectionOrder[idx - 1]];
        pushLiveWidgetPreview();
        this._renderWidget();
        this._updateDirtyIndicator();
      });

      row.querySelector('.widget-sec-down').addEventListener('click', () => {
        if (idx >= w.sectionOrder.length - 1) return;
        [w.sectionOrder[idx], w.sectionOrder[idx + 1]] = [w.sectionOrder[idx + 1], w.sectionOrder[idx]];
        pushLiveWidgetPreview();
        this._renderWidget();
        this._updateDirtyIndicator();
      });

      row.addEventListener('dragstart', (e) => {
        dragFromIdx = idx;
        row.classList.add('dragging');
        if (e.dataTransfer) {
          e.dataTransfer.effectAllowed = 'move';
          e.dataTransfer.setData('text/plain', secId);
        }
      });

      row.addEventListener('dragover', (e) => {
        e.preventDefault();
        if (dragFromIdx !== -1 && dragFromIdx !== idx) {
          row.classList.add('drag-over');
        }
      });

      row.addEventListener('dragleave', () => {
        row.classList.remove('drag-over');
      });

      row.addEventListener('drop', (e) => {
        e.preventDefault();
        row.classList.remove('drag-over');
        if (dragFromIdx === -1 || dragFromIdx === idx) return;
        const [moved] = w.sectionOrder.splice(dragFromIdx, 1);
        w.sectionOrder.splice(idx, 0, moved);
        dragFromIdx = -1;
        pushLiveWidgetPreview();
        this._renderWidget();
        this._updateDirtyIndicator();
      });

      row.addEventListener('dragend', () => {
        dragFromIdx = -1;
        rows.forEach((r) => r.classList.remove('dragging', 'drag-over'));
      });
    });
  }

  _renderChips() {
    const d = this.draft;
    const chips = d.filterChips || [];
    let enabledCounter = 0;

    this.panelEl.innerHTML = `
      <div class="settings-section">
        <div class="section-header-inline">
          <div>
            <h3>Filter Chips</h3>
            <p class="setting-desc">Customize, toggle, reorder, or create your own quick filter chips (first 9 enabled chips bind to Ctrl+1..Ctrl+9).</p>
          </div>
          <div class="chip-order-btns" style="gap:6px">
            <button id="set-reset-chips" class="btn btn-sm btn-secondary" type="button">Restore Defaults</button>
            <button id="set-add-chip" class="btn btn-sm btn-primary" type="button">+ Add Custom Chip</button>
          </div>
        </div>

        <div class="chips-editor-list">
          ${chips.map((chip, idx) => {
            const isEnabled = chip.enabled !== false;
            const shortcutIdx = isEnabled ? ++enabledCounter : 0;
            const shortcutLabel = shortcutIdx >= 1 && shortcutIdx <= 9 ? `Ctrl+${shortcutIdx}` : '—';
            const previewIcon = getChipIconSvg(chip.icon) || '🏷️';
            return `
              <div class="chip-editor-row" data-chip-idx="${idx}">
                <label class="switch small-switch" title="${chip.id === 'all' ? 'Default All chip cannot be disabled' : 'Enable/Disable'}">
                  <input type="checkbox" class="chip-enabled-cb" ${isEnabled ? 'checked' : ''} ${chip.id === 'all' ? 'disabled' : ''} />
                  <span class="slider"></span>
                </label>
                <span class="chip-preview-badge" title="Icon Preview">${previewIcon}</span>
                <input class="fluent-input chip-icon-inp" type="text" maxlength="16" value="${escapeHtml(chip.icon || '')}" placeholder="🔖" title="Built-in icon name (apps, folder, doc, image, video, audio, code, archive) or Emoji" />
                <input class="fluent-input chip-label-inp" type="text" value="${escapeHtml(chip.label || '')}" placeholder="Label" title="Chip Label" />
                <input class="fluent-input chip-query-inp mono" type="text" value="${escapeHtml(chip.query || '')}" placeholder="Query (e.g. ext:rs;toml)" title="Filter Query" />
                <span class="chip-shortcut-badge" title="Keyboard shortcut">${shortcutLabel}</span>
                <div class="chip-order-btns">
                  <button class="btn btn-sm btn-ghost chip-up-btn" type="button" ${idx === 0 ? 'disabled' : ''} title="Move Up">↑</button>
                  <button class="btn btn-sm btn-ghost chip-down-btn" type="button" ${idx === chips.length - 1 ? 'disabled' : ''} title="Move Down">↓</button>
                  <button class="btn btn-sm btn-ghost danger-text chip-del-btn" type="button" ${chip.id === 'all' ? 'disabled' : ''} title="Delete Chip">✕</button>
                </div>
              </div>
            `;
          }).join('')}
        </div>
      </div>
    `;

    this.panelEl.querySelectorAll('.chip-editor-row').forEach((row) => {
      const idx = Number(row.dataset.chipIdx);
      const chip = chips[idx];
      const previewEl = row.querySelector('.chip-preview-badge');

      row.querySelector('.chip-enabled-cb').addEventListener('change', (e) => {
        if (chip.id === 'all') {
          e.target.checked = true;
          chip.enabled = true;
          return;
        }
        chip.enabled = e.target.checked;
        this._renderChips();
        this._updateDirtyIndicator();
      });
      row.querySelector('.chip-icon-inp').addEventListener('input', (e) => {
        chip.icon = e.target.value;
        if (previewEl) previewEl.innerHTML = getChipIconSvg(chip.icon) || '🏷️';
      });
      row.querySelector('.chip-label-inp').addEventListener('input', (e) => { chip.label = e.target.value; });
      row.querySelector('.chip-query-inp').addEventListener('input', (e) => { chip.query = e.target.value; });

      row.querySelector('.chip-up-btn').addEventListener('click', () => {
        if (idx <= 0) return;
        [chips[idx - 1], chips[idx]] = [chips[idx], chips[idx - 1]];
        this._renderChips();
        this._updateDirtyIndicator();
      });
      row.querySelector('.chip-down-btn').addEventListener('click', () => {
        if (idx >= chips.length - 1) return;
        [chips[idx], chips[idx + 1]] = [chips[idx + 1], chips[idx]];
        this._renderChips();
        this._updateDirtyIndicator();
      });
      row.querySelector('.chip-del-btn').addEventListener('click', () => {
        if (chip.id === 'all') return;
        chips.splice(idx, 1);
        this._renderChips();
        this._updateDirtyIndicator();
      });
    });

    document.getElementById('set-reset-chips').addEventListener('click', () => {
      d.filterChips = DEFAULT_FILTER_CHIPS.map((c) => ({ ...c }));
      this._renderChips();
      this._updateDirtyIndicator();
    });

    document.getElementById('set-add-chip').addEventListener('click', () => {
      chips.push({
        id: `custom_${Date.now()}`,
        label: 'Custom',
        icon: '🏷️',
        query: 'ext:txt;log',
        enabled: true,
      });
      this._renderChips();
      this._updateDirtyIndicator();
    });
  }

  _renderBackup() {
    this.panelEl.innerHTML = `
      <div class="settings-section">
        <h3>Export & Import Settings</h3>
        <p class="setting-desc">Back up your preferences, custom filter chips, and exclusions as JSON, or import from a file.</p>
        <div class="backup-actions-row">
          <button id="set-export-btn" class="btn btn-sm btn-secondary" type="button">Export Current Settings</button>
          <button id="set-copy-json-btn" class="btn btn-sm btn-secondary" type="button">Copy JSON</button>
          <button id="set-download-json-btn" class="btn btn-sm btn-secondary" type="button">Download .json</button>
          <label class="btn btn-sm btn-secondary file-pick-btn">
            Load .json File
            <input id="set-import-file" type="file" accept=".json,application/json" hidden />
          </label>
          <button id="set-import-btn" class="btn btn-sm btn-primary" type="button">Import JSON</button>
        </div>
        <textarea id="set-backup-textarea" class="fluent-textarea mono" rows="10" placeholder="Click 'Export Current Settings' or paste exported JSON here...">${escapeHtml(this.backupJsonText)}</textarea>
      </div>

      <div class="settings-section danger-zone">
        <h3>History & Reset</h3>
        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Clear Recent Search History</div>
            <div class="setting-desc">Remove saved recent search queries from the floating search bar and widget.</div>
          </div>
          <button id="set-clear-recent-backup" class="btn btn-sm btn-secondary" type="button">Clear Recent Searches</button>
        </div>

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Clear Frecency Ranking History</div>
            <div class="setting-desc">Reset learned usage boost scores without changing your settings or pins.</div>
          </div>
          <button id="set-clear-frecency" class="btn btn-sm btn-secondary" type="button">Clear Frecency</button>
        </div>

        <div class="setting-row">
          <div class="setting-info">
            <div class="setting-label">Reset All Settings to Defaults</div>
            <div class="setting-desc">Restore every Searcher setting, filter chip, and appearance preference to factory defaults.</div>
          </div>
          <button id="set-reset-defaults" class="btn btn-sm btn-danger" type="button">Reset to Defaults</button>
        </div>
      </div>
    `;

    const MAX_IMPORT_BYTES = 2 * 1024 * 1024;
    const textarea = document.getElementById('set-backup-textarea');
    textarea.addEventListener('input', () => {
      this.backupJsonText = textarea.value;
    });

    document.getElementById('set-export-btn').addEventListener('click', async () => {
      this._commitPendingInputs();
      try {
        const res = await bridge.exportSettings();
        this.backupJsonText = res.jsonText || JSON.stringify(this.draft, null, 2);
        textarea.value = this.backupJsonText;
        showToast('Exported settings JSON', 'success');
      } catch (err) {
        showToast(`Export failed: ${err.message}`, 'error');
      }
    });

    document.getElementById('set-copy-json-btn').addEventListener('click', async () => {
      this._commitPendingInputs();
      if (!textarea.value.trim()) {
        try {
          const res = await bridge.exportSettings();
          this.backupJsonText = res.jsonText || '';
          textarea.value = this.backupJsonText;
        } catch {
          return;
        }
      }
      try {
        await bridge.copyText(textarea.value);
        showToast('Copied JSON to clipboard', 'success');
      } catch {
        try {
          await navigator.clipboard.writeText(textarea.value);
          showToast('Copied JSON to clipboard', 'success');
        } catch (err) {
          showToast(`Copy failed: ${err?.message || 'Clipboard unavailable'}`, 'error');
        }
      }
    });

    document.getElementById('set-download-json-btn').addEventListener('click', async () => {
      this._commitPendingInputs();
      let text = textarea.value.trim();
      if (!text) {
        try {
          const res = await bridge.exportSettings();
          text = res.jsonText || JSON.stringify(this.draft, null, 2);
          this.backupJsonText = text;
          textarea.value = text;
        } catch {
          text = JSON.stringify(this.draft, null, 2);
        }
      }
      const blob = new Blob([text], { type: 'application/json' });
      const url = URL.createObjectURL(blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = 'searcher-settings.json';
      a.click();
      URL.revokeObjectURL(url);
    });

    document.getElementById('set-import-file').addEventListener('change', (e) => {
      const file = e.target.files?.[0];
      e.target.value = '';
      if (!file) return;
      if (file.size > MAX_IMPORT_BYTES) {
        showToast('Settings file is too large (maximum 2 MB).', 'error', 4000);
        return;
      }
      const reader = new FileReader();
      reader.onload = () => {
        this.backupJsonText = String(reader.result || '');
        textarea.value = this.backupJsonText;
      };
      reader.readAsText(file);
    });

    document.getElementById('set-import-btn').addEventListener('click', async () => {
      const raw = textarea.value.trim();
      if (!raw) {
        showToast('Paste or load JSON before importing', 'warn');
        return;
      }
      if (new Blob([raw]).size > MAX_IMPORT_BYTES) {
        showToast('Settings JSON exceeds maximum allowed size (2 MB).', 'error', 4000);
        return;
      }
      try {
        const res = await bridge.importSettings(raw);
        const imported = mergeSettings(res.settings);
        state.settings = imported;
        this.draft = cloneSettings(imported);
        this.initialWidgetSnapshot = cloneSettings(imported.widget || createDefaultSettings().widget);
        this.widgetLivePreviewDirty = false;
        applyThemeAndAppearance(imported);
        this._updateDirtyIndicator();
        this.onSaved?.({ settings: imported });
        showToast('Settings imported and applied', 'success');
      } catch (err) {
        showToast(`Import failed: ${err.message}`, 'error', 4000);
      }
    });

    document.getElementById('set-clear-recent-backup').addEventListener('click', async () => {
      this.draft.recentSearches = [];
      state.settings.recentSearches = [];
      try {
        await this._persistDraftBeforeAction();
        this._updateDirtyIndicator();
        showToast('Recent search history cleared', 'success');
      } catch (err) {
        showToast(`Failed to clear recent searches: ${err.message}`, 'error');
      }
    });

    document.getElementById('set-clear-frecency').addEventListener('click', () => {
      this.onOpenConfirm?.({
        title: 'Clear Frecency History',
        message: 'Are you sure you want to clear all learned frecency usage scores?',
        confirmLabel: 'Clear History',
        danger: true,
        onConfirm: async () => {
          await bridge.clearFrecency();
          showToast('Frecency history cleared', 'success');
        },
      });
    });

    document.getElementById('set-reset-defaults').addEventListener('click', () => {
      this.onOpenConfirm?.({
        title: 'Reset Settings to Defaults',
        message: 'This will overwrite all custom preferences, hotkeys, and filter chips with factory defaults.',
        confirmLabel: 'Reset Defaults',
        danger: true,
        onConfirm: async () => {
          const res = await bridge.resetSettings();
          const reset = mergeSettings(res.settings);
          state.settings = reset;
          this.draft = cloneSettings(reset);
          applyThemeAndAppearance(reset);
          this.renderTab();
          this.onSaved?.({ settings: reset });
          showToast('Settings reset to defaults', 'success');
        },
      });
    });
  }

  refreshUpdateUi() {
    if (!this.isOpen() || this.activeTab !== 'about') return;
    const statusBox = this.panelEl.querySelector('#set-about-update-status');
    if (statusBox) {
      statusBox.innerHTML = this._buildAboutUpdateStatusHtml();
      this._bindAboutUpdateActions(statusBox);
    }
  }

  _buildAboutUpdateStatusHtml() {
    const info = state.updateInfo;
    const progress = state.updateProgress;

    if (this.checkingUpdates) {
      return `<div class="about-update-status">Checking GitHub Releases for updates...</div>`;
    }

    if (progress) {
      const stage = String(progress.stage || progress.phase || progress.status || '').toLowerCase();
      const hasError = stage === 'error' || Boolean(progress.error);
      if (hasError) {
        const errMsg = progress.error || progress.message || 'Update failed.';
        return `
          <div class="about-update-status">
            <span class="danger-text">Update failed: ${escapeHtml(errMsg)}</span>
          </div>
          <div class="about-update-actions">
            ${info?.assetUrl ? `<button class="btn btn-sm btn-primary" data-about-install="1" type="button">Retry Update</button>` : ''}
            ${info?.releaseUrl ? `<button class="btn btn-sm btn-secondary" data-about-notes="1" type="button">View release notes</button>` : ''}
          </div>
        `;
      }
      const pctNum = Number(progress.percent ?? progress.progress ?? -1);
      const hasPct = Number.isFinite(pctNum) && pctNum >= 0 && pctNum <= 100;
      const pctClamped = hasPct ? Math.round(pctNum) : 0;
      const msg = progress.message || 'Downloading and verifying update...';
      return `
        <div class="about-update-status">
          <span>${escapeHtml(msg)}</span>
          <div class="update-progress-wrap">
            <div class="update-progress-track">
              <div class="update-progress-fill ${hasPct ? '' : 'indeterminate'}" style="width:${pctClamped}%"></div>
            </div>
            ${hasPct ? `<span class="update-progress-pct mono">${pctClamped}%</span>` : ''}
          </div>
        </div>
      `;
    }

    if (!info) {
      const repo = state.githubRepo || '';
      const unconfigured = !repo || repo.includes('YOUR_GITHUB_USERNAME');
      return `
        <div class="about-update-status">
          <span>${unconfigured
            ? 'Automatic update checks use GitHub Releases once a repository is configured in this build.'
            : 'Click "Check for Updates" to check official GitHub Releases.'}</span>
        </div>
      `;
    }

    const st = String(info.status || '').toLowerCase();
    if (st === 'available' || st === 'update_available' || st === 'updateavailable') {
      return `
        <div class="about-update-status">
          <strong>Update available — Version ${escapeHtml(info.latestVersion)}</strong>
          <span>Current version: v${escapeHtml(info.currentVersion || state.appVersion)}. Verified with SHA-256 checksums before applying.</span>
        </div>
        <div class="about-update-actions">
          ${info.assetUrl ? `<button class="btn btn-sm btn-primary" data-about-install="1" type="button">Update now</button>` : ''}
          ${info.releaseUrl ? `<button class="btn btn-sm btn-secondary" data-about-notes="1" type="button">View release notes</button>` : ''}
        </div>
      `;
    }
    if (st === 'up_to_date' || st === 'uptodate' || st === 'none') {
      return `
        <div class="about-update-status">
          <span class="pill-badge pill-success">Up to date</span>
          <span>You are running the latest version (v${escapeHtml(info.currentVersion || state.appVersion)}).</span>
        </div>
      `;
    }
    if (st === 'unconfigured' || st === 'not_configured') {
      return `
        <div class="about-update-status">
          <span>${escapeHtml(info.error || 'Update repository is not configured in this build.')}</span>
        </div>
      `;
    }
    return `
      <div class="about-update-status">
        <span class="danger-text">${escapeHtml(info.error || 'Unable to check for updates right now.')}</span>
      </div>
    `;
  }

  _bindAboutUpdateActions(container) {
    const info = state.updateInfo;
    container.querySelector('[data-about-install]')?.addEventListener('click', () => {
      if (info) {
        this.onStartUpdate?.(info);
      }
    });
    container.querySelector('[data-about-notes]')?.addEventListener('click', () => {
      if (info?.releaseUrl) {
        bridge.openExternalUrl(info.releaseUrl).catch((err) => {
          showToast(`Could not open release notes: ${err?.message || 'Blocked URL'}`, 'error', 3500);
        });
      }
    });
  }

  _renderAbout() {
    const d = this.draft;
    const version = state.appVersion || '1.0.0';
    const modeLabel = state.isPortable ? 'Portable Mode' : 'Installed Mode';
    const repo = state.githubRepo || '';
    const hasConfiguredRepo = Boolean(repo && !repo.includes('YOUR_GITHUB_USERNAME'));

    this.panelEl.innerHTML = `
      <div class="settings-section">
        <h3>Updates &amp; About</h3>
        <div class="about-hero-card">
          <div class="about-brand-block">
            <span class="settings-brand-icon" aria-hidden="true">
              <svg width="28" height="28" viewBox="0 0 24 24" fill="none">
                <rect x="2" y="2" width="20" height="20" rx="6" fill="var(--accent)" />
                <circle cx="10.8" cy="10.8" r="4.2" stroke="#ffffff" stroke-width="2" />
                <path d="M14 14L17.5 17.5" stroke="#ffffff" stroke-width="2" stroke-linecap="round" />
              </svg>
            </span>
            <div>
              <div class="about-title">Searcher</div>
              <div class="about-meta">Version <span class="mono">${escapeHtml(version)}</span> · ${escapeHtml(modeLabel)}${hasConfiguredRepo ? ` · <span class="mono">${escapeHtml(repo)}</span>` : ''}</div>
            </div>
          </div>
          <button id="set-check-updates-btn" class="btn btn-sm btn-primary" type="button" ${this.checkingUpdates ? 'disabled' : ''}>
            ${this.checkingUpdates ? 'Checking...' : 'Check for Updates'}
          </button>
        </div>

        ${this._toggleRow('set-check-updates-startup', 'Check for updates automatically on startup', 'Check official GitHub Releases in the background when Searcher starts (no telemetry sent).', d.checkUpdatesOnStartup !== false)}

        <div id="set-about-update-status" class="about-update-card">
          ${this._buildAboutUpdateStatusHtml()}
        </div>
      </div>

      <div class="settings-section">
        <h3>License &amp; Third-Party Notices</h3>
        <div class="about-license-card">
          <div>
            <strong>Searcher</strong> — MIT License<br />
            Copyright (c) 2026 Searcher Contributors. Licensed under the MIT License (see <code>LICENSE</code>).
          </div>
          <div>
            <strong>Microsoft Edge WebView2 SDK</strong> — BSD-3-Clause License<br />
            Copyright (C) Microsoft Corporation. All rights reserved. Redistribution and use notices are included in <code>THIRD_PARTY_NOTICES.md</code>.
          </div>
        </div>
      </div>
    `;

    this._bindToggle('set-check-updates-startup', (v) => { d.checkUpdatesOnStartup = v; });

    const statusBox = document.getElementById('set-about-update-status');
    if (statusBox) {
      this._bindAboutUpdateActions(statusBox);
    }

    const checkBtn = document.getElementById('set-check-updates-btn');
    checkBtn?.addEventListener('click', async () => {
      if (this.checkingUpdates) return;
      this.checkingUpdates = true;
      checkBtn.disabled = true;
      checkBtn.textContent = 'Checking...';
      this.refreshUpdateUi();
      try {
        const res = await bridge.checkForUpdates();
        const info = res?.update || res?.info || res || {};
        state.updateInfo = {
          status: String(info.status || ''),
          currentVersion: String(info.currentVersion || state.appVersion || '1.0.0'),
          latestVersion: String(info.latestVersion || ''),
          releaseNotes: String(info.releaseNotes || ''),
          releaseUrl: String(info.releaseUrl || ''),
          assetName: String(info.assetName || ''),
          assetUrl: String(info.assetUrl || ''),
          sha256Url: String(info.sha256Url || ''),
          error: String(info.error || ''),
        };
        state.updateProgress = null;
        const st = state.updateInfo.status.toLowerCase();
        if (st === 'available' || st === 'update_available' || st === 'updateavailable') {
          showToast(`Update available — Version ${state.updateInfo.latestVersion}`, 'info', 4000);
        } else if (st === 'up_to_date' || st === 'uptodate' || st === 'none') {
          showToast(`Searcher is up to date (v${state.updateInfo.currentVersion})`, 'success');
        } else if (state.updateInfo.error) {
          showToast(state.updateInfo.error, 'warn', 4000);
        }
      } catch (err) {
        state.updateInfo = {
          status: 'error',
          currentVersion: state.appVersion || '1.0.0',
          latestVersion: '',
          releaseNotes: '',
          releaseUrl: '',
          assetName: '',
          assetUrl: '',
          sha256Url: '',
          error: err?.message || 'Update check failed',
        };
        showToast(`Update check failed: ${state.updateInfo.error}`, 'error', 4000);
      } finally {
        this.checkingUpdates = false;
        if (checkBtn) {
          checkBtn.disabled = false;
          checkBtn.textContent = 'Check for Updates';
        }
        this.refreshUpdateUi();
      }
    });
  }

  _toggleRow(id, label, desc, checked) {
    return `
      <div class="setting-row">
        <div class="setting-info">
          <label class="setting-label" for="${id}">${escapeHtml(label)}</label>
          <div class="setting-desc">${escapeHtml(desc)}</div>
        </div>
        <label class="switch">
          <input id="${id}" type="checkbox" ${checked ? 'checked' : ''} />
          <span class="slider"></span>
        </label>
      </div>
    `;
  }

  _bindToggle(id, setter) {
    const el = document.getElementById(id);
    if (!el) return;
    el.addEventListener('change', () => setter(el.checked));
  }
}
