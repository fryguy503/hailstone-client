'use strict';

/**
 * Pure (vscode-free) TLO catalogue logic: chain parsing, member resolution,
 * completion and hover text. Shared by extension.js and test/tlo.test.js.
 */

const SMALL = new Set(['int', 'float', 'string', 'bool']);

class Catalog {
  constructor(data) {
    this.roots = data.roots || [];
    this.types = data.types || {};
    this._rootMap = new Map();
    for (const r of this.roots) this._rootMap.set(r.name.toLowerCase(), r);
    this._memberCache = new Map();
  }

  static fromJson(text) {
    return new Catalog(JSON.parse(text));
  }

  describe(gives) {
    if (!gives) return 'a value (int, float, string or bool)';
    if (SMALL.has(gives)) return gives;
    return gives;
  }

  root(name) {
    return this._rootMap.get(String(name).toLowerCase()) || null;
  }

  /** All members of a type, own first then inherited, own shadows inherited. */
  members(typeName) {
    const key = String(typeName).toLowerCase();
    if (this._memberCache.has(key)) return this._memberCache.get(key);
    const seen = new Set();
    const out = [];
    const walk = (tn, depth) => {
      if (depth > 8) return;
      const t = this.types[tn] || this.types[key];
      if (!t) return;
      for (const m of t.members || []) {
        const k = m.name.toLowerCase();
        const prev = out.find((o) => o.name.toLowerCase() === k);
        if (prev) {
          // An untyped note row ("Name, Level, ... | | shared note") in a
          // derived type must not erase the inherited result type.
          if (!prev.gives && m.gives) prev.gives = m.gives;
          if (m.doc && !(prev.doc || '').includes(m.doc)) {
            prev.doc = (prev.doc ? prev.doc + ' ' : '') + m.doc;
          }
          continue;
        }
        seen.add(k);
        out.push({ ...m, from: tn });
      }
      for (const base of t.inherits || []) walk(base, depth + 1);
    };
    walk(key, 0);
    this._memberCache.set(key, out);
    return out;
  }

  member(typeName, memberName) {
    const want = String(memberName).toLowerCase();
    return this.members(typeName).find((m) => m.name.toLowerCase() === want) || null;
  }

  /** "Me.Buff[1]" -> "Me.Buff" (drops the index of each segment). */
  static stripIndex(seg) {
    return String(seg).split('[')[0];
  }

  /** Split "Me.Inventory[head].Item" -> ["Me", "Inventory[head]", "Item"]. */
  static splitChain(text) {
    const segs = [];
    let cur = '';
    let depth = 0;
    for (const ch of String(text)) {
      if (ch === '[') depth++;
      else if (ch === ']') depth = Math.max(0, depth - 1);
      if (ch === '.' && depth === 0) {
        segs.push(cur);
        cur = '';
      } else {
        cur += ch;
      }
    }
    segs.push(cur);
    return segs;
  }

  /**
   * Resolve the chain typed up to the cursor, e.g. "Me.Inv" or "Target." .
   * Returns {segs, partial, type} where type is the type whose members the
   * partial segment completes against (null when the chain cannot go deeper).
   * `type` is '' for the root list.
   */
  resolvePrefix(text) {
    const segs = Catalog.splitChain(text);
    const partial = segs.pop();
    if (segs.length === 0 || (segs.length === 1 && !text.includes('.'))) {
      return { segs, partial, type: '' };
    }
    const root = this.root(Catalog.stripIndex(segs[0]));
    if (!root || !root.gives) return { segs, partial, type: null };
    let curType = root.gives;
    for (const seg of segs.slice(1)) {
      if (!curType) return { segs, partial, type: null };
      const m = this.member(curType, Catalog.stripIndex(seg));
      if (!m) return { segs, partial, type: null };
      curType = m.gives;
    }
    return { segs, partial, type: curType };
  }

  /** Completions for the text typed after "${" up to the cursor. */
  complete(text, policy) {
    const { segs, partial, type } = this.resolvePrefix(text);
    const low = partial.toLowerCase();
    if (type === '') {
      return this.roots
        .filter((r) => r.name.toLowerCase().startsWith(low) && (!policy || policy.allows(r.name)))
        .map((r) => ({
          name: r.name,
          kind: 'root',
          gives: r.gives,
          index: !!r.index,
          doc: r.doc,
          path: r.name,
        }));
    }
    if (!type) return [];
    const chain = text.trim().replace(/\.$/, '');
    return this.members(type)
      .filter((m) => m.name.toLowerCase().startsWith(low))
      .map((m) => ({
        name: m.name,
        kind: 'member',
        gives: m.gives,
        index: !!m.index,
        doc: m.doc,
        path: chain + '.' + m.name,
      }));
  }

  /** Resolve a full chain (no trailing dot) for hover. */
  resolveFull(text) {
    const segs = Catalog.splitChain(text);
    if (!segs.length || !segs[0]) return null;
    const root = this.root(Catalog.stripIndex(segs[0]));
    if (!root) return null;
    let curType = root.gives;
    let last = { root };
    for (const seg of segs.slice(1)) {
      if (!seg || !curType) return null;
      const m = this.member(curType, Catalog.stripIndex(seg));
      if (!m) return null;
      last = { member: m, type: curType };
      curType = m.gives;
    }
    return { root, last, tail: curType };
  }

