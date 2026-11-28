// Collapsible Fluent Preview Pane for Expanded Mode

import { bridge } from './bridge.js';
import {
  state,
  escapeHtml,
  formatBytes,
  formatFileTime,
  formatAttributes,
  getDisplayType,
  getIconUrl,
  isPathPinned,
  showToast,
} from './state.js';

function isSafePreviewImageUrl(url) {
  if (typeof url !== 'string') return false;
  return url.startsWith('https://searcher.localhost/') || url.startsWith('data:image/');
}

export class PreviewPane {
  constructor({ paneEl, contentEl, onAction, onTogglePin }) {
    this.paneEl = paneEl;
    this.contentEl = contentEl;
    this.onAction = onAction;
    this.onTogglePin = onTogglePin;

    this.currentHit = null;
    this.pendingTimer = null;
    this.fetchToken = 0;

    this.renderEmpty();
  }

  setHit(hit) {
    if (this.pendingTimer) {
      clearTimeout(this.pendingTimer);
      this.pendingTimer = null;
    }

    this.currentHit = hit || null;
    const token = ++this.fetchToken;

    if (!hit) {
      this.renderEmpty();
      return;
    }

    // Only fetch when preview pane is actually visible in Expanded mode
    if (state.windowMode !== 'expanded' || !state.settings.showPreviewPane || state.previewCollapsed) {
      return;
    }

    const cacheKey = this._cacheKey(hit);
    const cached = state.previewCache.get(cacheKey);
    if (cached) {
      this._renderPreview(hit, cached);
      return;
    }

    this._renderLoading(hit);

    this.pendingTimer = setTimeout(async () => {
      this.pendingTimer = null;
      try {
        const data = await bridge.preview(hit.id, hit.fullPath || '');
        if (token !== this.fetchToken || !this.currentHit ||
            this.currentHit.id !== hit.id || this.currentHit.fullPath !== hit.fullPath) return;

        // Keep cache bounded
        if (state.previewCache.size >= 30) {
          const oldestKey = state.previewCache.keys().next().value;
          state.previewCache.delete(oldestKey);
        }
        state.previewCache.set(cacheKey, data);
        this._renderPreview(hit, data);
      } catch (err) {
        if (token !== this.fetchToken) return;
        this._renderError(hit, err?.message || 'Unable to load preview');
      }
    }, 85);
  }

  _cacheKey(hit) {
    return `${hit.fullPath || ''}|${hit.modified ?? 0}|${state.settings.previewMaxBytes ?? 65536}`;
  }

  refreshCurrent() {
    if (this.currentHit) {
      this.setHit(this.currentHit);
    } else {
      this.renderEmpty();
    }
  }

  invalidateId(id, fullPath = '') {
    for (const [key, val] of state.previewCache.entries()) {
      if ((fullPath && key.startsWith(`${fullPath}|`)) || val?.id === id) {
        state.previewCache.delete(key);
      }
    }
  }

  clearCache() {
    state.previewCache.clear();
  }

  renderEmpty() {
    this.contentEl.innerHTML = `
      <div class="preview-empty-state">
        <div class="preview-empty-icon">
          <svg width="42" height="42" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round">
            <rect x="3" y="4" width="18" height="16" rx="2"/>
            <line x1="15" y1="4" x2="15" y2="20"/>
            <line x1="7" y1="9" x2="11" y2="9"/>
            <line x1="7" y1="13" x2="11" y2="13"/>
          </svg>
        </div>
        <div class="preview-empty-title">No selection</div>
        <div class="preview-empty-sub">Select a file or folder to inspect its preview and metadata.</div>
      </div>
    `;
  }

