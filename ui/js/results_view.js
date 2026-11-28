// Manages VirtualList row rendering, Expanded sortable/resizable columns, and row interactions

import { VirtualList } from './virtual_list.js';
import {
  state,
  escapeHtml,
  formatBytes,
  formatFileTime,
  getDisplayType,
  getIconUrl,
  getRowHeight,
} from './state.js';

const FOLDER_SVG = `<svg width="20" height="20" viewBox="0 0 24 24" fill="none"><path d="M3 6.5A2.5 2.5 0 0 1 5.5 4h3.9c.7 0 1.35.3 1.8.82l1.1 1.28c.28.32.68.5 1.1.5H18.5A2.5 2.5 0 0 1 21 9.1v8.4a2.5 2.5 0 0 1-2.5 2.5h-13A2.5 2.5 0 0 1 3 17.5v-11z" fill="var(--accent)" fill-opacity="0.88"/></svg>`;
const FILE_SVG = `<svg width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><path d="M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8z"/><polyline points="14 2 14 8 20 8"/></svg>`;

const ACTION_ICONS = {
  open: `<svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M18 13v6a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2h6"/><polyline points="15 4 20 4 20 9"/><line x1="10" y1="14" x2="20" y2="4"/></svg>`,
  reveal: `<svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M21 19a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h4.5l2 2.5H19a2 2 0 0 1 2 2z"/></svg>`,
  copyPath: `<svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="9" y="9" width="12" height="12" rx="2"/><path d="M5 15H4a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v1"/></svg>`,
  terminal: `<svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><polyline points="4 17 10 11 4 5"/><line x1="12" y1="19" x2="20" y2="19"/></svg>`,
};

/**
 * Safely renders UTF-16 match spans (produced by fuzzy_matcher.cpp) onto a file name.
 */
export function renderHighlightedName(name, spans) {
  if (!name) return '';
  if (!Array.isArray(spans) || spans.length === 0) return escapeHtml(name);

  // Normalize spans into [start, end] sorted non-overlapping intervals
  const rawSpans = [];
  for (const s of spans) {
    const start = Array.isArray(s) ? Number(s[0]) : Number(s?.start);
    const len = Array.isArray(s) ? Number(s[1]) : Number(s?.len);
    if (Number.isFinite(start) && Number.isFinite(len) && len > 0 && start >= 0) {
      rawSpans.push([start, start + len]);
    }
  }
  if (rawSpans.length === 0) return escapeHtml(name);

  rawSpans.sort((a, b) => a[0] - b[0]);
  const merged = [];
  for (const [s, e] of rawSpans) {
    if (merged.length && s <= merged[merged.length - 1][1]) {
      merged[merged.length - 1][1] = Math.max(merged[merged.length - 1][1], e);
    } else {
      merged.push([s, e]);
    }
  }

  let out = '';
  let cursor = 0;
  for (const [start, end] of merged) {
    const s = Math.min(name.length, start);
    const e = Math.min(name.length, end);
    if (s > cursor) out += escapeHtml(name.slice(cursor, s));
    if (e > s) out += `<mark class="hl">${escapeHtml(name.slice(s, e))}</mark>`;
    cursor = Math.max(cursor, e);
  }
  if (cursor < name.length) out += escapeHtml(name.slice(cursor));
  return out;
}

export class ResultsView {
  constructor({
    headerEl,
    scrollEl,
    spacerEl,
    viewportEl,
    emptyEl,
    onSelect,
    onActivate,
    onAction,
    onContextMenu,
    onSortChange,
    onNeedMetadata,
    onColumnWidthsChange,
  }) {
    this.headerEl = headerEl;
    this.scrollEl = scrollEl;
    this.spacerEl = spacerEl;
    this.viewportEl = viewportEl;
    this.emptyEl = emptyEl;
    this.onSelect = onSelect;
    this.onActivate = onActivate;
    this.onAction = onAction;
    this.onContextMenu = onContextMenu;
    this.onSortChange = onSortChange;
    this.onColumnWidthsChange = onColumnWidthsChange;

    this.virtualList = new VirtualList({
      scrollEl,
      spacerEl,
      viewportEl,
      rowHeight: getRowHeight(state.windowMode, state.settings.rowDensity),
      createRow: () => this._createRow(),
      renderRow: (el, item, idx, isSel) => this._renderRow(el, item, idx, isSel),
      onNeedMetadata,
    });

    this.renderColumnHeader();
    this._bindDelegatedRowEvents();
  }

