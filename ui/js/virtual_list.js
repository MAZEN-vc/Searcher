// High-performance DOM-recycling Virtual List for 60/120 FPS result scrolling

export class VirtualList {
  constructor({
    scrollEl,
    spacerEl,
    viewportEl,
    rowHeight = 40,
    overscan = 6,
    minPoolSize = 0,
    createRow,
    renderRow,
    onNeedMetadata,
  }) {
    this.scrollEl = scrollEl;
    this.spacerEl = spacerEl;
    this.viewportEl = viewportEl;
    this.rowHeight = rowHeight;
    this.overscan = overscan;
    this.minPoolSize = minPoolSize;
    this.createRow = createRow;
    this.renderRow = renderRow;
    this.onNeedMetadata = onNeedMetadata;

    this.items = [];
    this.idToIndex = new Map();
    this.selectedIndex = -1;
    this.pool = [];
    this.activeSlots = new Map(); // poolIndex -> itemIndex rendered

    this.rafPending = false;
    this.metaTimer = null;
    this.requestedMetaIds = new Set();

    this._initPool(this.minPoolSize);
    this._bindEvents();
  }

  _initPool(targetSize) {
    while (this.pool.length < targetSize) {
      const el = this.createRow();
      el.style.position = 'absolute';
      el.style.left = '0';
      el.style.right = '0';
      el.style.top = '0';
      el.style.display = 'none';
      el.dataset.poolIndex = String(this.pool.length);
      this.viewportEl.appendChild(el);
      this.pool.push({ el, renderedIdx: -1, itemRef: null });
    }
  }

  _bindEvents() {
    this.scrollEl.addEventListener('scroll', () => {
      if (!this.rafPending) {
        this.rafPending = true;
        requestAnimationFrame(() => {
          this.rafPending = false;
          this._layout();
          this._scheduleMetadataCheck();
        });
      }
    }, { passive: true });

    if (typeof ResizeObserver !== 'undefined') {
      this._resizeObserver = new ResizeObserver(() => {
        this._layout(true);
        this._scheduleMetadataCheck();
      });
      this._resizeObserver.observe(this.scrollEl);
    }
  }

  setRowHeight(height) {
    if (!height || height === this.rowHeight) return;
    this.rowHeight = height;
    this.spacerEl.style.height = `${this.items.length * this.rowHeight}px`;
    this._layout(true);
  }

  setItems(items, { resetScroll = true } = {}) {
    this.items = Array.isArray(items) ? items : [];
    this.idToIndex.clear();
    for (let i = 0; i < this.items.length; i++) {
      this.idToIndex.set(this.items[i].id, i);
    }
    this.requestedMetaIds.clear();
    this.spacerEl.style.height = `${this.items.length * this.rowHeight}px`;

    if (resetScroll) {
      this.scrollEl.scrollTop = 0;
    }
    this._layout(true);
    this._scheduleMetadataCheck();
  }

  setSelectedIndex(index, { scrollIntoView = false, smooth = false } = {}) {
    const prev = this.selectedIndex;
    this.selectedIndex = index;

    if (scrollIntoView && index >= 0 && index < this.items.length) {
      this.ensureIndexVisible(index, smooth);
    }

    // Fast update of previously & newly selected visible pool rows
    for (const slot of this.pool) {
      if (slot.renderedIdx === prev || slot.renderedIdx === index) {
        if (slot.renderedIdx >= 0 && slot.renderedIdx < this.items.length) {
          const isSel = slot.renderedIdx === this.selectedIndex;
          slot.el.classList.toggle('selected', isSel);
          slot.el.setAttribute('aria-selected', isSel ? 'true' : 'false');
        }
      }
    }
  }

  ensureIndexVisible(index, smooth = false) {
    if (index < 0 || index >= this.items.length) return;
    const itemTop = index * this.rowHeight;
    const itemBottom = itemTop + this.rowHeight;
    const viewTop = this.scrollEl.scrollTop;
    const viewHeight = this.scrollEl.clientHeight || 300;
    const viewBottom = viewTop + viewHeight;

    let targetTop = null;
    if (itemTop < viewTop) {
      targetTop = itemTop;
    } else if (itemBottom > viewBottom) {
      targetTop = itemBottom - viewHeight;
    }

    if (targetTop !== null) {
      this.scrollEl.scrollTo({
        top: Math.max(0, targetTop),
        behavior: smooth ? 'smooth' : 'auto',
      });
    }
  }

  getPageSize() {
    const viewH = this.scrollEl.clientHeight || 360;
    return Math.max(1, Math.floor(viewH / this.rowHeight));
  }

