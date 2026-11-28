// Safe recursive-descent Quick Calculator, Unit Converter, and Direct Path detector

const STORAGE_UNITS = {
  b: { category: 'storage', factor: 1, label: 'B' },
  kb: { category: 'storage', factor: 1e3, label: 'KB' },
  mb: { category: 'storage', factor: 1e6, label: 'MB' },
  gb: { category: 'storage', factor: 1e9, label: 'GB' },
  tb: { category: 'storage', factor: 1e12, label: 'TB' },
  kib: { category: 'storage', factor: 1024, label: 'KiB' },
  mib: { category: 'storage', factor: 1024 ** 2, label: 'MiB' },
  gib: { category: 'storage', factor: 1024 ** 3, label: 'GiB' },
  tib: { category: 'storage', factor: 1024 ** 4, label: 'TiB' },
};

const LENGTH_UNITS = {
  mm: { category: 'length', factor: 0.001, label: 'mm' },
  cm: { category: 'length', factor: 0.01, label: 'cm' },
  m: { category: 'length', factor: 1, label: 'm' },
  km: { category: 'length', factor: 1000, label: 'km' },
  in: { category: 'length', factor: 0.0254, label: 'in' },
  ft: { category: 'length', factor: 0.3048, label: 'ft' },
  yd: { category: 'length', factor: 0.9144, label: 'yd' },
  mi: { category: 'length', factor: 1609.344, label: 'mi' },
};

const WEIGHT_UNITS = {
  g: { category: 'weight', factor: 1, label: 'g' },
  kg: { category: 'weight', factor: 1000, label: 'kg' },
  oz: { category: 'weight', factor: 28.349523125, label: 'oz' },
  lb: { category: 'weight', factor: 453.59237, label: 'lb' },
};

const TEMP_UNITS = {
  c: { category: 'temp', label: '°C' },
  f: { category: 'temp', label: '°F' },
  k: { category: 'temp', label: 'K' },
};

const ALL_UNITS = {
  ...STORAGE_UNITS,
  ...LENGTH_UNITS,
  ...WEIGHT_UNITS,
  ...TEMP_UNITS,
};

const CONSTANTS = {
  pi: Math.PI,
  e: Math.E,
};

const UNARY_FUNCS = {
  sqrt: (x) => (x < 0 ? NaN : Math.sqrt(x)),
  abs: (x) => Math.abs(x),
  round: (x) => Math.round(x),
  floor: (x) => Math.floor(x),
  ceil: (x) => Math.ceil(x),
  sin: (x) => Math.sin(x),
  cos: (x) => Math.cos(x),
  tan: (x) => Math.tan(x),
  log: (x) => (x <= 0 ? NaN : Math.log10(x)),
  ln: (x) => (x <= 0 ? NaN : Math.log(x)),
};

const VARIADIC_FUNCS = {
  min: (...args) => Math.min(...args),
  max: (...args) => Math.max(...args),
};

const MAX_EXPR_LENGTH = 256;
const MAX_RECURSION_DEPTH = 32;

function tokenize(expr) {
  if (typeof expr !== 'string' || expr.length === 0 || expr.length > MAX_EXPR_LENGTH) {
    return null;
  }
  const tokens = [];
  let i = 0;
  const n = expr.length;

  while (i < n) {
    const ch = expr[i];
    if (/\s/.test(ch)) {
      i++;
      continue;
    }

    if ('+-*/%^(),'.includes(ch)) {
      tokens.push({ type: 'punct', value: ch });
      i++;
      continue;
    }

    if (ch === '0' && (expr[i + 1] === 'x' || expr[i + 1] === 'X')) {
      const m = expr.slice(i).match(/^0[xX][0-9a-fA-F]+/);
      if (!m) return null;
      const nextCh = expr[i + m[0].length] || '';
      if (/[a-zA-Z0-9_.]/.test(nextCh)) return null;
      const val = parseInt(m[0], 16);
      if (!Number.isFinite(val)) return null;
      tokens.push({ type: 'number', value: val, raw: m[0] });
      i += m[0].length;
      continue;
    }

    if ((ch >= '0' && ch <= '9') || ch === '.') {
      const m = expr.slice(i).match(/^(?:\d+(?:\.\d+)?|\.\d+)(?:[eE][+-]?\d+)?/);
      if (!m) return null;
      const nextCh = expr[i + m[0].length] || '';
      if (/[a-zA-Z0-9_.]/.test(nextCh)) return null;
      const val = Number(m[0]);
      if (!Number.isFinite(val)) return null;
      tokens.push({ type: 'number', value: val, raw: m[0] });
      i += m[0].length;
      continue;
    }

    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch === '_') {
      const m = expr.slice(i).match(/^[a-zA-Z_][a-zA-Z0-9_]*/);
      if (!m) return null;
      tokens.push({ type: 'ident', value: m[0].toLowerCase() });
      i += m[0].length;
      continue;
    }

    return null;
  }

  return tokens;
}