  _createRow() {
    const row = document.createElement('div');
    row.className = 'result-row';
    row.setAttribute('role', 'option');
    row.innerHTML = `
      <div class="col-cell col-name">
        <div class="row-icon-wrap">
          <img class="row-icon" alt="" decoding="async" style="display:none" />
          <span class="row-icon-fallback">${FILE_SVG}</span>
        </div>
        <div class="row-main">
          <div class="row-title-line">
            <span class="row-name"></span>
            <span class="row-badge hidden-badge" style="display:none">Hidden</span>
          </div>
          <div class="row-subtitle compact-only"></div>
        </div>
        <div class="row-compact-meta compact-only"></div>
        <div class="row-hover-actions">
          <button class="row-act-btn" data-act="open" type="button" title="Open">${ACTION_ICONS.open}</button>
          <button class="row-act-btn" data-act="reveal" type="button" title="Reveal in Explorer">${ACTION_ICONS.reveal}</button>
          <button class="row-act-btn" data-act="copyPath" type="button" title="Copy Path">${ACTION_ICONS.copyPath}</button>
          <button class="row-act-btn" data-act="terminal" type="button" title="Open Terminal Here">${ACTION_ICONS.terminal}</button>
        </div>
      </div>
      <div class="col-cell col-path expanded-only"><span class="cell-text"></span></div>
      <div class="col-cell col-size expanded-only"><span class="cell-text mono"></span></div>
      <div class="col-cell col-modified expanded-only"><span class="cell-text mono"></span></div>
      <div class="col-cell col-type expanded-only"><span class="cell-text"></span></div>
    `;

    // Cache element references directly on row for ultra-fast recycled updates
    const iconImg = row.querySelector('.row-icon');
    const iconFallback = row.querySelector('.row-icon-fallback');
    iconImg.addEventListener('load', () => {
      iconImg.style.display = 'block';
      iconFallback.style.display = 'none';
    });
    iconImg.addEventListener('error', () => {
      iconImg.style.display = 'none';
      iconFallback.style.display = 'flex';
    });

    row._refs = {
      iconImg,
      iconFallback,
      nameEl: row.querySelector('.row-name'),
      hiddenBadge: row.querySelector('.hidden-badge'),
      subtitleEl: row.querySelector('.row-subtitle'),
      compactMetaEl: row.querySelector('.row-compact-meta'),
      hoverActionsEl: row.querySelector('.row-hover-actions'),
      actBtns: {
        open: row.querySelector('[data-act="open"]'),
        reveal: row.querySelector('[data-act="reveal"]'),
        copyPath: row.querySelector('[data-act="copyPath"]'),
        terminal: row.querySelector('[data-act="terminal"]'),
      },
      pathCell: row.querySelector('.col-path'),
      pathText: row.querySelector('.col-path .cell-text'),
      sizeCell: row.querySelector('.col-size'),
      sizeText: row.querySelector('.col-size .cell-text'),
      modCell: row.querySelector('.col-modified'),
      modText: row.querySelector('.col-modified .cell-text'),
      typeCell: row.querySelector('.col-type'),
      typeText: row.querySelector('.col-type .cell-text'),
      lastIconUrl: '',
      lastIsDir: null,
    };

    return row;
  }

