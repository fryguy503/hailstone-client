# Animation packs (proposal)

Clips for a model — its walk, stand, combat, socials — supplied from a pack of the player's own, replacing or
adding to the clips the game's archives give. Keyed by model code and clip code, so any model can take them: the
first case is the Luclin Dark Elf, whose archives hold no clips at all; a model that has animations of its own is
overridden the same way, clip by clip.

A proposal, not built; tracked in [todo.md](../todo.md) ("Looks and sound"). Of the pack system with the texture
packs and the M2 models ([m2-models.md](../m2-models.md), [graphics.md](../graphics.md) "Texture packs"): a
Hailstone extension of its own, opt-in per client, the look only — collision, picking, sounds and every game rule
stay the game's, so nothing changes against a stock server. Hailstone ships no animation data; a pack lives in the
player's data folder and is never committed. The stack is independent of the texture packs: an M2 pack, an HD pack
or none can be in use while the animation stack does its work.

- Related: [formats/characters.md](../formats/characters.md) (how a model's clips are assembled today),
  [m2-characters.md](m2-characters.md) (a proposal of its own: player races drawn as M2 models — the other
  direction; that one replaces the model, this one keeps the EQ model and supplies its clips),
  [m2-models.md](../m2-models.md) and [graphics.md](../graphics.md) "Model overrides" (the pack and
  override-file precedents).

## Why: the Dark Elf's missing clips

Verified 2026-12-08 against a live game folder, with `chrdump`:

| Archive | Size | Holds |
|---|---|---|
| `globaldam_chr.s3d` | 983 KB | the Luclin Dark Elf male model only — no clips, and no `globaldam_chr2.s3d` (the takes) |
| `globalelm_chr.s3d` | 2.2 MB | the Luclin wood elf male model and all 203 of its clips, plus `globalelm_chr2.s3d` (315 KB) for the takes |

The Dark Elf model's whole animation set is borrowed from the wood-elf donor (`DAM` → `ELM`; `DAF`, `HIF` and
`HAF` → `ELF`; [formats/characters.md](../formats/characters.md) "Luclin player model donors"). With the wood
elf archives loaded, DAM plays 203 borrowed clips, every one multi-frame. With `UseLuclinWoodElfMale=FALSE` in
eqclient.ini the male wood-elf archives do not load, the donor falls back to the classic wood elf of `global_chr`,
whose skeleton shares only five bone names with the Luclin one (the root and the head, left, right and shield
points; the Luclin rig names its pelvis, chest, neck and head `PEBIP01`, `CHCHEST`, `NENECK` and `HEHEAD`), and
the skeleton-matching rule refuses to lend its tracks: DAM is left with 28 one-frame borrowed clips (O02, O03,
P07, P08, S05..S28) and no walk, stand or combat — a T-pose. Those 28 are lent only because a track of each lies
outside the classic ELM's WLD; every clip whose tracks are all there is refused. The female models are untouched
by the male flag: with `UseLuclinWoodElfFemale=TRUE` DAF, HIF and HAF still borrow all 203 clips. With that flag
off too they fail the same way with 27 (DAM's less P08). (SKE is unaffected: it owns its clips in
`global6_chr`.)

Two fixes are open for that, and they compose:

- **Donor animation loading** (a separate proposal, not yet tracked): when an enabled model borrows from a donor
  race whose own flag is off, load that donor's Luclin archive for its tracks, without letting its actor
  definition replace the classic model's. Every player gets the game's own clips for free.
- **Animation packs** (this page): an author supplies clips — custom, corrected, or a complete set — per client.
  A complete pack also makes the model independent of the donor archives: with a DAM.glb holding L01, P01 and the
  rest in the stack, the Dark Elf walks with `UseLuclinWoodElfMale=FALSE` and nothing borrowed at all.

Donor loading is the fix every player needs, and it comes first; it waits on how the original loads a donor whose
own flag is off (docs/unknowns.md). Packs are the extra on top of it.

## What an override replaces

The clip assembly of [formats/characters.md](../formats/characters.md), in the structs of
`src/assets/character.h`:

- A clip is a code (L01 walk, P01 stand, C01.. combat, D01.. damage, S01..S28 socials, T02..T09 casting) over
  one `AnimationTrack` per bone — a list of `BonePose` keys, each a local T · R · S (translation, a normalised
  quaternion, a scale; WLD tracks are uniformly scaled). A bone a clip does not animate holds its rest pose.
