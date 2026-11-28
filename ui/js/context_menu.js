// Custom Fluent Context Menu with viewport clamping & keyboard navigation

import { escapeHtml, isPathPinned } from './state.js';

export class ContextMenu {
  constructor({ el, onAction, onTogglePin, onRequestDelete }) {
    this.el = el;
    this.onAction = onAction;
    this.onTogglePin = onTogglePin;
    this.onRequestDelete = onRequestDelete;

    this.currentItem = null;
    this.focusedIdx = -1;
    this._bindGlobal();
  }

  isOpen() {
    return !this.el.classList.contains('hidden');
  }

  open(hit, clientX, clientY) {
    if (!hit) return;
    this.currentItem = hit;
    const pinned = hit.isDir && isPathPinned(hit.fullPath);

    const items = [
      { id: 'reveal', label: 'Reveal in Explorer', icon: '📂' },
      { id: 'open', label: 'Open', icon: '↗' },
      { id: 'revealParent', label: 'Reveal Containing Folder', icon: '📁' },
      { sep: true },
      { id: 'copyPath', label: 'Copy Path', shortcut: 'Ctrl+C', icon: '📋' },
      { id: 'copyFile', label: 'Copy File', shortcut: 'Ctrl+Shift+C', icon: '📄' },
      { id: 'terminal', label: 'Open Terminal Here', icon: '>_ ' },
      { sep: true },
      ...(hit.isDir
        ? [{ id: 'togglePin', label: pinned ? 'Unpin Folder' : 'Pin Folder', icon: '📌' }]
        : []),
      { id: 'properties', label: 'Properties', icon: 'ⓘ' },
      { sep: true },
      { id: 'delete', label: 'Delete to Recycle Bin', danger: true, icon: '🗑' },
    ];

    this.el.innerHTML = items
      .map((entry) => {
        if (entry.sep) return `<div class="ctx-sep" role="separator"></div>`;
        return `
          <button class="ctx-item ${entry.danger ? 'ctx-danger' : ''}" data-ctx-id="${entry.id}" type="button" role="menuitem">
            <span class="ctx-icon">${escapeHtml(entry.icon || '')}</span>
            <span class="ctx-label">${escapeHtml(entry.label)}</span>
            ${entry.shortcut ? `<span class="ctx-shortcut">${escapeHtml(entry.shortcut)}</span>` : ''}
          </button>
        `;
      })
      .join('');

    this.el.classList.remove('hidden');
    this.el.style.left = '0px';
    this.el.style.top = '0px';

    // Measure and clamp within viewport
    const rect = this.el.getBoundingClientRect();
    const vw = window.innerWidth;
    const vh = window.innerHeight;
    const margin = 8;

    let x = clientX;
    let y = clientY;
    if (x + rect.width > vw - margin) x = Math.max(margin, vw - rect.width - margin);
    if (y + rect.height > vh - margin) y = Math.max(margin, vh - rect.height - margin);
    x = Math.max(margin, x);
    y = Math.max(margin, y);

    this.el.style.left = `${x}px`;
    this.el.style.top = `${y}px`;
    this.focusedIdx = -1;

    this.el.querySelectorAll('.ctx-item').forEach((btn) => {
      btn.addEventListener('click', () => {
        const id = btn.dataset.ctxId;
        const target = this.currentItem;
        this.close();
        if (!target) return;

        if (id === 'togglePin') {
          this.onTogglePin?.(target.fullPath, target.name);
        } else if (id === 'delete') {
          this.onRequestDelete?.(target);
        } else {
          this.onAction?.(id, target);
        }
      });
    });
  }

  close() {
    if (!this.isOpen()) return;
    this.el.classList.add('hidden');
    this.el.innerHTML = '';
    this.currentItem = null;
    this.focusedIdx = -1;
  }

  handleKeyDown(e) {
    if (!this.isOpen()) return false;
    const btns = Array.from(this.el.querySelectorAll('.ctx-item'));
    if (e.key === 'Escape') {
      e.preventDefault();
      this.close();
      return true;
    }
    if (e.key === 'ArrowDown') {
      e.preventDefault();
      if (btns.length === 0) return true;
      this.focusedIdx = (this.focusedIdx + 1) % btns.length;
      btns[this.focusedIdx]?.focus();
      return true;
    }
    if (e.key === 'ArrowUp') {
      e.preventDefault();
      if (btns.length === 0) return true;
      this.focusedIdx = this.focusedIdx <= 0 ? btns.length - 1 : this.focusedIdx - 1;
      btns[this.focusedIdx]?.focus();
      return true;
    }
    if (e.key === 'Enter' && this.focusedIdx >= 0 && btns[this.focusedIdx]) {
      e.preventDefault();
      btns[this.focusedIdx].click();
      return true;
    }
    return false;
  }

  _bindGlobal() {
    document.addEventListener('mousedown', (e) => {
      if (this.isOpen() && !this.el.contains(e.target)) {
        this.close();
      }
    });
    window.addEventListener('blur', () => this.close());
    window.addEventListener('resize', () => this.close());
  }
}