  _renderHeaderHtml(hit) {
    const pinned = hit.isDir && isPathPinned(hit.fullPath);
    const iconHtml = state.settings.showIcons
      ? `<img class="preview-lg-icon" src="${escapeHtml(getIconUrl(hit, 'lg'))}" alt="" />`
      : '';

    return `
      <div class="preview-header">
        <div class="preview-title-row">
          ${iconHtml}
          <div class="preview-title-meta">
            <div class="preview-filename" title="${escapeHtml(hit.name)}">${escapeHtml(hit.name)}</div>
            <button class="preview-path-btn" data-prev-act="copyPath" type="button" title="Click to copy full path">${escapeHtml(hit.fullPath)}</button>
          </div>
        </div>
        <div class="preview-quick-actions">
          <button class="btn btn-sm btn-primary" data-prev-act="open" type="button">Open</button>
          <button class="btn btn-sm btn-secondary" data-prev-act="reveal" type="button">Reveal</button>
          <button class="btn btn-sm btn-secondary" data-prev-act="copyPath" type="button">Copy Path</button>
          <button class="btn btn-sm btn-secondary" data-prev-act="terminal" type="button">Terminal</button>
          ${hit.isDir ? `<button class="btn btn-sm btn-secondary" data-prev-pin="1" type="button">${pinned ? 'Unpin' : 'Pin'}</button>` : ''}
        </div>
      </div>
    `;
  }

  _renderLoading(hit) {
    this.contentEl.innerHTML = `
      ${this._renderHeaderHtml(hit)}
      <div class="preview-body preview-loading">
        <span class="spinner"></span>
        <span>Loading preview...</span>
      </div>
    `;
    this._bindActions(hit);
  }

  _renderError(hit, message) {
    this.contentEl.innerHTML = `
      ${this._renderHeaderHtml(hit)}
      <div class="preview-body">
        <div class="preview-info-card">
          <div class="preview-info-label">Preview Unavailable</div>
          <div class="preview-info-value">${escapeHtml(message)}</div>
        </div>
      </div>
    `;
    this._bindActions(hit);
  }