- Timing: `frame_ms` (the interval; the classic clips' 100 ms, T08/T09's 50 ms, the Luclin long tracks' halved
  time), `frame_count` (the longest track), and the EQG clips' own `duration_ms` and `frame_times_ms`. Sampling
  interpolates; looping clips wrap; D05 holds its last frame.
- Takes: a tunic-point (Luclin) model plays its A or B take of a code by what it holds (`held_aliases`), and
  C01A/C01B alias to C01 when the model has no C01 of its own.

An animation pack override replaces whole clips in the built model's clip map, after that assembly: an
overridden clip is an ordinary `AnimationClip` (not borrowed), and every path that plays clips — the world, the
character select scene, the previews — plays it unchanged. The renderer needs no change.

The scope is the game's own models (WLD and EQG), which `CharacterLibrary` builds. A spawn drawn as an M2
creature takes its animation from the M2 path ([m2-characters.md](m2-characters.md)); this does not touch it.

## The pack

### Layout

`animations/<pack>/` under the data folder, beside `textures/` (a new `platform::animations_dir()`;
[layout.md](../layout.md), made at first start with the rest of the layout). One binary glTF 2.0 file per model,
named by its code, each animation in it a clip named by its clip code:

```
animations/
  mypack/
    pack.ini            optional, written by the author: name, version, the models it covers
    DAM.glb             the Dark Elf male: animations "L01", "P01", "C01", "C01B", ...
    DAF.glb
```

The pack.ini is a manifest the author writes by hand. It is not texpack's pack.ini (`src/texpack/pack_job.h`),
which is a build record the tool writes (title, model ids, counts, tool version) and lists no coverage. The reader
does not need it: what a pack covers is the files it holds.

Files are found by walking the folder, like a texture pack's images; the name's case does not matter. A model's
file may sit at any depth in any pack; the key is the file name. Two files for one model in the same pack (a
`DAM.glb` at two depths, or `dam.glb` beside `DAM.glb`) have no winner: both are refused and logged, and the
model takes its clips from the packs below and the game as if this pack had no file for it. A pack holds only
animation: a mesh in the file is ignored (the author may leave the body in for reference), and textures are never
read from it.

### Why glTF, read directly

The format Blender writes with its built-in exporter, so an author needs no script, add-on or converter of
Hailstone's: whatever the clips started as (FBX bought from a store, a motion capture, keys made by hand), they
are retargeted in Blender and exported as .glb. glTF is also what the export side writes (below), so the round
trip is one format, and Maya, Cascadeur and other tools write it too.

The client already parses glTF with cgltf for model overrides (`read_glb`, `src/assets/gltf_mesh.h`), and that
reader is in the asset fuzz set. cgltf parses skins and animations as well; what is new is the step from its
channels to an `AnimationClip`.

An earlier draft of this page had a text format of its own (`<MODEL>_<CLIP>.anim`) and a Blender script to write
it. Dropped: the text reader would have been as much new code as the glTF one, the script would follow Blender's
Python API from release to release, and only the script could write the format.

### Reading a clip from a .glb

The reader (`src/assets/animation_packs.{h,cpp}`, beside `gltf_mesh.cpp`):

- **Clips:** each glTF animation whose name is a clip code (a letter and two digits, an optional take letter:
  `L01`, `C01B`) is a clip. Blender may write an action as `Armature|L01`; the part after the last `|` is the
  name. An animation with any other name is skipped and logged.
- **Bones:** a channel's target node is a joint, matched to the model's bone by the node's name: the exact track
  name (`DAMPEBIP01_TRACK`), else the name with `_TRACK` left off. Blender's importer and exporter keep node names,
  so the exporter's names come back exact; the shorter form is accepted for files named by hand or by other tools.
  A joint the model does not have is logged and ignored; a model bone no channel moves holds the pose below.
- **Calibration, not raw copying.** Blender's glTF importer may turn the bones' axes on the way in ("Bone Dir"),
  and the file is Y up where EQ is Z up, so a joint's local rotation in the file need not be in the EQ bone's
  frame. The reader does not copy local rotations. It compares the file's rest pose with the EQ model's rest pose,
  bone by bone in model space, and keeps the difference as a fixed offset per bone. The file's rest pose is its
  skin's bind pose (the inverses of `inverseBindMatrices`), not the joint nodes' own transforms: glTF lets a node
  hold any pose, and some tools save the scene's current frame there. A file with no skin falls back to the node
  transforms, which Blender writes as the rest pose. Each frame, a bone's model-space rotation is the file joint's
  times that offset; local rotations are worked out down the EQ hierarchy. The axis change and any bone roll fall
  out of the same step.