  _renderRow(row, item, index, isSelected) {
    const r = row._refs;
    row._item = item;
    row.dataset.index = String(index);
    row.dataset.id = String(item.id);
    row.classList.toggle('selected', isSelected);
    row.setAttribute('aria-selected', isSelected ? 'true' : 'false');

    // Icon handling
    if (state.settings.showIcons) {
      const iconUrl = getIconUrl(item, 'sm');
      if (r.lastIconUrl !== iconUrl) {
        r.lastIconUrl = iconUrl;
        const isDir = !!item.isDir;
        if (r.lastIsDir !== isDir) {
          r.lastIsDir = isDir;
          r.iconFallback.innerHTML = isDir ? FOLDER_SVG : FILE_SVG;
        }
        r.iconFallback.style.display = 'flex';
        r.iconImg.style.display = 'none';
        r.iconImg.src = iconUrl;
        if (r.iconImg.complete && r.iconImg.naturalWidth > 0) {
          r.iconImg.style.display = 'block';
          r.iconFallback.style.display = 'none';
        }
      }
    } else {
      r.lastIconUrl = '';
      r.iconImg.style.display = 'none';
    }

    // Highlighted name & badges
    r.nameEl.innerHTML = renderHighlightedName(item.name, item.spans);
    r.hiddenBadge.style.display = item.isHidden ? 'inline-flex' : 'none';
    r.subtitleEl.textContent = item.parentPath || item.fullPath || '';
    r.subtitleEl.title = item.fullPath || '';

    // Compact right-side meta badge
    if (item.isDir) {
      r.compactMetaEl.textContent = 'Folder';
    } else if (item.hasMeta || (item.size !== undefined && item.size >= 0)) {
      r.compactMetaEl.textContent = formatBytes(item.size);
    } else {
      r.compactMetaEl.textContent = (item.ext || '').replace(/^\./, '').toUpperCase();
    }

    r.pathText.textContent = item.parentPath || '';
    r.pathText.title = item.parentPath || '';
    r.sizeText.textContent = item.isDir
      ? '—'
      : (item.hasMeta || (item.size !== undefined && item.size >= 0) ? formatBytes(item.size) : '…');
    r.modText.textContent = (item.hasMeta || item.modified) ? formatFileTime(item.modified) : '…';
    r.typeText.textContent = getDisplayType(item);
  }

  _bindDelegatedRowEvents() {
    this.viewportEl.addEventListener('click', (e) => {
      const actBtn = e.target.closest('.row-act-btn');
      const row = e.target.closest('.result-row');
      if (!row) return;
      const idx = Number(row.dataset.index);
      const item = row._item || state.hits[idx];
      if (!item) return;

      if (actBtn) {
        e.stopPropagation();
        const act = actBtn.dataset.act;
        this.onAction?.(act, item);
        return;
      }

      this.onSelect?.(idx, { scrollIntoView: false });
    });

    this.viewportEl.addEventListener('dblclick', (e) => {
      if (e.target.closest('.row-act-btn')) return;
      const row = e.target.closest('.result-row');
      if (!row) return;
      const idx = Number(row.dataset.index);
      const item = row._item || state.hits[idx];
      if (!item) return;
      this.onActivate?.(item, e);
    });

    this.viewportEl.addEventListener('contextmenu', (e) => {
      const row = e.target.closest('.result-row');
      if (!row) return;
      e.preventDefault();
      const idx = Number(row.dataset.index);
      const item = row._item || state.hits[idx];
      if (!item) return;
      this.onSelect?.(idx, { scrollIntoView: false });
      this.onContextMenu?.(item, e.clientX, e.clientY);
    });
  }

  renderColumnHeader() {
    const vc = state.settings.visibleColumns || {};
    const cols = [
      { key: 'name', label: 'Name', visible: true, resizable: false },
      { key: 'path', label: 'Path', visible: vc.path !== false, resizable: true },
      { key: 'size', label: 'Size', visible: vc.size !== false, resizable: true },
      { key: 'modified', label: 'Date Modified', visible: vc.modified !== false, resizable: true },
      { key: 'type', label: 'Type', visible: vc.type !== false, resizable: true },
    ];

    this.headerEl.innerHTML = cols
      .filter((c) => c.visible)
      .map((c) => {
        const isActive = state.sortBy === c.key;
        const arrow = isActive ? (state.sortAsc ? '▲' : '▼') : '';
        return `
          <div class="col-hdr col-${c.key} ${isActive ? 'sorted' : ''}" data-sort="${c.key}" role="columnheader" tabindex="0">
            <span class="col-hdr-label">${escapeHtml(c.label)}</span>
            <span class="col-sort-ind">${arrow}</span>
            ${c.resizable ? `<span class="col-resizer" data-resize-col="${c.key}" title="Drag to resize"></span>` : ''}
          </div>
        `;
      })
      .join('');

    this.headerEl.querySelectorAll('.col-hdr').forEach((hdr) => {
      hdr.addEventListener('click', (e) => {
        if (e.target.classList.contains('col-resizer')) return;
        const key = hdr.dataset.sort;
        if (!key) return;

        let nextSort = key;
        let nextAsc = key === 'size' || key === 'modified' ? false : true;

        if (state.sortBy === key) {
          const defaultAsc = key === 'size' || key === 'modified' ? false : true;
          if (state.sortAsc === defaultAsc) {
            nextAsc = !defaultAsc;
          } else {
            nextSort = 'relevance';
            nextAsc = false;
          }
        }
        this.onSortChange?.(nextSort, nextAsc);
      });
    });

    this.headerEl.querySelectorAll('.col-resizer').forEach((handle) => {
      handle.addEventListener('mousedown', (e) => {
        e.preventDefault();
        e.stopPropagation();
        const colKey = handle.dataset.resizeCol;
        const startX = e.clientX;
        const startWidth = state.columnWidths[colKey] || 140;

        const onMove = (mv) => {
          const dx = mv.clientX - startX;
          // Note: path/size/modified/type sit to the right of Name; dragging right resizer widens this column
          const minW = colKey === 'size' ? 68 : 90;
          const maxW = 640;
          const nextW = Math.max(minW, Math.min(maxW, startWidth + dx));
          state.columnWidths[colKey] = nextW;
          document.documentElement.style.setProperty(`--col-${colKey}-w`, `${nextW}px`);
        };

        const onUp = () => {
          window.removeEventListener('mousemove', onMove);
          window.removeEventListener('mouseup', onUp);
          this.onColumnWidthsChange?.({ ...state.columnWidths });
        };

        window.addEventListener('mousemove', onMove);
        window.addEventListener('mouseup', onUp);
      });
    });
  }

