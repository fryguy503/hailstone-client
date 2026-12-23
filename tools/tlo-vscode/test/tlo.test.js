'use strict';

const test = require('node:test');
const assert = require('node:assert');
const fs = require('fs');
const path = require('path');
const { Catalog, Policy } = require('../lib/tlo');

const cat = Catalog.fromJson(
  fs.readFileSync(path.join(__dirname, '..', 'data', 'tlo.json'), 'utf8')
);
const names = (items) => items.map((i) => i.name);

test('context extraction', () => {
  assert.strictEqual(Catalog.tloContextBefore('x = 1'), null);
  assert.strictEqual(
    Catalog.tloContextBefore('mq.parse("${Me.Lev'),
    'Me.Lev'
  );
  assert.strictEqual(
    Catalog.tloContextBefore('"${Me.Level} hits ${Tar'),
    'Tar'
  );
  assert.strictEqual(
    Catalog.tloContextBefore('"${Me.Buff[${Target.Na'),
    'Target.Na'
  );
  assert.strictEqual(
    Catalog.tloContextBefore('"${Me.Buff[${Target.Name}].Na'),
    'Me.Buff[${Target.Name}].Na'
  );
});

test('root completion', () => {
  const roots = cat.complete('');
  assert.ok(roots.length > 40, 'expected many roots, got ' + roots.length);
  assert.ok(names(roots).includes('Me'));
  assert.deepStrictEqual(names(cat.complete('tar')), ['Target']);
  assert.deepStrictEqual(cat.complete('zzz'), []);
});

test('member completion follows the declared types', () => {
  const ch = names(cat.complete('Me.'));
  assert.ok(ch.includes('Level'), 'character should have Level');
  assert.ok(ch.includes('Name'), 'character inherits spawn.Name');
  assert.ok(names(cat.complete('Me.Lev')).includes('Level'));
  // Character's own member wins over the inherited spawn one; no duplicates.
  assert.strictEqual(new Set(ch).size, ch.length);
  // Case-insensitive.
  assert.deepStrictEqual(names(cat.complete('me.le')), names(cat.complete('Me.Le')));
  // Unknown member ends the chain.
  assert.deepStrictEqual(cat.complete('Me.Bogus.'), []);
  // A member with no declared result type cannot be chained past.
  assert.deepStrictEqual(cat.complete('Me.Nope.'), []);
  // A member giving a pure type chains into that type's members.
  assert.ok(names(cat.complete('Me.Name.')).includes('Length'));
  assert.ok(!names(cat.complete('Me.Name.')).includes('sep'));
  // A member with no declared result type ends the chain.
  assert.deepStrictEqual(cat.complete('Me.Name.Length.'), []);
});

test('indexed children and nested types', () => {
  const buff = names(cat.complete('Target.Buff[1].'));
  assert.ok(buff.includes('Spell'), 'buff member Spell');
  assert.ok(buff.includes('Duration'), 'buff inherits spell members');
  const tokens = names(cat.complete('Me.Inventory[head].Item.'));
  assert.ok(tokens.includes('Name'), 'item.Name via Inventory.Item');
  const gm = names(cat.complete('Group.Member[1].'));
  assert.ok(gm.includes('Level'), 'groupmember inherits spawn');
  // Space-dropped legacy spellings are not synthesised; only real names.
  assert.ok(cat.complete('Target.Buff[1].').every((i) => /^[A-Za-z_][A-Za-z0-9_]*$/.test(i.name)));
});

test('hover resolution', () => {
  const ok = cat.resolveFull('Me.Level');
  assert.ok(ok && ok.last.member.name === 'Level');
  assert.strictEqual(ok.tail, 'int');
  assert.strictEqual(ok.last.member.doc.length > 0, true);
  assert.strictEqual(cat.resolveFull('Me.X').tail, 'float');
  const lv = cat.resolveFull('Me.Level');
  assert.strictEqual(lv.tail, 'int', 'character.Level inherits spawn.Level type');
  assert.strictEqual(cat.resolveFull('Mee.Level'), null);
  assert.strictEqual(cat.resolveFull('Me.Level.Nope'), null);
  // Level gives int, so the int pure type's members complete after it.
  assert.ok(names(cat.complete('Me.Level.')).includes('Prettify'));
});

test('every root with a type resolves to at least one member', () => {
  const missing = cat.roots.filter(
    (r) => r.gives && !'int,float,string,bool'.split(',').includes(r.gives) && cat.members(r.gives).length === 0
  );
  assert.deepStrictEqual(missing.map((r) => r.name), []);
});

test('registry dump merges new members and add-on roots', () => {
  const merged = cat.withRegistry({
    roots: [
      { name: 'AddonThing', gives: 'addonthings', index: '', doc: '', origin: 'addon' },
      { name: 'Me', gives: 'character', index: '', doc: '', origin: 'builtin' },
    ],
    types: {
      addonthings: {
        doc: '',
        inherits: [],
        members: [{ name: 'Count', gives: 'int', index: false, doc: null }],
      },
      character: {
        doc: '',
        inherits: [],
        members: [{ name: 'Level', gives: 'int', index: false, doc: null }, { name: 'Extra', gives: 'string', index: false, doc: null }],
      },
    },
  });
  assert.ok(names(merged.complete('AddonT')).includes('AddonThing'));
  assert.ok(merged.resolveFull('AddonThing.Count'));
  assert.ok(merged.resolveFull('Me.Extra'));
  assert.ok(merged.resolveFull('Me.Level'));
  // The base catalogue is untouched.
  assert.ok(!names(cat.complete('AddonT')).includes('AddonThing'));
});

test('server [tlos] policy filters completion', () => {
  const p = Policy.parse([
    '[client]',
    'name = test',
    '[tlos]',
    'default = deny',
    'allow = Me, Target',
    'block = me',
    'addon_allow = owner/repo:Lua, other/repo:Spell ; comment',
  ].join('\n'));
  assert.strictEqual(p.defaultAllow, false);
  assert.strictEqual(p.allows('Target'), true);
  assert.strictEqual(p.allows('Me'), false, 'block wins over allow');
  assert.strictEqual(p.allows('Zone'), false);
  assert.strictEqual(p.allows('Lua', 'owner/repo'), true);
  assert.strictEqual(p.allows('Lua', 'someone/else'), false);
  assert.ok(names(cat.complete('Tar', p)).includes('Target'));
  assert.ok(!names(cat.complete('M', p)).includes('Me'));
  assert.ok(!names(cat.complete('M', p)).includes('Merchant'));
  assert.ok(names(cat.complete('', p)).includes('Target'));
  assert.ok(!names(cat.complete('', p)).includes('Zone'));
  const permissive = Policy.parse('[tlos]\ndefault = allow\nblock = Zone\n');
  assert.ok(!names(cat.complete('Z', permissive)).includes('Zone'));
  assert.ok(names(cat.complete('M', permissive)).includes('Me'));
});