- **Translation:** bone lengths stay the EQ model's. The root (`DAM_TRACK`) and the hip bone, the root's child
  (`DAMPEBIP01_TRACK` on the Luclin rig, `PE_TRACK` on a classic one), take the file's model-space motion from its
  rest pose, in EQ's axes; every other bone, `DAMPEPELVIS_TRACK` included, keeps its rest translation. (A file
  exported at another scale moves the hips by that scale: the exporter's 1:1 units below keep it right.)
- **Scale:** scale channels are ignored, and every key keeps the EQ bone's rest scale. A pack moves bones; it does
  not resize them. A file with scale channels is logged once.
- **Timing:** each bone's channels may have their own key times and STEP, LINEAR or CUBICSPLINE interpolation.
  The reader samples every channel onto one even grid, the smallest key interval in the clip rounded to whole
  milliseconds (Blender's sampled export: about 33 ms at 30 fps), and the clip gets that `frame_ms`. The interval
  is at least 1 ms: keys closer than that are merged onto the 1 ms grid, so a rounding to 0 never divides by zero
  or inflates the frame count. A clip whose channels have one key each is a one-frame pose with the classic
  100 ms. EQ's per-track halving rule does not apply to a pack clip.
- **Refusals:** a file that does not parse, has no joint in common with the model, or whose numbers are not
  finite is refused whole and logged, and the model keeps its clips, as a bad model override or M2 file is
  ([m2-models.md](../m2-models.md)). One bad animation in a good file is skipped alone. The reader joins the asset
  fuzz set (`tests/fuzz_assets_test.cpp`), seeded with files from the exporter.

### Blender export settings

For the file to read as above, the author exports with Blender's own glTF 2.0 exporter (File > Export > glTF 2.0,
format glTF Binary):

- **Include:** the Dark Elf armature selected, Limit to Selected Objects. The mesh may go too; it is ignored.
- **Transform:** +Y Up on (the default).
- **Data > Armature:** Export Deformation Bones Only off (the points, `R_POINT_TRACK` and the others, are bones
  that deform nothing but carry the held items).
- **Animation:** mode Actions (one glTF animation per action), Always Sample Animations on, Sampling Rate 1.
- Each action is named by its clip code before export.

The page gets screenshots of these panels when the reader is built.

### Stacks and precedence

`hailstone.ini` `display.animation_packs` lists the packs in order, comma-separated: like `display.texture_folder`
but several ("off" or empty: none). The rule is the one the character resource tables already use
(`kZoneResourceLevel`, [formats/characters.md](../formats/characters.md)): **the first pack in the list that
defines a clip wins**; a clip no pack defines stays the model's own or borrowed one.

- Per (model code, clip code): the top pack's animation replaces that clip everywhere it plays. Two packs can each
  give some of a model's clips: precedence is by clip, not by file.
- A clip replaces the model's whole clip, every bone and its timing. There is no per-bone merge with the game's
  clip.
- Takes: an animation named with a take (`C01B`) replaces only that take. One named with the base code (`C01`)
  replaces the base and covers the held variant too: the held alias is dropped for a base code a pack overrides,
  unless the pack also gives the take. One walk is then enough for empty and armed hands.
- A pack is per client, like any texture pack: what another player sees is their own stack's.
- Character-level choice comes later (character settings already carry a texture pack choice,
  `src/app/client_app_options.cpp`); the first cut is the one list in hailstone.ini, with an Options row in both
  UI packs.

### Applying it

- A new `assets::AnimationPacks` index: the ordered stack, each pack's files found once and read when a model they
  cover is built, a generation counter like `TextureOverrides::generation` (`src/assets/texture_overrides.h`),
  rebuilt aside and swapped while models build on threads, as the texture index is.
- The hook is `CharacterLibrary::build` (`src/assets/character.cpp`): after the clip assembly and the take-alias
  pass, overridden codes are replaced from the stack and `held_aliases` recomputed for them. The model caches drop
  and rebuild on a generation change, as the item models and dresses do at `check_item_pack`
  ([shared-asset-memory.md](shared-asset-memory.md)).
- Look-only: the spawn's collision, nameplate, sounds and every rule are untouched, as for the texture packs and
  M2.