  _renderPreview(hit, data) {
    const kind = data.kind || (hit.isDir ? 'folder' : 'binary');
    let bodyHtml = '';

    if (kind === 'image' && isSafePreviewImageUrl(data.imageUrl)) {
      bodyHtml = `
        <div class="preview-image-box">
          <img class="preview-image" src="${escapeHtml(data.imageUrl)}" alt="${escapeHtml(hit.name)}" title="Click to toggle zoom" />
        </div>
      `;
    } else if (kind === 'text') {
      const MAX_PREVIEW_LINES = 2000;
      const text = data.textContent ?? '';
      const allLines = text.split(/\r?\n/);
      const lineTruncated = allLines.length > MAX_PREVIEW_LINES;
      const lines = lineTruncated ? allLines.slice(0, MAX_PREVIEW_LINES) : allLines;
      let truncBanner = '';
      if (lineTruncated && data.truncated) {
        truncBanner = `Preview truncated (first ${MAX_PREVIEW_LINES.toLocaleString()} lines / ${formatBytes(text.length)} shown)`;
      } else if (lineTruncated) {
        truncBanner = `Preview truncated (showing ${MAX_PREVIEW_LINES.toLocaleString()} of ${allLines.length.toLocaleString()} lines)`;
      } else if (data.truncated) {
        truncBanner = `Preview truncated (${formatBytes(text.length)} shown)`;
      }
      const lineCountLabel = `${allLines.length.toLocaleString()} ${allLines.length === 1 ? 'line' : 'lines'}`;
      const numberedLines = lines
        .map((line, i) => `<div class="code-line"><span class="code-ln">${i + 1}</span><span class="code-txt">${escapeHtml(line) || ' '}</span></div>`)
        .join('');
      bodyHtml = `
        <div class="preview-text-wrap">
          <div class="preview-text-toolbar">
            <span class="preview-text-meta">${escapeHtml(lineCountLabel)}</span>
            <button class="btn btn-sm btn-secondary preview-copy-btn" type="button">Copy Text</button>
          </div>
          ${truncBanner ? `<div class="preview-truncated-banner">${escapeHtml(truncBanner)}</div>` : ''}
          <pre class="preview-code">${numberedLines}</pre>
        </div>
      `;
    } else if (kind === 'cloud') {
      bodyHtml = `
        <div class="preview-info-card preview-cloud-card">
          <div class="preview-info-big-icon">☁️</div>
          <div class="preview-info-label">Cloud-Only OneDrive File — open to download</div>
          <div class="preview-info-value">This file is stored online in OneDrive. Open it to download its contents locally.</div>
        </div>
      `;
    } else if (kind === 'folder') {
      const countText = typeof data.folderItemCount === 'number' && data.folderItemCount >= 0
        ? `${data.folderItemCount.toLocaleString()} direct items`
        : 'Directory';
      bodyHtml = `
        <div class="preview-info-card">
          <div class="preview-info-big-icon">📁</div>
          <div class="preview-info-label">Folder Summary</div>
          <div class="preview-info-value">${escapeHtml(countText)}</div>
        </div>
      `;
    } else {
      bodyHtml = `
        <div class="preview-info-card">
          <div class="preview-info-big-icon">📄</div>
          <div class="preview-info-label">${escapeHtml(getDisplayType(hit))}</div>
          <div class="preview-info-value">No inline preview available for binary files (${escapeHtml(formatBytes(data.size ?? hit.size))}).</div>
        </div>
      `;
    }

    const sizeVal = hit.isDir ? '—' : formatBytes(data.size ?? hit.size);
    const modifiedVal = formatFileTime(data.modified ?? hit.modified);
    const createdVal = formatFileTime(data.created);
    const attrsVal = formatAttributes(data.attributes);

    const metaHtml = `
      <div class="preview-meta-section">
        <div class="preview-meta-heading">Details</div>
        <dl class="preview-meta-grid">
          <dt>Type</dt><dd>${escapeHtml(getDisplayType(hit))}</dd>
          <dt>Size</dt><dd class="mono">${escapeHtml(sizeVal)}</dd>
          <dt>Modified</dt><dd class="mono">${escapeHtml(modifiedVal)}</dd>
          <dt>Created</dt><dd class="mono">${escapeHtml(createdVal)}</dd>
          <dt>Attributes</dt><dd>${escapeHtml(attrsVal)}</dd>
          <dt>Folder</dt><dd class="break-path">${escapeHtml(hit.parentPath || '')}</dd>
        </dl>
      </div>
    `;

    this.contentEl.innerHTML = `
      ${this._renderHeaderHtml(hit)}
      <div class="preview-scroll">
        <div class="preview-body">${bodyHtml}</div>
        ${metaHtml}
      </div>
    `;

    const img = this.contentEl.querySelector('.preview-image');
    if (img) {
      img.addEventListener('click', () => img.classList.toggle('zoomed'));
      img.addEventListener('error', () => {
        img.replaceWith(Object.assign(document.createElement('div'), {
          className: 'preview-info-value',
          textContent: 'Failed to decode image preview.',
        }));
      });
    }

    const copyTextBtn = this.contentEl.querySelector('.preview-copy-btn');
    if (copyTextBtn) {
      copyTextBtn.addEventListener('click', async () => {
        const content = data.textContent ?? '';
        try {
          await bridge.copyText(content);
          showToast('Copied text to clipboard', 'success');
        } catch {
          try {
            await navigator.clipboard.writeText(content);
            showToast('Copied text to clipboard', 'success');
          } catch (err) {
            showToast(`Copy failed: ${err?.message || 'Clipboard unavailable'}`, 'error');
          }
        }
      });
    }

    this._bindActions(hit);
  }

  _bindActions(hit) {
    const hdrIcon = this.contentEl.querySelector('.preview-lg-icon');
    if (hdrIcon) {
      hdrIcon.addEventListener('error', () => {
        hdrIcon.style.display = 'none';
      });
    }

    this.contentEl.querySelectorAll('[data-prev-act]').forEach((btn) => {
      btn.addEventListener('click', () => {
        const act = btn.dataset.prevAct;
        this.onAction?.(act, hit);
      });
    });

    const pinBtn = this.contentEl.querySelector('[data-prev-pin]');
    if (pinBtn) {
      pinBtn.addEventListener('click', () => {
        this.onTogglePin?.(hit.fullPath, hit.name);
      });
    }
  }
}
