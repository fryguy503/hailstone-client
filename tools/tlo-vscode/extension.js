'use strict';

const fs = require('fs');
const path = require('path');
const vscode = require('vscode');
const { Catalog, Policy } = require('./lib/tlo');

let baseCatalog = null;
let catalog = null;
let policyCache = { file: null, mtime: 0, policy: null };

function setting(name) {
  // In an untrusted workspace use only the bundled catalogue.
  if (!vscode.workspace.isTrusted) return undefined;
  return vscode.workspace.getConfiguration('hailstoneTlo').get(name);
}

function dataPath(context) {
  const configured = setting('dataPath');
  if (configured && fs.existsSync(configured)) return configured;
  return path.join(context.extensionPath, 'data', 'tlo.json');
}

function loadCatalog(context, reload) {
  if (catalog && !reload) return catalog;
  const file = dataPath(context);
  try {
    baseCatalog = Catalog.fromJson(fs.readFileSync(file, 'utf8'));
  } catch (err) {
    baseCatalog = new Catalog({ roots: [], types: {} });
    vscode.window.showWarningMessage(
      'Hailstone TLO: could not read ' + file + ': ' + err.message
    );
  }
  // Optional live-registry dump from `tlodump --out FILE`: fills in result
  // types and members the docs do not list, plus add-on TLOs loaded at runtime.
  const dumpFile = String(setting('registryDump') || '').trim();
  catalog = baseCatalog;
  if (dumpFile && fs.existsSync(dumpFile)) {
    try {
      catalog = baseCatalog.withRegistry(JSON.parse(fs.readFileSync(dumpFile, 'utf8')));
    } catch (err) {
      vscode.window.showWarningMessage(
        'Hailstone TLO: could not read registry dump ' + dumpFile + ': ' + err.message
      );
    }
  }
  return catalog;
}

/** Server-policy TLO rules from `hailstoneTlo.serverConfig`, cached by mtime. */
function loadPolicy() {
  const file = String(setting('serverConfig') || '').trim();
  if (!file || !fs.existsSync(file)) return null;
  let mtime = 0;
  try {
    mtime = fs.statSync(file).mtimeMs;
  } catch (err) {
    return null;
  }
  if (policyCache.file === file && policyCache.mtime === mtime) return policyCache.policy;
  try {
    const policy = Policy.parse(fs.readFileSync(file, 'utf8'));
    policyCache = { file, mtime, policy };
    return policy;
  } catch (err) {
    return null;
  }
}

/** TLO text being typed at `position`, or null when not inside ${...}. */
function tloAt(document, position) {
  const line = document.lineAt(position.line).text;
  return Catalog.tloContextBefore(line.slice(0, position.character));
}

function rangeOfCurrentSegment(text) {
  const segs = Catalog.splitChain(text);
  const last = segs[segs.length - 1];
  return last.length;
}

class TloCompletionProvider {
  constructor(context) {
    this.context = context;
  }

  provideCompletionItems(document, position) {
    const text = tloAt(document, position);
    if (text === null) return undefined;
    const cat = loadCatalog(this.context, false);
    const items = cat.complete(text, loadPolicy());
    if (!items.length) {
      // Nothing matched the prefix: no popup, not even a "${" clue.
      return undefined;
    }
    const segLen = rangeOfCurrentSegment(text);
    const range = new vscode.Range(
      position.translate(0, -segLen),
      position
    );
    return items.map((it) => {
      const item = new vscode.CompletionItem(
        it.name,
        it.kind === 'root'
          ? vscode.CompletionItemKind.Class
          : it.index
            ? vscode.CompletionItemKind.Method
            : vscode.CompletionItemKind.Field
      );
      item.range = range;
      item.insertText = it.name;
      item.filterText = it.name;
      item.sortText = it.name;
      item.detail =
        it.kind === 'root'
          ? 'TLO  ->  ' + cat.describe(it.gives)
          : (it.index ? 'member[n]  ->  ' : 'member  ->  ') + cat.describe(it.gives);
      const parts = [];
      parts.push('**${' + it.path + '}**');
      parts.push('');
      parts.push(it.kind === 'root'
        ? 'Top-level object, gives ' + cat.describe(it.gives) + '.'
        : 'Member, gives ' + cat.describe(it.gives) + '.');
      if (it.index) parts.push('');
      if (it.index) parts.push('Takes an index: `' + it.name + '[...]`.');
      if (it.doc) {
        parts.push('');
        parts.push(it.doc.replace(/`/g, '`'));
      }
      item.documentation = new vscode.MarkdownString(parts.join('\n'));
      return item;
    });
  }
}

class TloHoverProvider {
  constructor(context) {
    this.context = context;
  }

  provideHover(document, position) {
    const text = tloAt(document, position);
    if (text === null) return undefined;
    // Only hover when the cursor sits on a complete chain, not mid-word.
    // Only hover when the cursor is at the end of a token, not mid-word.
    const line = document.lineAt(position.line).text;
    const atEnd =
      position.character >= line.length ||
      !/[A-Za-z0-9_]/.test(line[position.character]);
    if (!atEnd) return undefined;
    const cat = loadCatalog(this.context, false);
    const resolved = cat.resolveFull(text);
    if (!resolved) return undefined;
    const parts = ['**${' + text + '}**', ''];
    if (resolved.last.member) {
      const m = resolved.last.member;
      parts.push(
        (m.index ? 'Member[n]' : 'Member') +
          ' of `' + resolved.last.type + '`, gives ' +
          cat.describe(m.gives) + '.'
      );
      if (m.doc) parts.push('', m.doc);
    } else {
      const r = resolved.root;
      parts.push('Top-level object, gives ' + cat.describe(r.gives) + '.');
      if (r.doc) parts.push('', r.doc);
    }
    if (resolved.tail) {
      parts.push('', 'Result type: `' + resolved.tail + '` — keep chaining with `.`.');
    }
    return new vscode.Hover(new vscode.MarkdownString(parts.join('\n')));
  }
}

function activate(context) {
  const selector = [
    { language: 'python', scheme: 'file' },
    { language: 'python', scheme: 'untitled' },
    { language: 'hailstonescript', scheme: 'file' },
    { language: 'hailstonescript', scheme: 'untitled' },
  ];
  const triggers = ['"', "'", '.', '{', '[', '$'];
  context.subscriptions.push(
    vscode.languages.registerCompletionItemProvider(
      selector,
      new TloCompletionProvider(context),
      ...triggers
    ),
    vscode.languages.registerHoverProvider(
      selector,
      new TloHoverProvider(context)
    ),
    vscode.workspace.onDidChangeConfiguration((e) => {
      if (e.affectsConfiguration('hailstoneTlo')) {
        policyCache = { file: null, mtime: 0, policy: null };
        loadCatalog(context, true);
      }
    })
  );
}

function deactivate() {
  catalog = null;
  baseCatalog = null;
  policyCache = { file: null, mtime: 0, policy: null };
}

module.exports = { activate, deactivate };