## Export: the model into Blender

The first step an author needs is the model itself, with its skeleton and its existing clips as reference.
`chrdump` reads the game's archives (`tools/chrdump.cpp`); the export adds a writer:

- **`chrdump --gltf <file.glb> CODE`** (or a small `tools/charexport.cpp` of its own): reads the model the way the
  client builds it (archives per eqclient.ini, `--luclin` for the Luclin models) and writes a binary glTF 2.0:
  - the body mesh, for reference (textures named by file, found as the texture packs' are,
    [graphics.md](../graphics.md) "Model overrides");
  - the armature: every bone a node named with the model's exact track name (DAMPEBIP01_TRACK, ...), parented as
    the skeleton is, its rest pose the node's transform;
  - every clip the model has (its own and its borrowed, takes included) as a named animation (L01, C01B, ...), so
    the author sees the baseline timing and can work over it or discard it;
  - skinned: glTF wants inverse bind matrices, which the writer computes from the rest pose (WLD vertices follow
    one bone, weights {1, 0, 0, 0}, [wld.md](../formats/wld.md)).
- The writer side exists in the repo only for static meshes (`write_glb`, `src/assets/gltf_mesh.h`, what the
  texpack trees and `mpqdump` use); a skinned, animated writer is new work, the largest piece of this proposal.
- Units: exported 1:1 in the model's own units (the classic T-pose is about 6.7 units tall,
  [formats/characters.md](../formats/characters.md)). The author works at that scale and rescales nothing.
- Because the reader calibrates against the rest pose, the round trip does not depend on Blender keeping the
  exporter's bone axes: the names and the rest pose are what must survive.

### Authoring in Blender

1. `chrdump --game-dir <folder> --luclin --gltf dam.glb DAM` writes the model, the skeleton and every existing
   clip.
2. Import dam.glb in Blender (its built-in glTF importer): the armature carries the EQ bone names; each game clip
   arrives as an action.
3. Animate: edit the imported actions, author new ones, or retarget bought ones onto the armature (below). Name
   each action by its clip code.
4. Export with Blender's glTF exporter (the settings above) to `animations/<pack>/DAM.glb`.

## Retargeting bought animations

Animations bought from a store come as FBX, on the seller's own skeleton (Mixamo, Unreal's mannequin, 3ds Max
Biped naming and others). They are moved onto the Dark Elf's armature in Blender; after that they are Blender
actions like any other, exported as above. The client never reads FBX: Blender imports it (built in), and the
pack is .glb whatever the source was.

### The steps

1. **Inspect the source.** Import the FBX into Blender and list its skeleton (bone names, hierarchy, rest pose),
   frame rate and clips. Compare with the Dark Elf's bones (DAM has 104, DAF 109) before anything is baked: what
   maps, what has no partner, and what the two rest poses are (a Luclin model rests with its arms out).
2. **The bone map:** a file pairing each source bone with a Dark Elf bone, kept beside the source files so it can
   be corrected and reused for every clip of the same seller. The Luclin rig is Biped-like (`PEBIP01`, `CHCHEST`,
   `CHCHEST1`, `CHCHEST2`, `BICLAVL`, `BIBICEPL`, `FOFOREARML`, `FIHANDL`, ...), so a Biped or Mixamo source maps
   almost bone for bone: hips to `PEBIP01`, the spine bones to the three chest bones, clavicle, upper arm, forearm
   and hand to their partners, thigh, calf, foot and toe likewise.
3. **A shared pose:** the two rigs are put in the same pose once (both standing, arms down), and each mapped bone
   keeps its difference there as a fixed correction, as the client's reader does with the rest pose.
4. **Transfer and bake:** each source clip drives the Dark Elf in model space through that correction. The hips
   carry the source's motion scaled by the two skeletons' heights; bones with no partner (fingers past the first,
   the face, hair and robe bones, the points) stay at rest, following their parents. Each result is baked to keys
   on the Dark Elf armature as an action named by its clip code.
5. **Check:** bones that flip, feet that sink or slide, clips of the wrong length and bones left at rest show in
   the numbers as well as on screen. The look is checked in game with the pack in the stack.

The work can be done by hand with Blender's constraints and Bake Action, with a retargeting add-on (Rokoko,
Auto-Rig Pro and others), or with a Python script run headless (`blender --background --python ...`), which is
how a coding agent would do it and makes a fix to the bone map a rerun rather than hand work. Such a script is
authoring help, kept with the pack's sources: the client does not depend on it.