function evaluateExpression(expr) {
  const tokens = tokenize(expr);
  if (!tokens || tokens.length === 0) return null;

  let pos = 0;
  let depth = 0;
  let hasBinaryOp = false;
  let hasFunctionCall = false;

  const peek = () => tokens[pos] || null;
  const consume = () => tokens[pos++];

  function withDepth(fn) {
    if (depth >= MAX_RECURSION_DEPTH) return null;
    depth++;
    try {
      return fn();
    } finally {
      depth--;
    }
  }

  function parseExpression() {
    return withDepth(() => parseAddSub());
  }

  function parseAddSub() {
    let left = parseMulDiv();
    if (left === null) return null;
    while (true) {
      const tok = peek();
      if (!tok || tok.type !== 'punct' || (tok.value !== '+' && tok.value !== '-')) break;
      hasBinaryOp = true;
      consume();
      const right = parseMulDiv();
      if (right === null) return null;
      left = tok.value === '+' ? left + right : left - right;
      if (!Number.isFinite(left)) return null;
    }
    return left;
  }

  function parseMulDiv() {
    let left = parseUnary();
    if (left === null) return null;
    while (true) {
      const tok = peek();
      if (!tok || tok.type !== 'punct' || (tok.value !== '*' && tok.value !== '/' && tok.value !== '%')) break;
      hasBinaryOp = true;
      consume();
      const right = parseUnary();
      if (right === null) return null;
      if (tok.value === '*') {
        left = left * right;
      } else if (tok.value === '/') {
        if (right === 0) return null;
        left = left / right;
      } else {
        if (right === 0) return null;
        left = left % right;
      }
      if (!Number.isFinite(left)) return null;
    }
    return left;
  }

  function parseUnary() {
    const tok = peek();
    if (tok && tok.type === 'punct' && (tok.value === '+' || tok.value === '-')) {
      return withDepth(() => {
        consume();
        const val = parseUnary();
        if (val === null) return null;
        return tok.value === '-' ? -val : val;
      });
    }
    return parsePower();
  }

  function parsePower() {
    const base = parsePrimary();
    if (base === null) return null;
    const tok = peek();
    if (tok && tok.type === 'punct' && tok.value === '^') {
      return withDepth(() => {
        hasBinaryOp = true;
        consume();
        const exp = parseUnary();
        if (exp === null) return null;
        const val = Math.pow(base, exp);
        return Number.isFinite(val) ? val : null;
      });
    }
    return base;
  }

  function parsePrimary() {
    const tok = peek();
    if (!tok) return null;

    if (tok.type === 'number') {
      consume();
      return tok.value;
    }

    if (tok.type === 'punct' && tok.value === '(') {
      consume();
      const inner = parseExpression();
      if (inner === null) return null;
      const close = peek();
      if (!close || close.type !== 'punct' || close.value !== ')') return null;
      consume();
      return inner;
    }

    if (tok.type === 'ident') {
      const name = consume().value;
      const next = peek();
      if (next && next.type === 'punct' && next.value === '(') {
        hasFunctionCall = true;
        consume();
        const args = [];
        const firstCheck = peek();
        if (!firstCheck) return null;
        if (!(firstCheck.type === 'punct' && firstCheck.value === ')')) {
          const firstArg = parseExpression();
          if (firstArg === null) return null;
          args.push(firstArg);
          while (true) {
            const sep = peek();
            if (!sep || sep.type !== 'punct' || sep.value !== ',') break;
            consume();
            const arg = parseExpression();
            if (arg === null) return null;
            args.push(arg);
          }
        }
        const close = peek();
        if (!close || close.type !== 'punct' || close.value !== ')') return null;
        consume();

        if (Object.prototype.hasOwnProperty.call(UNARY_FUNCS, name)) {
          if (args.length !== 1) return null;
          const out = UNARY_FUNCS[name](args[0]);
          return Number.isFinite(out) ? out : null;
        }
        if (Object.prototype.hasOwnProperty.call(VARIADIC_FUNCS, name)) {
          if (args.length < 1) return null;
          const out = VARIADIC_FUNCS[name](...args);
          return Number.isFinite(out) ? out : null;
        }
        return null;
      }

      if (Object.prototype.hasOwnProperty.call(CONSTANTS, name)) {
        return CONSTANTS[name];
      }
      return null;
    }

    return null;
  }

  const value = parseExpression();
  if (value === null || pos !== tokens.length || !Number.isFinite(value)) {
    return null;
  }

  return { value, hasBinaryOp, hasFunctionCall };
}

function convertTemperature(value, fromUnit, toUnit) {
  if (fromUnit === toUnit) return value;
  let celsius;
  if (fromUnit === 'c') celsius = value;
  else if (fromUnit === 'f') celsius = ((value - 32) * 5) / 9;
  else if (fromUnit === 'k') celsius = value - 273.15;
  else return null;

  if (toUnit === 'c') return celsius;
  if (toUnit === 'f') return (celsius * 9) / 5 + 32;
  if (toUnit === 'k') return celsius + 273.15;
  return null;
}

