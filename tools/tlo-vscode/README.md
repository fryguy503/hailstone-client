# Hailstone TLO — VS Code completion for `${...}` top-level objects

VS Code extension that completes Hailstone top-level object paths inside
strings in Python scripts and Hailstone scripts:

    mq.parse("${Me.Level}")                   # Level, Levitate, ...
    mq.parse("${Target.Buff[1].}")            # Spell, Duration, ... (buff inherits spell)
    mq.parse("${Me.Inventory[head].Item.}")   # Name, ID, ...

Tab completes; hovering a finished path shows the result type.

## Layout

This folder is the extension source inside the client repository. The
catalogue generator lives beside the other `tools/gen_*.py` scripts.

| Piece | File | Role |
| --- | --- | --- |
| Catalogue generator | `../gen_tlo_catalog.py` | Parses `docs/scripting-reference.md` into `data/tlo.json` (roots, types, inheritance, member result types, docs) and cross-checks `src/mq/tlo_game.cpp`. |
| Catalogue data | `data/tlo.json` | 48 roots, 55 types, ~827 members. Static, versioned, no client needed at edit time. |
| Pure logic | `lib/tlo.js` | `${` context scan, chain/index parsing, case-insensitive root lookup, member resolution, completion, hover text and server-policy parsing. No `vscode` import → unit-testable with plain Node. |
| Extension host | `extension.js` | CompletionItem/Hover providers for `python` and `hailstonescript`; optional registry dump and server policy. |
| Syntax | `syntaxes/hailstonescript.tmLanguage.json` | Minimal grammar for `.mac`/`.hscript`: `#` comments, strings, `${...}` with nested indices, numbers. |
| Tests | `test/tlo.test.js` | `node --test` — 8 tests over the real `data/tlo.json`, registry merge and policy filtering. |

## Commands

Run from the client repository root:

```sh
python3 tools/gen_tlo_catalog.py              # regenerate tools/tlo-vscode/data/tlo.json
python3 tools/gen_tlo_catalog.py --check      # CI check: catalogue matches docs and tlo_game.cpp
sh tools/checks.sh tlo                        # same check as CI
cd tools/tlo-vscode
node --test test/tlo.test.js                  # unit tests
npm run gen                                   # regenerate via package.json script
npx @vscode/vsce package --allow-missing-repository --skip-license
code --install-extension hailstone-tlo-0.2.0.vsix --force
```

`tools/checks.sh` and the `tlo` job of `.github/workflows/ci.yml` run
`gen_tlo_catalog.py --check`, so a documentation or `add_tlo` change that
leaves the catalogue stale fails CI.

## Registry dump (exact, runtime) and add-on TLOs

`member_types` in the client is filled lazily by the generic lookup path, so
the generated catalogue uses the docs as its static source. To get an exact
dump of what the client registers (including members with their declared
result types and TLOs added by plugins at load time), build the `tlodump`
target and run it:

```sh
sh tools/checks.sh tlo                          # no client build needed for the static check
# Windows MSVC build of the dump tool (needs glslang on PATH):
cmake --build build --config RelWithDebInfo --target tlodump
./build/RelWithDebInfo/tlodump.exe --out C:/path/to/tlo_registry.json
python3 tools/gen_tlo_catalog.py --dump C:/path/to/tlo_registry.json --check
```

Point the `hailstoneTlo.registryDump` setting at the resulting JSON to merge
it over the bundled catalogue at runtime: new members/result types are
added and add-on roots are appended (labelled in their doc text). The base
`data/tlo.json` is never modified.

`--dump ... --check` reports two kinds of differences: disagreements between
the docs and the runtime registry (same member with different result type,
root missing or extra) fail the check, while documented asymmetries (runtime
type names, doc-only prose types, registry-only members the docs omit) are
printed as notes.

## Server TLO policy (`[tlos]`)

Set `hailstoneTlo.serverConfig` to a Hailstone server `.cfg`. The extension
reads its `[tlos]` section using the same rules as `TloRules` in
`src/plugin/policy.h/.cpp`:

- `default = allow | deny`
- `allow = Me, Target, ...`
- `block = ...`
- `addon_allow = owner/repo:TLO, ...`

Roots the server blocks are removed from completion. Blocked roots win over
`allow` (with `default = allow`), and `addon_allow` only applies in the
`Policy.allows(name, addon)` API; editor completion has no verified add-on
identity, so it filters with the base rules. The policy file is re-read when
its mtime changes.

## Regenerating after client changes

```sh
python3 tools/gen_tlo_catalog.py \
  --docs docs/scripting-reference.md \
  --out tools/tlo-vscode/data/tlo.json
```

## Known gaps

- HSPython's `mq` module today exposes `parse`/`parse_tlo` as string helpers
  only — there is no `mq.TLO` object. The extension completes the string
  paths those helpers accept; if a real `mq.TLO.Me.Level` API is added later,
  the same catalogue can emit `.pyi` stubs for Pylance instead.
- The dump tool is a developer build target, not shipped with the client and
  not run in CI (CI has no compiler). The static docs/code check is.
- `docs/scripting-reference.md` shares one row across several untyped names
  ("`Name`, `Level`, ... | | from the player's profile"); the generator merges
  those notes without overwriting the typed row.

## Publishing

The extension is currently installed locally from a `.vsix` only. To publish:

- **Private `.vsix`**: send `hailstone-tlo-0.2.0.vsix`; the recipient runs
  `code --install-extension hailstone-tlo-0.2.0.vsix --force`.
- **Folder extension** (no packaging): copy this folder into
  `%USERPROFILE%\.vscode\extensions\hailstone.hailstone-tlo-0.2.0\` and
  reload VS Code.
- **Marketplace**: requires a publisher account and `vsce publish`; not done
  yet.

## If Tab inserts a tab instead of completing

The extension declares `capabilities.untrustedWorkspaces.supported`, so it also
runs when a folder is open in VS Code's Restricted Mode. Older 0.1.0 builds did
not and were silently left disabled there. If completion still does not pop up:

1. Confirm the Extensions view shows *Hailstone TLO* enabled (not "Disabled in
   Restricted Mode" / "Disabled in Workspace").
2. Put the cursor after `${` (it should pop as soon as `{` is typed) or press
   `Ctrl+Space`; suggestions inside string literals do not open on plain typing
   by default in VS Code.
3. Run `Developer: Reload Window` after installing or upgrading the `.vsix`.