### Fitting the clips to EQ

- **Which code:** choose which bought clip stands for which code: L01 walk, L02 run, P01 stand, O01..O03 idles,
  C01..C11 the attacks by kind (kick, pierce, slash, bash ...), D01..D05 damage and death, T02..T09 casting,
  S01..S28 socials ([formats/characters.md](../formats/characters.md) "Clips").
- **In place:** walks and runs must not move forward: EQ moves the spawn itself. Store packs usually give an
  "in place" version; otherwise the root's forward motion is removed before export.
- **Loops and ends:** walks, runs, stands and idles loop, so their first and last frames must meet. D05 holds its
  last frame as the corpse pose.
- **Length:** the attack clips' lengths matter to how they line up with the swings the server reports; they are
  matched to the game's unless a test shows otherwise. The Luclin C01 is 21 frames × 50 ms = 1.05 s on the male
  wood-elf set (ELM, which DAM borrows) and 16 × 50 ms = 0.80 s on the female (ELF, for DAF, HIF and HAF).
- **Expect hand work:** the weapon's angle in the attacks (`R_POINT_TRACK` follows the hand), the shoulders, and
  anything near the robe bones usually need adjusting after the first transfer.

### Before buying

- **Licence:** it must allow use in a game modification. Packs are the player's own files and never committed or
  shipped by Hailstone, so personal use is the simple case; sharing a pack needs a licence that allows
  redistribution of the animation data.
- **Format:** FBX on an ordinary humanoid skeleton, with its rest pose included. Packs that work only inside one
  engine's retargeting system (some Unreal-only assets) are a poor fit.
- **In-place versions** of the walks and runs (above).

## When it is built

- `docs/formats/characters.md` gains a pointer; `docs/layout.md` the `animations/` folder; CHANGELOG.md a line;
  `docs/todo.md` the item (added with this page). The page is in `tools/sync_wiki.py`'s PAGES (CI runs
  `--check`).
- Code: `src/assets/animation_packs.{h,cpp}` (listed in CMakeLists.txt's `hailstone_engine`; a new .cpp compiles
  nowhere otherwise), `platform::animations_dir()` (`src/platform/paths.h`), the setting in
  `src/app/client_app_options.cpp` and an Options row in `ui/modern` and `ui/gamepad`, the hook in
  `src/assets/character.cpp`, and the skinned, animated writer for `chrdump --gltf`.
- Tests: in `tests/` (`ScratchDir`, `unique_temp_path`): the reader's names (`Armature|L01`, a stripped
  `_TRACK`), calibration (a file whose bones are turned against the model's still poses the model as the file
  does, and a bind pose that differs from the node transforms), resampling of mixed key times and interpolations,
  the 1 ms floor, ignored scale channels, refusals, and two files for one model in a pack; the reader joined to
  the fuzz set; game-dir-gated cases beside the Luclin ones in `tests/character_test.cpp` (a DAM.glb with an L01
  replaces the walk; without the pack the model is unchanged; a partial pack leaves the borrowed clips; the held
  rule; two packs' precedence; the generation drop); the exporter's file read back through the reader, giving the
  model's own clips unchanged.
- A live check: the Dark Elf walking, fighting and casting on the author's client with the pack in the stack.

## Open points

- **Race keys:** a pack manifest mapping a race and gender to a model code (`[race 6 male]` → DAM), so one file
  set covers a race's models without naming codes: later, once codes prove the right key.
- **Triggered new codes:** a clip code the game's action mapping never requests plays on nothing; replacing or
  supplying a code the mapping reaches is what a pack does, and adding whole new animations wants a trigger (a
  server's action or an add-on), which is its own matter.
- **Per-character stacks**, and whether an add-on may ship one ([addons.md](../addons.md)): the packs are the
  player's files today.
- **Retargeting in the client:** the reader's calibration could take a clip from a file on another skeleton
  through a bone map, with no Blender step. Not planned: an author's hand work after the transfer (the weapon
  angle, the feet) is the point of doing it in Blender.
- **Licensing:** keys authored or retargeted in Blender are the author's own work, under the bought animations'
  licence where they come from those. The exporter reads the player's own game files locally, as texpack does
  ("files are the game's", [m2-models.md](../m2-models.md)), and writes nothing into them; a pack that re-times
  the game's own clips is fine for its author's own use, and nothing derived is ever committed or shipped by
  Hailstone.
