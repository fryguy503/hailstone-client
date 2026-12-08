# Extensions

An extension is an optional part of the engine kept in files of its own and built in at compile time. A build or a
fork adds one without editing the shared sources: it registers hooks the loaders already have. Extensions are not
plugins: a plugin is a separate library loaded at run time against the SDK ([plugins.md](plugins.md)), while an
extension is compiled into the client from this repository's sources. They are not the plugins' server extensions
either (sdk/hailstone_plugin.h, ABI 2).

## Adding one

An extension named `<name>` (lower-case letters, digits and underscores) is:

- a CMake file, `cmake/extensions/<name>.cmake`. [cmake/Extensions.cmake](../cmake/Extensions.cmake) reads every
  such file, in name order, after the engine and the tests are defined. One that builds its extension calls

  ```cmake
  hailstone_add_extension(<name>
    SOURCES <engine sources>
    TESTS <test sources>
    LIBRARIES <libraries the engine links>
    TEST_LIBRARIES <libraries only the tests link>)
  ```

  It may declare its own option to switch it off, fetch a dependency and add tools.
- two functions in its sources, in namespace `hailstone::extensions`:
  - `void <name>_start()` registers its hooks. It is called once, before the first configure.
  - `void <name>_configure(const Config&)` takes its settings. It is called at start and whenever the settings change.

CMake writes `generated/extensions.cpp`, the table that `core/extensions.h` reads. The client calls
`extensions::configure` from `ClientApp::apply_settings`; the viewers call it once at start.

An extension's sources live under `src/` like any others, in the layer they belong to. The layer check, the
path-string check and the other CI checks apply to them as usual.

## Hooks

Each hook is a short list ([core/hook_list.h](../src/core/hook_list.h)). Registering takes a lock; reading takes only
an atomic load. Every hook runs where a file or a zone is loaded, never in a frame, so a build with no extension, or
one whose hooks match nothing, draws and runs as before.

| Hook | Header | When it runs |
|---|---|---|
| Texture decoder | `assets/texture.h` `register_texture_decoder` | `decode_texture` and `describe_texture`, after DDS, PNG and BMP and before TGA (which has no magic) |
| Model loader | `assets/model_overrides.h` `register_model_loader` | Replacement models: `models/<zone>/<actor>.<extension>` in the texture pack, read as a `.glb` is ([graphics.md](graphics.md) "Model overrides") |
| Zone hook | `assets/zone_hooks.h` `register_zone_hook` | At the end of every `load_zone`, after the model overrides, on the loading thread |
| Spell effect source | `game/effect_hooks.h` `register_effect_source` | When a spell's cast or impact stage plays (`app::SpellParticles`, and the model viewer's `--spell-effect`), before the game's emitters, given the spell's id and effect number: effects of the extension's that run each frame on the caster or the struck spawn, given its spell points, or (the missile stage) on Hailstone's spell bolt or the server's spell missile until it lands, drawn as still particles (`game::EffectStills`), in place of the game's emitters or beside them; when a held item's glow starts (`model_effect`, a model played over and over, `app::ActorGlows`); and when the particle renderer reads a texture an effect names; and (`spell_sound`) when a stage's sound plays (`app::SoundEvents`): sounds of the extension's at the caster or the struck spawn, in place of the game's or beside them |
| Item model source | `assets/item_model_hooks.h` `register_item_model_source` | When a character library builds item model IT<n> (held, dropped on the ground, in the item preview), before the game's own archives; when it asks whether it has one (`has`, else `find`); for the glows on the item (`glows`, drawn by `app::ActorGlows` on the hand that holds it); when it reads a file its archives lack (the model's textures); and where `game::held_type` and `game::is_shield_model` key on the number, which a source's kind overrides |


Each list holds up to 8 entries. A hook's output is the engine's own types (an `Image`, a `Mesh`, a `Zone`'s
placements), so the renderer never knows where it came from. A hook must be safe to call from several threads,
since zones and textures load in the background.

## Built-in extensions

| Name | What it adds | Doc |
|---|---|---|
| `m2` | M2 models from a folder of MPQ archives, and from a local CASC install | [m2-models.md](m2-models.md) |
