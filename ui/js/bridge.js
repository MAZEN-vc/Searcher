// IPC Bridge communicating with the native WebView2 host over window.chrome.webview

const pendingRequests = new Map();
const eventListeners = new Map();
let nextReqId = 1;
let initializedListener = false;

function getWebView() {
  return window.chrome && window.chrome.webview ? window.chrome.webview : null;
}

function ensureMessageListener() {
  if (initializedListener) return;
  initializedListener = true;

  const wv = getWebView();
  if (!wv) return;

  wv.addEventListener('message', (ev) => {
    let msg = ev.data;
    if (typeof msg === 'string') {
      try {
        msg = JSON.parse(msg);
      } catch (err) {
        console.error('[bridge] Failed to parse message:', err);
        return;
      }
    }
    if (!msg || typeof msg !== 'object') return;

    if (msg.type === 'response') {
      const entry = pendingRequests.get(msg.reqId);
      if (!entry) return;
      pendingRequests.delete(msg.reqId);
      clearTimeout(entry.timer);
      if (msg.ok) {
        entry.resolve(msg.data ?? {});
      } else {
        entry.reject(new Error(msg.error || 'Native request failed'));
      }
      return;
    }

    if (msg.type === 'event' && msg.event) {
      const handlers = eventListeners.get(msg.event);
      if (handlers) {
        for (const fn of handlers) {
          try {
            fn(msg.data ?? {});
          } catch (err) {
            console.error(`[bridge] Event handler error (${msg.event}):`, err);
          }
        }
      }
    }
  });
}

function postRaw(type, payload = {}) {
  ensureMessageListener();
  const reqId = nextReqId++;
  const envelope = { type, reqId, payload };
  const wv = getWebView();
  if (!wv) {
    return { reqId, available: false };
  }
  wv.postMessage(envelope);
  return { reqId, available: true };
}

export function send(type, payload = {}) {
  postRaw(type, payload);
}

export function request(type, payload = {}, timeoutMs = 20000) {
  ensureMessageListener();
  const wv = getWebView();
  if (!wv) {
    return Promise.reject(new Error('WebView2 bridge unavailable'));
  }

  return new Promise((resolve, reject) => {
    const reqId = nextReqId++;
    const timer = timeoutMs > 0
      ? setTimeout(() => {
          pendingRequests.delete(reqId);
          reject(new Error(`IPC timeout for "${type}"`));
        }, timeoutMs)
      : null;

    pendingRequests.set(reqId, { resolve, reject, timer });
    wv.postMessage({ type, reqId, payload });
  });
}

export function on(eventName, handler) {
  ensureMessageListener();
  let set = eventListeners.get(eventName);
  if (!set) {
    set = new Set();
    eventListeners.set(eventName, set);
  }
  set.add(handler);
  return () => {
    set.delete(handler);
  };
}

export function hasNativeBridge() {
  return Boolean(getWebView());
}

export const bridge = {
  init() {
    return request('init', {}, 15000);
  },

  search({ requestId, query, chipQuery = '', sortBy = 'relevance', sortAsc = false }) {
    send('search', { requestId, query, chipQuery, sortBy, sortAsc });
  },

  requestMetadata(ids) {
    if (!ids || ids.length === 0) return Promise.resolve({ items: [] });
    return request('requestMetadata', { ids }, 10000);
  },

  action({ action, id = 0, fullPath = '', isDir = false }) {
    return request('action', { action, id, fullPath, isDir }, 30000);
  },

  preview(id, fullPath = '') {
    return request('preview', { id, fullPath }, 15000);
  },

  saveSettings(settings) {
    return request('saveSettings', { settings }, 15000);
  },

  resetSettings() {
    return request('resetSettings', {}, 15000);
  },

  exportSettings() {
    return request('exportSettings', {}, 10000);
  },

  importSettings(jsonText) {
    return request('importSettings', { jsonText }, 15000);
  },

  pickFolder(title = 'Select Folder') {
    // User can browse folders indefinitely, so disable short timeout
    return request('pickFolder', { title }, 0);
  },

  rebuildIndex() {
    return request('rebuildIndex', {}, 15000);
  },

  clearFrecency() {
    return request('clearFrecency', {}, 10000);
  },

  addRecentSearch(query) {
    send('addRecentSearch', { query });
  },

  togglePin(path, label = '') {
    return request('togglePin', { path, label }, 10000);
  },

  setWindowMode(mode) {
    return request('setWindowMode', { mode }, 10000);
  },

  resizeCompact(height) {
    send('resizeCompact', { height: Math.round(height) });
  },

  windowControl(op) {
    send('windowControl', { op });
  },

  setupElevatedTask() {
    return request('setupElevatedTask', {}, 60000);
  },

  removeElevatedTask() {
    return request('removeElevatedTask', {}, 60000);
  },

  relaunchElevated() {
    return request('relaunchElevated', {}, 30000);
  },

  getFrecent(limit = 8) {
    return request('getFrecent', { limit }, 10000);
  },

  getDrives() {
    return request('getDrives', {}, 10000);
  },

  copyText(text) {
    return request('copyText', { text: String(text ?? '') }, 10000);
  },

  statPath(path) {
    return request('statPath', { path: String(path ?? '') }, 10000);
  },

  widgetControl(payload) {
    return request('widgetControl', payload, 10000);
  },

  checkForUpdates() {
    return request('checkForUpdates', {}, 30000);
  },

  installUpdate(info = {}) {
    const clean = info && typeof info === 'object' ? info : {};
    // Download + SHA-256 verification may take longer on slow connections
    return request('installUpdate', { ...clean, info: clean }, 0);
  },

  openExternalUrl(url) {
    return request('openExternalUrl', { url: String(url ?? '') }, 10000);
  },

  on,
  hasNativeBridge,
};