  updateMetadata(metaItems) {
    if (!Array.isArray(metaItems) || metaItems.length === 0) return;
    const updatedIndices = new Set();
    for (const meta of metaItems) {
      const idx = this.idToIndex.get(meta.id);
      if (idx === undefined) continue;
      const item = this.items[idx];
      if (!item) continue;
      item.size = meta.size;
      item.modified = meta.modified;
      item.hasMeta = true;
      updatedIndices.add(idx);
    }

    if (updatedIndices.size === 0) return;
    for (const slot of this.pool) {
      if (updatedIndices.has(slot.renderedIdx)) {
        this.renderRow(slot.el, this.items[slot.renderedIdx], slot.renderedIdx, slot.renderedIdx === this.selectedIndex);
      }
    }
  }

  removeItemById(id) {
    const idx = this.idToIndex.get(id);
    if (idx === undefined) return -1;
    this.items.splice(idx, 1);
    this.idToIndex.clear();
    for (let i = 0; i < this.items.length; i++) {
      this.idToIndex.set(this.items[i].id, i);
    }
    this.spacerEl.style.height = `${this.items.length * this.rowHeight}px`;
    if (this.selectedIndex >= this.items.length) {
      this.selectedIndex = this.items.length - 1;
    }
    this._layout(true);
    return this.selectedIndex;
  }

  refreshVisible() {
    this._layout(true);
  }

  getVisibleRange() {
    const total = this.items.length;
    if (total === 0) return { start: 0, end: -1 };
    const scrollTop = this.scrollEl.scrollTop;
    const viewHeight = this.scrollEl.clientHeight || 420;
    const start = Math.max(0, Math.floor(scrollTop / this.rowHeight));
    const end = Math.min(total - 1, Math.ceil((scrollTop + viewHeight) / this.rowHeight));
    return { start, end };
  }

  _layout(forceRerender = false) {
    const total = this.items.length;
    if (total === 0) {
      for (const slot of this.pool) {
        slot.el.style.display = 'none';
        slot.renderedIdx = -1;
        slot.itemRef = null;
      }
      return;
    }

    const scrollTop = this.scrollEl.scrollTop;
    const viewHeight = this.scrollEl.clientHeight || 420;
    const start = Math.max(0, Math.floor(scrollTop / this.rowHeight) - this.overscan);
    const visibleCount = Math.ceil(viewHeight / this.rowHeight);
    const end = Math.min(total - 1, start + visibleCount + this.overscan * 2);
    const needed = end - start + 1;

    if (needed > this.pool.length) {
      this._initPool(needed + 4);
    }

    // Track which indices are already mounted in pool slots to minimize DOM writes
    const wanted = new Set();
    for (let i = start; i <= end; i++) wanted.add(i);

    const reusableSlots = [];
    const mountedIndices = new Map();

    for (const slot of this.pool) {
      if (slot.renderedIdx >= start && slot.renderedIdx <= end && wanted.has(slot.renderedIdx)) {
        mountedIndices.set(slot.renderedIdx, slot);
      } else {
        reusableSlots.push(slot);
      }
    }

    for (let idx = start; idx <= end; idx++) {
      let slot = mountedIndices.get(idx);
      const item = this.items[idx];
      const isSelected = idx === this.selectedIndex;
      const y = idx * this.rowHeight;

      if (slot) {
        slot.el.style.transform = `translate3d(0, ${y}px, 0)`;
        slot.el.style.height = `${this.rowHeight}px`;
        if (forceRerender || slot.itemRef !== item) {
          this.renderRow(slot.el, item, idx, isSelected);
          slot.itemRef = item;
        }
      } else {
        slot = reusableSlots.pop();
        if (!slot) continue;
        slot.renderedIdx = idx;
        slot.itemRef = item;
        slot.el.style.display = '';
        slot.el.style.height = `${this.rowHeight}px`;
        slot.el.style.transform = `translate3d(0, ${y}px, 0)`;
        this.renderRow(slot.el, item, idx, isSelected);
      }
    }

    // Hide leftover pool slots
    for (const slot of reusableSlots) {
      if (slot.renderedIdx !== -1) {
        slot.el.style.display = 'none';
        slot.renderedIdx = -1;
        slot.itemRef = null;
      }
    }
  }

  _scheduleMetadataCheck() {
    if (!this.onNeedMetadata || this.items.length === 0) return;
    if (this.metaTimer) clearTimeout(this.metaTimer);
    this.metaTimer = setTimeout(() => {
      this.metaTimer = null;
      const { start, end } = this.getVisibleRange();
      if (end < start) return;

      const bufferStart = Math.max(0, start - 4);
      const bufferEnd = Math.min(this.items.length - 1, end + 4);
      const missingIds = [];

      for (let i = bufferStart; i <= bufferEnd; i++) {
        const item = this.items[i];
        if (item && !item.hasMeta && !this.requestedMetaIds.has(item.id)) {
          this.requestedMetaIds.add(item.id);
          missingIds.push(item.id);
        }
      }

      if (missingIds.length > 0) {
        this.onNeedMetadata(missingIds);
      }
    }, 75);
  }

  destroy() {
    if (this.metaTimer) clearTimeout(this.metaTimer);
    if (this._resizeObserver) this._resizeObserver.disconnect();
  }
}
