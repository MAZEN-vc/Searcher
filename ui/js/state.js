// Centralized reactive-friendly app state, defaults, formatting, and theme helpers

export const DEFAULT_FILTER_CHIPS = [
  { id: 'all', label: 'All', icon: 'apps', query: '', enabled: true },
  { id: 'folders', label: 'Folders', icon: 'folder', query: 'folder:', enabled: true },
  { id: 'documents', label: 'Documents', icon: 'doc', query: 'ext:pdf;doc;docx;txt;md;rtf;xls;xlsx;csv;ppt;pptx', enabled: true },
  { id: 'images', label: 'Images', icon: 'image', query: 'ext:png;jpg;jpeg;webp;gif;bmp;svg;ico;heic', enabled: true },
  { id: 'videos', label: 'Videos', icon: 'video', query: 'ext:mp4;mkv;avi;mov;webm;wmv', enabled: true },
  { id: 'audio', label: 'Audio', icon: 'audio', query: 'ext:mp3;wav;flac;ogg;m4a;aac', enabled: true },
  { id: 'code', label: 'Code', icon: 'code', query: 'ext:cpp;hpp;c;h;py;js;ts;tsx;jsx;rs;go;java;cs;json;yaml;yml;toml;html;css;ps1;sh;sql', enabled: true },
  { id: 'archives', label: 'Archives', icon: 'archive', query: 'ext:zip;7z;rar;tar;gz;xz', enabled: true },
];