  setItems(hits, { resetScroll = true } = {}) {
    this.virtualList.setItems(hits, { resetScroll });
    this.updateEmptyState();
  }

  setSelectedIndex(idx, opts = {}) {
    this.virtualList.setSelectedIndex(idx, opts);
  }

  setRowHeight(h) {
    this.virtualList.setRowHeight(h);
  }

  updateMetadata(items) {
    this.virtualList.updateMetadata(items);
  }

  removeItemById(id) {
    const nextIdx = this.virtualList.removeItemById(id);
    this.updateEmptyState();
    return nextIdx;
  }

  refresh() {
    this.renderColumnHeader();
    this.virtualList.setRowHeight(getRowHeight(state.windowMode, state.settings.rowDensity));
    this.virtualList.refreshVisible();
    this.updateEmptyState();
  }

  getPageSize() {
    return this.virtualList.getPageSize();
  }

  updateEmptyState() {
    const hasHits = state.hits.length > 0;
    this.scrollEl.classList.toggle('hidden', !hasHits);
    this.emptyEl.classList.toggle('hidden', hasHits);

    if (hasHits) return;

    if (document.body.classList.contains('calc-explicit-active')) {
      this.emptyEl.innerHTML = '';
      return;
    }

    const trimmed = state.query.trim();
    const hasActiveChip = state.activeChipId && state.activeChipId !== 'all';

    if (trimmed || hasActiveChip) {
      this.emptyEl.innerHTML = `
        <div class="empty-card">
          <div class="empty-icon">🔍</div>
          <div class="empty-title">No matching files or folders</div>
          <div class="empty-desc">
            No results for <strong>${escapeHtml(trimmed || 'selected filter')}</strong>.
            ${!state.settings.showHiddenFiles ? 'Try <button class="inline-link" data-empty-act="toggleHidden" type="button">showing hidden files</button> or simplifying your query.' : 'Try adjusting filters or spelling.'}
          </div>
        </div>
      `;
    } else if (state.windowMode === 'expanded') {
      this.emptyEl.innerHTML = `
        <div class="empty-card syntax-guide">
          <div class="empty-title">Instant Search Across Your Drives</div>
          <div class="empty-desc">Start typing to search millions of files in milliseconds, or use power filters:</div>
          <div class="syntax-grid">
            <button class="syntax-pill" data-example="ext:pdf;docx" type="button"><code>ext:pdf;docx</code><span>By extension</span></button>
            <button class="syntax-pill" data-example="folder:" type="button"><code>folder:</code><span>Folders only</span></button>
            <button class="syntax-pill" data-example="size:>50mb" type="button"><code>size:&gt;50mb</code><span>File size</span></button>
            <button class="syntax-pill" data-example="dm:today" type="button"><code>dm:today</code><span>Modified today</span></button>
            <button class="syntax-pill" data-example="drive:c" type="button"><code>drive:c</code><span>Filter by drive</span></button>
            <button class="syntax-pill" data-example="!node_modules" type="button"><code>!term</code><span>Exclude term</span></button>
          </div>
        </div>
      `;
    } else {
      this.emptyEl.innerHTML = '';
    }
  }
}