function tryEvaluateConversion(expr) {
  const m = expr.match(/^(.+?)(?:\s+|(?<=[\d.)]))([a-zA-Z]+)\s+(to|in)\s+([a-zA-Z]+)$/i);
  if (!m) return null;

  const lhsExpr = m[1].trim();
  const fromKey = m[2].toLowerCase();
  const toKey = m[4].toLowerCase();

  const fromMeta = ALL_UNITS[fromKey];
  const toMeta = ALL_UNITS[toKey];
  if (!fromMeta || !toMeta || fromMeta.category !== toMeta.category) {
    return null;
  }

  const parsedLhs = evaluateExpression(lhsExpr);
  if (!parsedLhs) return null;

  let converted;
  if (fromMeta.category === 'temp') {
    converted = convertTemperature(parsedLhs.value, fromKey, toKey);
  } else {
    converted = (parsedLhs.value * fromMeta.factor) / toMeta.factor;
  }
  if (converted === null || !Number.isFinite(converted)) return null;

  return {
    srcValue: parsedLhs.value,
    value: converted,
    fromLabel: fromMeta.label,
    toLabel: toMeta.label,
  };
}

function cleanNumber(n) {
  if (!Number.isFinite(n)) return null;
  if (n === 0) return 0;
  if (Number.isInteger(n) && Math.abs(n) <= Number.MAX_SAFE_INTEGER) {
    return n;
  }
  const rounded = Number(n.toPrecision(12));
  return rounded === 0 ? 0 : rounded;
}

const displayNumFormatter = new Intl.NumberFormat('en-US', {
  maximumFractionDigits: 10,
});

function formatDisplayNumber(n) {
  if (n === 0) return '0';
  const abs = Math.abs(n);
  if (abs >= 1e15 || abs < 1e-6) {
    return n.toExponential(6).replace(/\.?0+e/, 'e');
  }
  return displayNumFormatter.format(n);
}

function looksLikeDate(str) {
  const s = str.trim();
  if (/^\d{4}[-/]\d{1,2}(?:[-/]\d{1,2})?$/.test(s)) return true;
  if (/^\d{1,2}[-/]\d{1,2}[-/]\d{2,4}$/.test(s)) return true;
  return false;
}

/**
 * Evaluates arithmetic expressions or unit conversions safely without eval.
 * @param {string} rawQuery
 * @returns {{ explicit: boolean, expr: string, rawValue: string, formatted: string, detail: string } | null}
 */
export function evaluateQuickCalc(rawQuery) {
  try {
    if (typeof rawQuery !== 'string') return null;
    const trimmed = rawQuery.trim();
    if (!trimmed || trimmed.length > MAX_EXPR_LENGTH) return null;

    const explicit = trimmed.startsWith('=');
    const expr = explicit ? trimmed.slice(1).trim() : trimmed;
    if (!expr || expr.length > MAX_EXPR_LENGTH) return null;

    if (!explicit && looksLikeDate(expr)) {
      return null;
    }

    const conv = tryEvaluateConversion(expr);
    if (conv) {
      const cleanOut = cleanNumber(conv.value);
      const cleanSrc = cleanNumber(conv.srcValue);
      if (cleanOut === null || cleanSrc === null) return null;
      return {
        explicit,
        expr,
        rawValue: String(cleanOut),
        formatted: `${formatDisplayNumber(cleanOut)} ${conv.toLabel}`,
        detail: `${formatDisplayNumber(cleanSrc)} ${conv.fromLabel} → ${conv.toLabel}`,
      };
    }

    const parsed = evaluateExpression(expr);
    if (!parsed) return null;

    if (!explicit && !parsed.hasBinaryOp && !parsed.hasFunctionCall) {
      return null;
    }

    const clean = cleanNumber(parsed.value);
    if (clean === null) return null;

    const formatted = formatDisplayNumber(clean);
    let detail = `${expr} =`;
    if (/0x[0-9a-f]+/i.test(expr) && Number.isInteger(clean) && clean >= 0 && clean <= 0xffffffff) {
      detail = `${expr}  •  0x${clean.toString(16).toUpperCase()}`;
    }

    return {
      explicit,
      expr,
      rawValue: String(clean),
      formatted,
      detail,
    };
  } catch {
    return null;
  }
}

/**
 * Detects an absolute Windows drive or UNC path candidate from a search query.
 * @param {string} rawQuery
 * @returns {string | null}
 */
export function extractDirectPathCandidate(rawQuery) {
  if (typeof rawQuery !== 'string') return null;
  let s = rawQuery.trim();
  if (!s) return null;

  if (s.length >= 2 && s.startsWith('"') && s.endsWith('"')) {
    s = s.slice(1, -1).trim();
  }
  if (!s) return null;

  s = s.replace(/\//g, '\\');
  if (/^[a-zA-Z]:([\\/].*)?$/.test(s) || /^\\\\[^\\]+\\[^\\]+.*$/.test(s)) {
    return s;
  }
  return null;
}