const CHIP_ICON_SVGS = {
  apps: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="4" y="4" width="6" height="6" rx="1"/><rect x="14" y="4" width="6" height="6" rx="1"/><rect x="4" y="14" width="6" height="6" rx="1"/><rect x="14" y="14" width="6" height="6" rx="1"/></svg>`,
  folder: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M3 7a2 2 0 0 1 2-2h4l2 2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V7z"/></svg>`,
  doc: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M14 3H6a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V9z"/><polyline points="14 3 14 9 20 9"/></svg>`,
  image: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="3" y="4" width="18" height="16" rx="2"/><circle cx="8.5" cy="9.5" r="1.5"/><polyline points="21 15 16 10 5 20"/></svg>`,
  video: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="3" y="5" width="18" height="14" rx="2"/><polygon points="10 9 16 12 10 15 10 9"/></svg>`,
  audio: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M9 18V6l11-2v12"/><circle cx="6.5" cy="18" r="2.5"/><circle cx="17.5" cy="16" r="2.5"/></svg>`,
  code: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><polyline points="8 7 3 12 8 17"/><polyline points="16 7 21 12 16 17"/><line x1="14" y1="5" x2="10" y2="19"/></svg>`,
  archive: `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="3" y="4" width="18" height="4" rx="1"/><path d="M5 8v10a2 2 0 0 0 2 2h10a2 2 0 0 0 2-2V8"/><line x1="10" y1="12" x2="14" y2="12"/></svg>`,
};

export const WIDGET_SECTION_META = [
  { id: 'pinned', label: 'Pinned Folders' },
  { id: 'frecent', label: 'Recent Files' },
  { id: 'recentSearches', label: 'Recent Searches' },
  { id: 'drives', label: 'Drives' },
];

export function normalizeWidgetSectionOrder(order) {
  const valid = WIDGET_SECTION_META.map((s) => s.id);
  const out = [];
  if (Array.isArray(order)) {
    for (const item of order) {
      if (valid.includes(item) && !out.includes(item)) {
        out.push(item);
      }
    }
  }
  for (const key of valid) {
    if (!out.includes(key)) {
      out.push(key);
    }
  }
  return out;
}

export function getChipIconSvg(icon) {
  if (!icon) return '';
  const key = String(icon).trim().toLowerCase();
  if (Object.prototype.hasOwnProperty.call(CHIP_ICON_SVGS, key)) {
    return CHIP_ICON_SVGS[key];
  }
  return escapeHtml(icon);
}

export function createDefaultSettings() {
  return {
    hotkeyModifiers: 1, // MOD_ALT
    hotkeyVk: 0x20,     // VK_SPACE
    hotkeyDisplay: 'Alt+Space',
    startMode: 'compact',
    defaultEnterAction: 'reveal',
    defaultDoubleClickAction: 'reveal',
    hideAfterAction: true,
    hideOnBlurCompact: true,
    runAtStartup: false,
    autoSuspendWebView: true,
    checkUpdatesOnStartup: true,
    dismissedUpdateVersion: '',
    expandedBounds: { x: -1, y: -1, width: 1120, height: 700, maximized: false },

    fuzzyEnabled: true,
    frecencyEnabled: true,
    matchFullPathByDefault: false,
    foldersFirst: true,
    showHiddenFiles: false,
    showSystemFiles: false,
    maxResults: 500,
    hoverActions: {
      open: true,
      reveal: true,
      copyPath: true,
      terminal: true,
    },

    indexedDrives: [],
    extraFolders: [],
    excludedPaths: [],
    excludedDirNames: ['$Recycle.Bin', 'System Volume Information', 'WinSxS', 'Temp', '$WinREAgent', 'Config.Msi', '__pycache__', '.nuget', '.vs', 'CMakeFiles', 'EBWebView', 'GPUCache', 'Code Cache', 'DawnCache', 'Crashpad'],
    excludeNodeModules: true,
    excludeGitDirs: true,
    lazyMetadataInNtfs: true,
    backgroundMetadataHydration: true,

    theme: 'system',
    accentColor: '#0078D4',
    backdrop: 'acrylic',
    opacity: 0.92,
    rowDensity: 'comfortable',
    fontSize: 13,
    showIcons: true,
    showFilterChips: true,
    filterChips: DEFAULT_FILTER_CHIPS.map((c) => ({ ...c })),
    showPinnedAndRecent: true,
    showPreviewPane: true,
    previewMaxBytes: 65536,
    visibleColumns: {
      path: true,
      size: true,
      modified: true,
      type: true,
    },
    columnWidths: {
      path: 280,
      size: 92,
      modified: 146,
      type: 108,
    },
    sidebarCollapsed: false,
    previewCollapsed: false,
    showShortcutHints: true,

    pinnedFolders: [],
    recentSearches: [],

    widget: {
      enabled: true,
      locked: false,
      opacity: 0.85,
      bounds: { x: -1, y: -1, width: 360, height: 480 },
      sectionOrder: ['pinned', 'frecent', 'recentSearches', 'drives'],
      sectionVisible: {
        pinned: true,
        frecent: true,
        recentSearches: true,
        drives: true,
      },
      sectionCollapsed: {
        pinned: false,
        frecent: false,
        recentSearches: false,
        drives: false,
      },
    },
  };
}

export const state = {
  settings: createDefaultSettings(),
  systemTheme: 'dark',
  windowMode: 'compact',
  appName: 'Searcher',
  appVersion: '1.0.0',
  githubRepo: '',
  isPortable: false,
  isElevated: false,
  elevatedTaskInstalled: false,
  canInstallElevatedTask: true,
  updateInfo: null,
  updateProgress: null,
  detectedDrives: [],
  indexStatus: {
    phase: 'initializing',
    indexedCount: 0,
    totalVolumes: 0,
    completedVolumes: 0,
    activeLabel: 'Initializing...',
    ready: false,
    hydratedItems: 0,
    totalFileItems: 0,
    metadataHydrating: false,
  },
  hotkeyNotice: '',

  query: '',
  activeChipId: 'all',
  sortBy: 'relevance',
  sortAsc: false,
  requestIdCounter: 0,
  latestSearchRequestId: 0,

  hits: [],
  totalMatches: 0,
  elapsedMs: 0,
  selectedIndex: -1,
  selectedId: 0,
  isSearching: false,

  compactDropdownOpen: false,
  sidebarCollapsed: false,
  previewCollapsed: false,
  lastCompactHeight: 56,

  columnWidths: {
    name: 300,
    path: 280,
    size: 92,
    modified: 146,
    type: 108,
  },

  previewCache: new Map(),
};

export function cloneSettings(settings) {
  return JSON.parse(JSON.stringify(settings));
}

export function mergeSettings(incoming) {
  const base = createDefaultSettings();
  if (!incoming || typeof incoming !== 'object') return base;
  const merged = { ...base, ...incoming };
  if (merged.backdrop !== 'solid') {
    merged.backdrop = 'acrylic';
  }
  merged.expandedBounds = { ...base.expandedBounds, ...(incoming.expandedBounds || {}) };
  merged.hoverActions = { ...base.hoverActions, ...(incoming.hoverActions || {}) };
  merged.visibleColumns = { ...base.visibleColumns, ...(incoming.visibleColumns || {}) };
  const rawWidths = incoming.columnWidths && typeof incoming.columnWidths === 'object' ? incoming.columnWidths : {};
  const clampW = (val, fallback) => {
    const n = Number(val);
    return Number.isFinite(n) ? Math.max(60, Math.min(800, Math.round(n))) : fallback;
  };
  merged.columnWidths = {
    path: clampW(rawWidths.path, base.columnWidths.path),
    size: clampW(rawWidths.size, base.columnWidths.size),
    modified: clampW(rawWidths.modified, base.columnWidths.modified),
    type: clampW(rawWidths.type, base.columnWidths.type),
  };
  merged.sidebarCollapsed = Boolean(incoming.sidebarCollapsed ?? base.sidebarCollapsed);
  merged.previewCollapsed = Boolean(incoming.previewCollapsed ?? base.previewCollapsed);
  merged.checkUpdatesOnStartup = Boolean(incoming.checkUpdatesOnStartup ?? base.checkUpdatesOnStartup);
  merged.dismissedUpdateVersion = typeof incoming.dismissedUpdateVersion === 'string'
    ? incoming.dismissedUpdateVersion
    : '';
  if (Array.isArray(incoming.filterChips) && incoming.filterChips.length > 0) {
    merged.filterChips = incoming.filterChips.map((c) => ({ ...c }));
  }
  if (!Array.isArray(merged.indexedDrives)) merged.indexedDrives = [];
  if (!Array.isArray(merged.extraFolders)) merged.extraFolders = [];
  if (!Array.isArray(merged.excludedPaths)) merged.excludedPaths = [];
  if (!Array.isArray(merged.excludedDirNames)) merged.excludedDirNames = [...base.excludedDirNames];
  if (!Array.isArray(merged.pinnedFolders)) merged.pinnedFolders = [];
  if (!Array.isArray(merged.recentSearches)) merged.recentSearches = [];

  const incomingWidget = incoming.widget && typeof incoming.widget === 'object' ? incoming.widget : {};
  merged.widget = {
    ...base.widget,
    ...incomingWidget,
    bounds: { ...base.widget.bounds, ...(incomingWidget.bounds || {}) },
    sectionVisible: { ...base.widget.sectionVisible, ...(incomingWidget.sectionVisible || {}) },
    sectionCollapsed: { ...base.widget.sectionCollapsed, ...(incomingWidget.sectionCollapsed || {}) },
    sectionOrder: normalizeWidgetSectionOrder(incomingWidget.sectionOrder),
  };
  return merged;
}

export function syncLayoutFromSettings(settings = state.settings) {
  const cw = settings?.columnWidths || {};
  state.columnWidths = {
    ...state.columnWidths,
    path: Number.isFinite(Number(cw.path)) ? Number(cw.path) : 280,
    size: Number.isFinite(Number(cw.size)) ? Number(cw.size) : 92,
    modified: Number.isFinite(Number(cw.modified)) ? Number(cw.modified) : 146,
    type: Number.isFinite(Number(cw.type)) ? Number(cw.type) : 108,
  };
  state.sidebarCollapsed = Boolean(settings?.sidebarCollapsed);
  state.previewCollapsed = Boolean(settings?.previewCollapsed);
}

export function escapeHtml(str) {
  if (str == null) return '';
  return String(str)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;')
    .replace(/'/g, '&#39;');
}

export function formatBytes(bytes) {
  if (bytes == null || bytes < 0 || Number.isNaN(bytes)) return '—';
  if (bytes === 0) return '0 B';
  const units = ['B', 'KB', 'MB', 'GB', 'TB', 'PB'];
  const idx = Math.min(units.length - 1, Math.floor(Math.log(bytes) / Math.log(1024)));
  const val = bytes / Math.pow(1024, idx);
  if (idx === 0) return `${bytes} B`;
  return `${val >= 100 ? val.toFixed(0) : val >= 10 ? val.toFixed(1) : val.toFixed(2)} ${units[idx]}`;
}

export function fileTimeToDate(value) {
  if (!value) return null;
  if (typeof value === 'string') {
    if (/^\d+$/.test(value)) {
      value = Number(value);
    } else {
      const parsed = new Date(value);
      return Number.isNaN(parsed.getTime()) ? null : parsed;
    }
  }
  if (typeof value !== 'number' || value <= 0) return null;

  // Windows FILETIME (100ns ticks since 1601-01-01) is ~1.3e17 today
  if (value > 1e14) {
    const msSinceUnix = value / 10000 - 11644473600000;
    if (msSinceUnix <= 0) return null;
    return new Date(msSinceUnix);
  }
  // Unix seconds vs milliseconds
  if (value < 1e11) {
    return new Date(value * 1000);
  }
  return new Date(value);
}

const dateFormatter = new Intl.DateTimeFormat(undefined, {
  year: 'numeric',
  month: 'short',
  day: '2-digit',
  hour: '2-digit',
  minute: '2-digit',
});

export function formatFileTime(value) {
  const dt = fileTimeToDate(value);
  if (!dt || Number.isNaN(dt.getTime())) return '—';
  return dateFormatter.format(dt);
}

export function formatAttributes(attrs) {
  if (!attrs && attrs !== 0) return '—';
  const flags = [];
  if (attrs & 0x10) flags.push('Directory');
  if (attrs & 0x1) flags.push('Read-only');
  if (attrs & 0x2) flags.push('Hidden');
  if (attrs & 0x4) flags.push('System');
  if (attrs & 0x20) flags.push('Archive');
  if (attrs & 0x400) flags.push('Reparse');
  if (attrs & 0x800) flags.push('Compressed');
  return flags.length ? flags.join(', ') : 'Normal';
}

export function getDisplayType(hit) {
  if (!hit) return '';
  if (hit.isDir) return 'Folder';
  const ext = (hit.ext || '').replace(/^\./, '').toUpperCase();
  return ext ? `${ext} File` : 'File';
}

export function getIconUrl(hit, size = 'sm') {
  const rawExt = (hit.ext || '').replace(/^\./, '').toLowerCase();
  const dir = hit.isDir ? 1 : 0;
  const fullPath = String(hit.fullPath || '');
  const isDriveRoot = /^[a-zA-Z]:\\?$/.test(fullPath);
  const perFileExt = rawExt === 'exe' || rawExt === 'lnk' || rawExt === 'ico' || rawExt === 'url';
  const extParam = encodeURIComponent(rawExt);
  let url = `https://searcher.localhost/icon?ext=${extParam}&dir=${dir}&size=${size}`;
  if ((isDriveRoot || (!hit.isDir && perFileExt)) && fullPath) {
    url += `&path=${encodeURIComponent(fullPath)}`;
  }
  return url;
}