  /**
   * Find the TLO text typed after an unclosed "${" before the cursor.
   * Returns null when the cursor is not inside a ${...} expression.
   */
  static tloContextBefore(prefix) {
    const s = String(prefix);
    let pos = s.length;
    // Find the innermost unclosed "${".
    let depth = 0;
    let start = -1;
    for (let i = s.length - 1; i >= 0; i--) {
      const ch = s[i];
      if (ch === '}') {
        depth++;
      } else if (ch === '{' && i > 0 && s[i - 1] === '$') {
        if (depth === 0) {
          start = i - 1;
          break;
        }
        depth--;
      }
    }
    if (start < 0) return null;
    pos = s.length;
    return s.slice(start + 2, pos);
  }
}

/**
 * Server-policy TLO rules, mirroring TloRules in src/plugin/policy.h/.cpp:
 * the server normally allows every root, a `block` list denies unless the
 * root is in `allow` (`default = false`), and `addon_allow` grants a named
 * add-on access to specific roots even when blocked.
 */
class Policy {
  constructor() {
    this.defaultAllow = true;
    this.allow = new Set();
    this.block = new Set();
    this.addonAllow = new Map();
  }

  allows(name, addon) {
    const k = String(name).toLowerCase();
    if (!this.block.has(k) && (this.defaultAllow || this.allow.has(k))) return true;
    const a = String(addon || '').toLowerCase();
    const grant = a ? this.addonAllow.get(a) : null;
    return !!grant && grant.has(k);
  }

  /** Parse the [tlos] section of a Hailstone server .cfg. */
  static parse(text) {
    const p = new Policy();
    let section = '';
    const list = (v) => v.split(/[\s,]+/).filter(Boolean).map((x) => x.toLowerCase());
    for (const raw of String(text).split(/\r?\n/)) {
      const cut = raw.replace(/\s[#;].*$/, '').trim();
      if (!cut || cut[0] === '#' || cut[0] === ';') continue;
      const sec = cut.match(/^\[([^\]]+)\]$/);
      if (sec) { section = sec[1].trim().toLowerCase(); continue; }
      if (section !== 'tlos') continue;
      const eq = cut.indexOf('=');
      if (eq < 0) continue;
      const key = cut.slice(0, eq).trim().toLowerCase();
      const val = cut.slice(eq + 1).trim();
      if (key === 'default') {
        p.defaultAllow = /^allow$/i.test(val);
      } else if (key === 'allow') {
        for (const n of list(val)) p.allow.add(n);
      } else if (key === 'block') {
        for (const n of list(val)) p.block.add(n);
      } else if (key === 'addon_allow' || key === 'addon-allow') {
        for (const tok of val.split(/[\s,]+/).filter(Boolean)) {
          const i = tok.indexOf(':');
          if (i <= 0) continue;
          const who = tok.slice(0, i).toLowerCase();
          const tlo = tok.slice(i + 1).toLowerCase();
          if (!p.addonAllow.has(who)) p.addonAllow.set(who, new Set());
          p.addonAllow.get(who).add(tlo);
        }
      }
    }
    return p;
  }
}

function mergeRegistry(base, dump) {
  const data = {
    version: base.version || 1,
    source: base.source || '',
    roots: (base.roots || []).map((r) => ({ ...r })),
    types: {},
  };
  for (const [k, t] of Object.entries(base.types || {})) {
    data.types[k] = { ...t, inherits: [...(t.inherits || [])], members: (t.members || []).map((m) => ({ ...m })) };
  }
  for (const r of dump.roots || []) {
    const k = String(r.name).toLowerCase();
    let cur = data.roots.find((x) => x.name.toLowerCase() === k);
    if (!cur) {
      const doc = r.doc || (r.origin && r.origin !== 'builtin'
        ? 'Added by an add-on at load time (' + r.origin + ').'
        : '');
      data.roots.push({
        name: r.name,
        gives: r.gives || null,
        index: r.index || '',
        doc,
        origin: r.origin || 'builtin',
      });
      continue;
    }
    if (!cur.gives && r.gives) cur.gives = r.gives;
    if (r.origin) cur.origin = r.origin;
  }
  for (const [name, t] of Object.entries(dump.types || {})) {
    const k = name.toLowerCase();
    let cur = data.types[k] || data.types[name];
    if (!cur) {
      data.types[k] = {
        doc: t.doc || '',
        inherits: (t.inherits || []).map((x) => String(x).toLowerCase()),
        members: (t.members || []).map((m) => ({
          name: m.name,
          gives: m.gives === undefined ? null : m.gives,
          index: !!m.index,
          doc: m.doc || null,
        })),
      };
      continue;
    }
    if ((!cur.inherits || !cur.inherits.length) && t.inherits && t.inherits.length) {
      cur.inherits = t.inherits.slice();
    }
    const seen = new Map((cur.members || []).map((m) => [m.name.toLowerCase(), m]));
    for (const m of t.members || []) {
      const mk = m.name.toLowerCase();
      if (seen.has(mk)) {
        const prev = seen.get(mk);
        if (!prev.gives && m.gives) prev.gives = m.gives;
        if (prev.index === undefined && m.index !== undefined) prev.index = !!m.index;
        if (!prev.doc && m.doc) prev.doc = m.doc;
      } else {
        const nm = {
          name: m.name,
          gives: m.gives === undefined ? null : m.gives,
          index: !!m.index,
          doc: m.doc || null,
        };
        cur.members.push(nm);
        seen.set(mk, nm);
      }
    }
  }
  return new Catalog(data);
}

Catalog.prototype.withRegistry = function withRegistry(dump) {
  return mergeRegistry(this, dump || {});
};

module.exports = { Catalog, Policy, SMALL };