export function isPathPinned(fullPath) {
  if (!fullPath) return false;
  const norm = fullPath.toLowerCase();
  return (state.settings.pinnedFolders || []).some((p) => (p.path || '').toLowerCase() === norm);
}

export function getActiveChip() {
  const chips = state.settings.filterChips || [];
  return chips.find((c) => c.id === state.activeChipId && c.enabled !== false) || chips[0] || null;
}

export function getRowHeight(mode = state.windowMode, density = state.settings.rowDensity) {
  if (mode === 'compact' || mode === 'widget') {
    if (density === 'compact') return 40;
    if (density === 'spacious') return 52;
    return 46;
  }
  if (density === 'compact') return 34;
  if (density === 'spacious') return 50;
  return 40;
}

function parseHexColor(hex) {
  const clean = String(hex || '#0078D4').trim().replace(/^#/, '');
  if (!/^[0-9a-fA-F]{6}$/.test(clean)) return { r: 0, g: 120, b: 212 };
  return {
    r: parseInt(clean.slice(0, 2), 16),
    g: parseInt(clean.slice(2, 4), 16),
    b: parseInt(clean.slice(4, 6), 16),
  };
}

function clampByte(n) {
  return Math.max(0, Math.min(255, Math.round(n)));
}

export function applyThemeAndAppearance(overrideSettings = null) {
  const s = overrideSettings || state.settings;
  const effectiveTheme = s.theme === 'system' ? state.systemTheme : s.theme;
  const theme = effectiveTheme === 'light' ? 'light' : 'dark';
  const body = document.body;
  const root = document.documentElement;

  body.setAttribute('data-theme', theme);

  body.classList.remove('mode-compact', 'mode-expanded', 'mode-widget');
  const modeClass = state.windowMode === 'expanded'
    ? 'mode-expanded'
    : (state.windowMode === 'widget' ? 'mode-widget' : 'mode-compact');
  body.classList.add(modeClass);

  body.classList.remove('backdrop-mica', 'backdrop-acrylic', 'backdrop-solid');
  body.classList.add(s.backdrop === 'solid' ? 'backdrop-solid' : 'backdrop-acrylic');

  body.classList.remove('density-compact', 'density-comfortable', 'density-spacious');
  const density = ['compact', 'comfortable', 'spacious'].includes(s.rowDensity) ? s.rowDensity : 'comfortable';
  body.classList.add(`density-${density}`);

  body.classList.toggle('hide-icons', !s.showIcons);
  body.classList.toggle('hide-hints', !s.showShortcutHints);

  const vc = s.visibleColumns || {};
  body.classList.toggle('hide-col-path', vc.path === false);
  body.classList.toggle('hide-col-size', vc.size === false);
  body.classList.toggle('hide-col-modified', vc.modified === false);
  body.classList.toggle('hide-col-type', vc.type === false);

  const ha = s.hoverActions || {};
  body.classList.toggle('hide-act-open', ha.open === false);
  body.classList.toggle('hide-act-reveal', ha.reveal === false);
  body.classList.toggle('hide-act-copypath', ha.copyPath === false);
  body.classList.toggle('hide-act-terminal', !ha.terminal);

  // Normalize opacity: support either 0.0..1.0 or 1..100 safely
  let rawOp = Number(s.opacity);
  if (Number.isNaN(rawOp)) rawOp = 0.92;
  if (rawOp > 1) rawOp = rawOp / 100;
  const opacity = Math.max(0.55, Math.min(1, rawOp));

  let rawWidgetOp = Number(s.widget?.opacity);
  if (Number.isNaN(rawWidgetOp)) rawWidgetOp = 0.85;
  if (rawWidgetOp > 1) rawWidgetOp = rawWidgetOp / 100;
  const widgetOpacity = Math.max(0.25, Math.min(1, rawWidgetOp));

  const fontSize = Math.max(11, Math.min(18, Number(s.fontSize) || 13));
  const rowHeight = getRowHeight(state.windowMode, density);

  const { r, g, b } = parseHexColor(s.accentColor);
  const hoverFactor = theme === 'dark' ? 1.15 : 0.88;
  const hr = clampByte(r * hoverFactor);
  const hg = clampByte(g * hoverFactor);
  const hb = clampByte(b * hoverFactor);
  const luminance = (0.299 * r + 0.587 * g + 0.114 * b) / 255;

  // Map slider opacity into frosted-glass tint alpha so Acrylic desktop blur shines through cleanly
  const widgetTintAlpha = theme === 'dark'
    ? (0.04 + 0.68 * Math.pow(widgetOpacity, 3.8))
    : (0.14 + 0.72 * Math.pow(widgetOpacity, 2.8));
  const winTintAlpha = theme === 'dark'
    ? (0.06 + 0.72 * Math.pow(opacity, 3.6))
    : (0.20 + 0.70 * Math.pow(opacity, 2.5));
  const winSettingsTintAlpha = Math.min(0.92, winTintAlpha + (theme === 'dark' ? 0.18 : 0.14));

  root.style.setProperty('--accent', `rgb(${r}, ${g}, ${b})`);
  root.style.setProperty('--accent-rgb', `${r}, ${g}, ${b}`);
  root.style.setProperty('--accent-hover', `rgb(${hr}, ${hg}, ${hb})`);
  root.style.setProperty('--accent-subtle', `rgba(${r}, ${g}, ${b}, ${theme === 'dark' ? 0.24 : 0.14})`);
  root.style.setProperty('--accent-fg', luminance > 0.62 ? '#111111' : '#ffffff');
  root.style.setProperty('--win-opacity', String(opacity));
  root.style.setProperty('--widget-opacity', String(widgetOpacity));
  root.style.setProperty('--win-tint-alpha', winTintAlpha.toFixed(3));
  root.style.setProperty('--win-settings-tint-alpha', winSettingsTintAlpha.toFixed(3));
  root.style.setProperty('--widget-tint-alpha', widgetTintAlpha.toFixed(3));
  root.style.setProperty('--font-size', `${fontSize}px`);
  root.style.setProperty('--row-height', `${rowHeight}px`);

  // Column widths
  root.style.setProperty('--col-path-w', `${state.columnWidths.path}px`);
  root.style.setProperty('--col-size-w', `${state.columnWidths.size}px`);
  root.style.setProperty('--col-modified-w', `${state.columnWidths.modified}px`);
  root.style.setProperty('--col-type-w', `${state.columnWidths.type}px`);
}

let toastIdCounter = 0;

export function showToast(message, kind = 'info', durationMs = 2600) {
  const container = document.getElementById('toast-container');
  if (!container || !message) return;

  const toast = document.createElement('div');
  toast.className = `toast toast-${kind}`;
  toast.dataset.toastId = String(++toastIdCounter);
  toast.textContent = message;
  container.appendChild(toast);

  requestAnimationFrame(() => toast.classList.add('visible'));

  setTimeout(() => {
    toast.classList.remove('visible');
    setTimeout(() => toast.remove(), 220);
  }, durationMs);
}
