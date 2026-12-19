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
    DAM.ini             optional: which of DAM.glb's animations plays when ("The manifest")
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

A pack installed as an add-on may hold `DAM.hsglb` in place of `DAM.glb`: the same file, compressed and encrypted
under the pack's key (docs/addons.md "Sealed packs", `core/pack_seal.h`). The reader opens it in memory and reads it
as a `.glb`; a plain `DAM.glb` beside it wins. The seal only stops casual copying: the client is open source.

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
  `L01`, `C01B`) is a clip, optionally followed by a weapon style (`L01_2H`, "Weapon styles" below). With a
  manifest beside the file, an animation of any name its rules name is read too ("The manifest"). Blender may
  write an action as `Armature|L01`; the part after the last `|` is the name. An animation neither names is
  skipped, all of a file's listed in one debug line (`--verbose`).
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
- **Refusals:** a file that does not parse, or whose numbers are not finite, is refused whole and logged, and the
  model keeps its clips, as a bad model override or M2 file is
  ([m2-models.md](../m2-models.md)). One bad animation in a good file is skipped alone. The reader joins the asset
  fuzz set (`tests/fuzz_assets_test.cpp`), seeded with files from the exporter.
- **Another skeleton:** a file must name every bone of the model, or it is not that model's and is skipped without
  a log line. A classic model that borrows the wood elf's clips (the classic human, barbarian, Erudite, and the
  NPC models under the wood elf's prefixes, such as South Karana's `HLM`) otherwise met the Luclin `ELM.glb`, a
  few of whose joint names, renamed to the model's code, matched its own bones, and played a broken body. With
  Luclin models switched on for some races and off for others this is the normal case, so it is not logged.

### Blender export settings

For the file to read as above, the author exports with Blender's own glTF 2.0 exporter (File > Export > glTF 2.0,
format glTF Binary):

- **Include:** the Dark Elf armature selected, Limit to Selected Objects. The mesh may go too; it is ignored.
- **Transform:** +Y Up on (the default).
- **Data > Armature:** Export Deformation Bones Only off (the points, `R_POINT_TRACK` and the others, are bones
  that deform nothing but carry the held items).
- **Animation:** mode Actions (one glTF animation per action), Always Sample Animations on, Sampling Rate 1.
- Each action is named by its clip code before export.
- Then the file is trimmed (`tools/animation/blender/export_pack.py`'s `trim_glb`, which the headless export runs).
  Always Sample keys every bone's rotation, translation and scale on every frame, and most never change: in the
  Dark Elf male's file 89% of the channels held one value, and the JSON describing them (10.6 MB) outweighed the keys
  (4.6 MB). The trim drops the scale channels (the reader ignores them) and the constant channels that equal the
  bone's rest (a bone without a channel holds its rest), cuts other constant channels to one key, and packs the
  animation data into one buffer view. The reader plays the same poses: every key matched the untrimmed file within
  1.1e-5, every clip kept its length. The test pack's 28 files went from 411 MB to 167 MB.

The page gets screenshots of these panels when the reader is built.

### Stacks and precedence

`hailstone.ini` `display.animation_packs` lists the packs in order, comma-separated: like `display.texture_folder`
but several ("off" or empty: none). Options › Graphics › Advanced rendering › Animations has an **Animation Pack**
list (the gamepad pack: Display › Animation pack), and the login screen's settings one beside Texture pack, that sets one pack: Off, then each folder of `animations/`. A
choice applies at once: the models already built read the packs again (as `/debug_anipack reload`), and each
animation changes as it next starts. Several packs, a path or a folder that is gone show as "Set in hailstone.ini"
and stay until another choice is made. The rule is the one the character resource tables already use
(`kZoneResourceLevel`, [formats/characters.md](../formats/characters.md)): **the first pack in the list that
defines a clip wins**; a clip no pack defines stays the model's own or borrowed one.

- Per (model code, clip code): the top pack's animation replaces that clip everywhere it plays. Two packs can each
  give some of a model's clips: precedence is by clip, not by file.
- A clip replaces the model's whole clip, every bone and its timing. There is no per-bone merge with the game's
  clip.
- Takes: an animation named with a take (`C01B`) replaces only that take. One named with the base code (`C01`)
  replaces the base and covers the held variant too: the held alias is dropped for a base code a pack overrides,
  unless the pack also gives the take. One walk is then enough for empty and armed hands. A manifest's slot
  works the same way: `[L01]` covers both takes unless it also has an `[L01B]`.
- Donors: a pack's file for a donor model reaches the models that borrow from it. An `ELM.glb` (the wood elf male)
  animates the wood elf and the Dark Elf male, whose clips are ELM's ("Why: the Dark Elf's missing clips"), since
  the two share their bone names (a classic model borrowing ELM's clips does not: "Another skeleton" above); a `DAM.glb` in the stack still wins for the Dark Elf, clip by clip. One set
  made on the donor then covers every race that borrows it.
  - Calibration then goes by the donor: the file's rest pose is compared with the rest pose of the model it was
    made on (the donor, `ELM`), not the borrowing model's, and the resulting local rotations reach the borrower
    as the game's own borrowed clips do. A borrower whose rest differs from the donor's in a bone (DAM's
    `HEAD_POINT` rests 120 degrees from ELM's; HIM's and HAM's biceps about 21) would otherwise get that
    difference added to every frame. The same is true of a file made on the borrower and given the donor's name.
- A pack is per client, like any texture pack: what another player sees is their own stack's.
- Character-level choice comes later (character settings already carry a texture pack choice,
  `src/app/client_app_options.cpp`); the first cut is the one list in hailstone.ini, with an Options row in both
  UI packs.

### The manifest

A Hailstone extension within the pack extension. A model's file may have a manifest beside it, `<code>.ini`
(`DAM.ini` beside `DAM.glb`), written by hand. It says which of the file's animations fills each of the game's
clips, in which situation, and how it plays. Without a manifest the file's animations named by clip code are used
as they are ("Reading a clip from a .glb"), so a simple pack needs none.

- **Names are the author's.** With a manifest, the file's animations keep any name, such as the library's own
  (`Combat/Staff/Walk_F`, `RPG_Attack_A_1`), so a clip can be traced back to its source. The file holds only the
  clips picked for the model, already retargeted onto its skeleton in Blender; the bone map is the author's tool
  for that and is not part of the pack ("Retargeting bought animations").
- **Slots are the game's clip codes.** A section `[L01]` fills the walk: the game still decides when a spawn walks,
  attacks or casts (the server's actions, the movement choice), and the manifest only decides which animation
  fills that moment. Every rule of the game, including when the next swing restarts an attack, is unchanged.
- **Rules, top to bottom, first match wins.** `when <conditions> -> <animation>`; every condition a rule names
  must hold. `default -> <animation>` closes a slot. A slot with no matching rule and no default stays the game's.
- **Conditions are a fixed set** the client works out per spawn, not an expression language:

  | Condition | Holds when |
  |---|---|
  | `style=<list>` | the spawn's weapon style is one of the list ("Weapon styles" below) |
  | `class=<list>` | the spawn's class is one of the list, by its short name (`WAR`, `CLR`, ... `BER`) |
  | `weapon=<list>` | every weapon the spawn holds is known to be one of the list (`1HS`, `2HS`, `1HP`, `1HB`, `2HB`, `2HP`, the item types); a shield is not a weapon, and a weapon not known yet matches no list ("Weapon kinds" below) |
  | `combat` | the spawn is aggressive (the player-state flags the EQG models' ready stance reads) |
  | `swimming` | the spawn is in water deep enough to swim |
  | `mounted` | the spawn rides a mount |
  | `self` | the spawn is the local player |

- **`game:<code>`** names the model's own (or borrowed) clip, so a rule can choose the game's animation in one
  situation and the pack's in another, without copying the game's animation data into the pack. A pack is the
  player's own; copying the game's clips in would also make it unshareable. If the model lacks that clip,
  a pack replacement cannot supply it for a `game:` reference or while packs are disabled.
- **A fidget may name the stand's animation** (`[O01]` and `[O02]` the stand's, `[O03]` the seated loop's) when the
  pack has no fidgets of its own. When the fidget comes, the animation already playing goes on from where it is,
  and so does the stand after it; started again from its first frame, it twitched.
- **Clip settings** go in a `[clip <name>]` section, each optional; an animation with none plays as the slot's
  game clip would (its looping, its hold on the last frame, EQ's rate). One rate rule is left out for a pack's
  clip: the original doubles a Luclin female's piercing and two-handed blunt or piercing attacks (actions 2 and 4,
  and the barbarian female's 5), its own clips for them being made slow, and the same pack swing played in C03
  and C04 went twice as fast in C04 (`game::pack_action_rate`, look-only):

  | Setting | Meaning |
  |---|---|
  | `loop` | `yes` or `no` |
  | `hold_last` | `yes` keeps the last frame when it ends (the game's D05 corpse pose) |
  | `range` | the part of the animation to use, in seconds (`0.20-1.45`), for a library clip longer than needed |
  | `speed` | a rate multiplier (`1.25`) |
  | `blend_ms` | the cross-fade into it, in milliseconds |
  | `stride` | walks and runs: EQ units per loop, so the rate follows the speed (`game::own_stride_rate`) |

  - **A clip named by a code** (an animation in the file called `L01`, replacing the model's outright) takes its
    `[clip L01]` section, and so does the held take it covers (`L01B` on a Luclin model).
  - **The game's own clip** takes a `[clip game:<code>]` section (`game:` and the code in any case) where a rule
    names it `-> game:<code>` or a set picks it (`single = pick ..., game:<code>`); a slot with no rule, or none
    matching, plays the game's clip as without a pack. `speed`
    multiplies the game's own rate (the doubled attacks included), and the held take (`L01B`) takes the same
    settings. The clip is the model's own, not copied into the pack: Hailstone keeps a copy of it with the settings
    (`AnimationClip::pack_game`, its frames shared). A code the model has no clip of is logged and skipped.

- **Variety: picks, sequences and combos.** A rule may name a set instead of one animation, `-> set:<name>`, and
  a `[set <name>]` section says how successive plays of the slot vary. Each play is one time the game starts the
  slot: an attack the server sends, a walk begun, a stand returned to. The original's EQG models already pick a
  swing's variant at random (`game::new_style_track`); the rest is a Hailstone extension, look-only.

  | Setting | Meaning |
  |---|---|
  | `single` | what a play normally is: one animation, `pick A, B, C` (one at random each play) or `sequence A, B, C` (in order, back to the first after the last) |
  | `combo` | `A, B, C`, or one animation that holds the whole run, or `pick A, B, C` (one of them at random each time, such as combos of different lengths): what plays once `combo_every` single plays have gone by |
  | `combo_play` | `run` (default): the whole combo on the one play that starts it, its animations back to back; `step`: one animation of it per play, in order |
  | `combo_every` | how many `single` plays come between combos: a number (`3`) or a range drawn at random after each combo (`3-5`) |
  | `reset_ms` | a pause longer than this between plays (default 3000) ends a sequence, or a `step` combo, part-way; the next play starts from the beginning |

  - **Per spawn and slot:** each spawn keeps its own count and place for each slot. A change of weapon style
    starts them again. An off-hand swing is its own slot (C06), so it has its own count.
  - **Double attack** sends two swings, so it moves the count on twice, which reads as two hits of a combo.
  - **Random draws** come from the client's own generator. What a spawn plays is each client's own: two players
    may see another's combo start on different swings, as they may see a different texture pack.
  - **A `run` combo plays out on its own:** the swings the server sends while it plays are dropped, not played
    after it. The original keeps the last attack refused while one plays and plays it once the upper body is free
    (`game::classic_may_interrupt`, the follow-up, docs/mechanics.md "Which group plays what"); after a combo several
    seconds long that would almost always add a swing, so the combo would read as one more. The dropped swings do
    not count toward the next combo, and the hits, damage and messages keep the server's timing; only the motion
    differs. What interrupts any attack in the original still interrupts a combo: death (D05), a nuke cast (T06),
    sitting, a rider's own animations. A walk or run takes the legs, as under any attack, and the combo goes on over
    the upper body.
  - **An action asked again while it plays goes on** where the game would keep its own clip playing: the nuke cast
    (T06, CastNuke) may interrupt anything, itself too, and the original then carries on the animation it plays.
    A set would draw another animation for each such play and start over from its first frame (a melee proc's
    nuke on every hit, or a defensive proc's on every hit taken), so a slot asked again for the same action while
    its animation still plays keeps that animation where it is, and the play draws nothing and counts for nothing
    (`ActorLayers::keeps_action`). One that played on the upper body alone while the legs walked keeps its place
    when they stop and join it: they take the upper body's time, where the game's own path starts the legs and
    puts the upper body at their first frame. Another action, or
    the same one once it has played through, plays as before; an attack asked again waits for the one playing, as
    in the original, and draws its own.
  - **A `run` combo may be one baked animation** that the author made to flow from swing to swing (the library's
    `1Hand_Base_Attack_A_Combo_3`, three swings in 3.9 s), or a list played back to back. `combo = pick ...` draws
    one of several each time a combo starts, so its length varies: the library's One Hand Up set has baked runs of
    three, four and five swings (`1Hand_Up_Attack_A_Combo_123`, `_1234`, `_12345`). A name given twice in a pick
    is drawn twice as often.
  - **A `step` combo's clips should start and end in the slot's stance**, as the library's standalone swings do
    (`1Hand_Base_Attack_A_1` to `_3`), since each waits for the server's next swing and a late one blends in from
    the stance. Clips made to cut into the previous swing part-way (the library's `_Combo` versions) only join well
    when swings come back to back, which the server's timing does not promise.
  - Animation names in a list are separated by commas, so a name holding a comma cannot be listed.
- **Errors are logged, not fatal.** A rule naming an animation the file lacks, an unknown condition or setting, or
  a section that is not a clip code is logged and skipped; the rest of the manifest stands.
- **Stacking stays per slot:** the top pack that defines `[L01]` owns the walk for that model, its rules whole;
  rules are not merged across packs.
- **Comments:** lines starting `#` or `;`, and the rest of a line from a `#` after a space or tab
  (`when style=DW -> game:L01   ## a note`). The example below uses `##` for the author's notes.
- **Spacing:** the amount of space never matters; the example's columns are only for reading.
  - Around `->`, any space or none: `default -> game:P01`, `default->game:P01` and an aligned form are the same.
  - The animation is everything after `->`, trimmed at both ends, so a library name with spaces inside it
    (`Combat/Staff/Walk F`) works. Only a name holding `->` itself cannot be used.
  - Conditions are separated by one or more spaces (`class=WIZ,MAG style=2B combat`). A list is separated by
    commas, with optional spaces around them (`class=WIZ, MAG`). There is no space around `=`, since a space
    ends a condition.
  - Keywords (`when`, `default`), condition names, styles, classes, clip codes and `game:` ignore case. Animation
    names keep theirs: they must match the file's exactly.

### Weapon styles

What a spawn holds, as the `style=` condition reads it. The game varies less:

- **Classic and Luclin models:** the attacks vary by weapon, because the server chooses the attack from the
  weapon's skill (`game::mechanics::attack_animation`). Every other clip has at most two takes on a Luclin model:
  A with empty hands, B holding anything (`CharacterModel::held_aliases`). The original has eight take columns
  (A..H) for what is held, but no model ships C..H, and they fall back to B
  ([formats/characters.md](../formats/characters.md) "Takes").
- **EQG models:** every sequence has style columns (BA, 1H, 2H, DW, ST, MT; `game::new_style_track`). Outside the
  attacks the original chooses only BA, 1H or DW from the primary and secondary flags: 2H and ST come only from
  the two-handed attack sequences, so a spawn carrying a two-hander walks as a one-hander. There is no shield
  column.

| Style | When |
|---|---|
| `none` | empty hands, or playing an instrument (`game::holds_instrument`) |
| `1H` | a weapon in the primary hand, nothing in the secondary, one-handed |
| `2H` | any two-handed weapon in the primary (matches `2S`, `2B` and `2P` too) |
| `2S` | two-handed slashing: a greatsword, a great axe |
| `2B` | two-handed blunt: a staff, a maul |
| `2P` | two-handed piercing: a spear, a halberd |
| `DW` | a weapon in both hands |
| `SH` | a shield in the secondary, with or without a primary weapon |

`style=2H` matches every two-handed kind, so an author who wants one two-handed set writes `2H`, and one who wants
a caster's staff apart from a warrior's greatsword writes a `2B` rule above a `2H` one. A spawn whose kind is not
known (below) has style `2H`, which only `2H` rules match.

**Deciding the style.** The server never sends another player's weapon type, only each hand's item model number
(the wear change). In order:

1. **The local player:** the item types in the primary and secondary slots, from the inventory. Exact, the
   two-handed kind included.
2. **A shield** in the secondary: `SH`. Exact for every spawn: the client already tells a shield from a weapon to
   hang it on the arm (`game::is_shield_model`, from ActorTagInfo.txt).
3. **Something in both hands**, the secondary not a shield: `DW`.
4. **Only a primary**, for another spawn:
   - the last attack the server sent for the spawn decides: C04 (EQG ST2H) is `2P`, C03 (EQG SL2H) two-handed
     slashing or blunt, which the attack does not tell apart, and another primary-hand attack `1H`. It holds
     until the spawn's primary model changes.
   - before any attack: two-handed, a guess. Two-handers are the usual weapon carried with an empty secondary, and
     casters carrying a dagger or wand are the common miss, which the first swing corrects. A wrong guess changes
     only which animation plays.
5. **The class** narrows a two-handed style to its kind: of the three two-handed skills, the ones the spawn's
   class can train (a cap above 0 in the skill caps the client already reads from the player's
   Resources\SkillCaps.txt, `game::mechanics::SkillCapTable`). A class with one is that kind: the silk casters
   (wizard, magician, necromancer, enchanter) train two-handed blunt and no other, so their two-hander is a staff,
   `2B`, never a greatsword. A class with several stays `2H`, as does a spawn whose class is not a player class
   (most NPCs). The table, not a list in the code, decides, so a server's own caps file is followed.

The guesses (two-handed before the first attack, and the kind a class gives, since an item a class may equip need
not match the skill it trains) are listed in [unknowns.md](../unknowns.md) once built, as AGENTS.md asks of a
behaviour the client cannot confirm. A table of the two-handed item models, keyed by the model number, would
settle most of them before the first swing (open points).

**Weapon kinds** (`weapon=`, built). Where `style=` asks how the hands are filled, `weapon=` asks what the weapons
are, for an animation that suits some kinds and not others: a stand that lowers a blade, which a mace held so
would not. The client knows a hand's kind only:

1. **for the local player,** from the inventory: the item type of the item that hand shows (the primary, the
   secondary or the range item), exact;
2. **for another spawn,** from its attacks: a primary piercing attack (C02) is a one-handed piercer. The slashing
   and blunt one-handers share C05, the two-handed attacks are not one kind each, and the secondary's attack (C06)
   is every kind's, so nothing else is learned. A spawn's dual-wielded secondary is never known.

What is learned holds while the hand shows the same model. A rule matches only when every weapon held is known
and of its kinds, so an unknown weapon falls through to the rule below: write the rule for the kinds that need
their own animation above the one every weapon can play.

The style is per spawn and recomputed on a wear change, an attack and an inventory change of the local player's
hands. It applies to the classic and Luclin models' pack clips first. Whether an EQG model's own style columns
should take the same decision for its non-attack sequences (a two-hander's walk from `WALK_2H`) is its own,
smaller change, as it reaches models without a pack.

**Without a manifest**, a file may still give styled clips by name: the clip code, an underscore and a style
(`L01_2H`, `P01_SH`), read as if a manifest had `when style=<style> -> L01_2H` above the plain `L01`. `DW` and
`SH` fall back to `1H`, the two-handed kinds to `2H`, then every style to the held take (`L01B`) and the base
code. A file with no styled clips plays exactly as it does without this section.

### Which attack slot plays

The server, not the client, picks an attack's slot. Each swing it sends `OP_Animation` (`net::Animation`: the
attacker's spawn id, an action number and a speed), and the action number is the slot in the clip list's order
(5 is C05, 6 is C06; `game::mechanics::old_anim_clip`). A manifest's rules then pick the animation within that
slot. A stock EQEmu server chooses the action this way (`Mob::AttackAnimation` and `Mob::DoAnim`, zone/attack.cpp
and zone/mob.cpp):

| Swing | Action | Slot |
|---|---|---|
| Main hand, one-handed slashing or blunt | 5 | C05 |
| Main hand, one-handed piercing | 2 | C02 |
| Main hand, two-handed slashing | 3 | C03 |
| Main hand, two-handed blunt or piercing | 4 | C04 |
| Main hand, hand to hand (or no weapon) | 8 | C08 |
| **Off hand, any weapon** | 6 | **C06** |

- **C06 is the off-hand swing.** Every swing of the secondary hand is sent as 6, whatever the weapon, so a dagger
  and a mace in the off hand play the same C06. A dual wielder's hands take turns as the swings arrive: C05 (or
  the main weapon's slot) for the primary, C06 for the secondary. A pack gives a dual wielder a left-hand swing in
  `[C06]`, and its main-hand slot a `style=DW` rule whose animation holds a weapon in the left hand too.
- **The original chooses the same** for its own attack animation (`game::mechanics::attack_animation`, from
  `PlayAttackAnimation`): the secondary hand (slot 14) turns any attack into C06 on a classic or Luclin model, and
  into SLSC on an EQG one.
- **With weapons of equal delay** both hands swing on one timer, and EQEmu sends 6 for a main-hand swing too: after
  each off-hand swing, the next main-hand one has an even chance of being sent as 6 instead of its own number, so
  that the arms seem to alternate. A C06 is then not always an off-hand hit; the left arm only swings more often.
- **One attack animation per 100 ms** per attacker (`attack_anim_timer`): when both hands hit in the same round the
  second one's animation is usually not sent, so a round often shows only the main-hand swing. The hits, damage
  and messages are not affected.

### Example manifest

`DAM.ini` beside a `DAM.glb` holding seven animations retargeted from a bought library, named as the library names
them. The header is the author's reference; the client reads only the sections and rules.

```ini
##  DAM.ini: animation rules for the Dark Elf male (DAM.glb beside this file)
##
##  [<code>]          a game clip ("slot") this file fills. The game decides WHEN it plays; the rules below
##                    decide WHICH animation plays then.
##  when <conditions> -> <animation>    tried top to bottom, the first whose conditions all hold wins
##  default -> <animation>              when no rule matched; without it the game's own clip plays
##  game:<code>       the model's own clip from the game files (not copied into this pack)
##  [clip <name>]     settings for one animation of DAM.glb: loop, hold_last, range, speed, blend_ms, stride;
##                    [clip game:<code>] for the game's own clip where a rule names it game:<code>
##  set:<name>        a [set <name>] section: single (one, pick or sequence), combo, combo_play (run or step),
##                    combo_every, reset_ms
##
##  Styles (style=)
##  +-------+------------------------------------------------------------------------+
##  | none  | empty hands, or playing an instrument                                  |
##  | 1H    | one-handed weapon in the primary, nothing in the secondary             |
##  | 2H    | any two-handed weapon (also matches 2S, 2B, 2P)                        |
##  | 2S    | two-handed slashing: greatsword, great axe                             |
##  | 2B    | two-handed blunt: staff, maul (the silk casters' two-hander)           |
##  | 2P    | two-handed piercing: spear, halberd                                    |
##  | DW    | a weapon in each hand                                                  |
##  | SH    | a shield in the secondary, with or without a weapon                    |
##  +-------+------------------------------------------------------------------------+
##  Other conditions: class=WAR,CLR,...  weapon=1HS,1HP,...  combat  swimming  mounted  self (the local player)
##
##  Clip codes
##  +-----------+------------------------------------------------------------------------+
##  | L01 L02   | walk, run                                                              |
##  | L03 L04   | running jump, standing jump                                            |
##  | L05       | falling                                                                |
##  | L06 L08   | crouched walk, crouch                                                  |
##  | L07       | climbing                                                               |
##  | L09       | treading water                                                         |
##  | L10-L12   | riding a mount; P09 too                                                |
##  | P01       | stand (the passive pose every other clip returns to)                   |
##  | P02       | sit down (played backward to stand up)                                 |
##  | P03       | turning in place                                                       |
##  | P05       | kneel                                                                  |
##  | P06       | swimming                                                               |
##  | P07       | sitting (held)                                                         |
##  | P08       | stand, after an action                                                 |
##  | O01-O03   | idle fidgets: standing, after an action, sitting                       |
##  | C01       | kick                                                                   |
##  | C02       | one-handed piercing                                                    |
##  | C03       | two-handed slashing or blunt                                           |
##  | C04       | two-handed piercing                                                    |
##  | C05       | one-handed slashing or blunt, frenzy, throwing                         |
##  | C06       | off-hand attack (every secondary-hand swing, any weapon)               |
##  | C07       | bash                                                                   |
##  | C08       | hand to hand                                                           |
##  | C09       | shooting a bow                                                         |
##  | C10       | swimming attack                                                        |
##  | C11       | round kick                                                             |
##  | D01-D04   | taking a hit                                                           |
##  | D05       | death (the last frame is held as the corpse)                           |
##  | T01-T03   | playing a drum, a lute, a horn                                         |
##  | T04-T06   | casting: buffs, heals, nukes                                           |
##  | T07-T09   | flying kick; tiger claw and dragon punch; eagle strike                 |
##  | S01-S29   | socials and emotes: cheer, wave, bow, dance, laugh, salute ...         |
##  +-----------+------------------------------------------------------------------------+
##  Codes not listed here (P04) have no confirmed use.


## L01: walk. Staff users lean on the staff, two-handers carry the weapon on the shoulder,
## shield users keep the shield up; everyone else keeps the game's walk.
[L01]
when style=2B   -> Combat/Staff/Walk_F
when style=2H   -> Combat/TwoHanded/Walk_F
when style=SH   -> Combat/Shield/Walk_F
default         -> game:L01

## L02: run. One run for every armed spawn; empty hands keep the game's.
[L02]
when style=none -> game:L02
default         -> Combat/Armed/Run_F

## P01: stand. Casters with a staff get a calm idle out of combat and a ready stance in it.
[P01]
when class=WIZ,MAG,NEC,ENC style=2B combat -> Combat/Staff/Idle_Ready
when class=WIZ,MAG,NEC,ENC style=2B        -> Combat/Staff/Idle_Relaxed
when style=SH                              -> Combat/Shield/Idle
default                                    -> game:P01

## C03: two-handed slashing or blunt attack. The staff swing for staff users, the library's
## heavy swing for everyone else.
[C03]
when style=2B   -> Combat/Staff/Attack_A
default         -> RPG_Attack_A_1

## C05: one-handed slashing or blunt attack. A one-hander, with or without a shield, swings its first
## swing, and after every three to five of those plays the whole three-swing combo on one swing.
[C05]
when style=1H,SH -> set:OneHandSwings
default          -> game:C05

## The one-handed swings: swing 1 flowing into swing 2 most of the time (1Hand_Up_Attack_A_S12, joined in
## Blender from swing 1's strike and the library's 1Hand_Up_Attack_A_2_Combo, which starts where that strike
## ends); now and then a combo of three, four or five swings, chosen at random and played through. Swings that
## come while it plays are dropped.
[set OneHandSwings]
single      = 1Hand_Up_Attack_A_S12
combo       = pick 1Hand_Up_Attack_A_Combo_123, 1Hand_Up_Attack_A_Combo_1234, 1Hand_Up_Attack_A_Combo_12345
combo_play  = run
combo_every = 3-5


## Clip settings

## The staff walk covers 6.5 EQ units per loop: its rate follows the spawn's speed.
[clip Combat/Staff/Walk_F]
loop = yes
stride = 6.5

[clip Combat/TwoHanded/Walk_F]
loop = yes
stride = 6.8

## The library's swing is 2.4 s with a long recovery; keep the strike and the start of the
## recovery, so the next swing does not cut the strike off.
[clip RPG_Attack_A_1]
range = 0.00-1.30
blend_ms = 80

## The game's run, where L02 plays it (empty hands), a little quicker.
[clip game:L02]
speed = 1.1
```

### Applying it

- A new `assets::AnimationPacks` index: the ordered stack, each pack's files found once and read when a model they
  cover is built, a generation counter like `TextureOverrides::generation` (`src/assets/texture_overrides.h`),
  rebuilt aside and swapped while models build on threads, as the texture index is.
- The hook is `CharacterLibrary::build` (`src/assets/character.cpp`): after the clip assembly and the take-alias
  pass, overridden codes are replaced from the stack and `held_aliases` recomputed for them. The model caches drop
  and rebuild on a generation change, as the item models and dresses do at `check_item_pack`
  ([shared-asset-memory.md](shared-asset-memory.md)).
- A manifest's animations join the model's clip map under their own names, and each slot keeps its rules beside
  it. Styled clips without a manifest join under theirs (`L01_2H`), which cannot meet an EQG track's
  (`WALK_2H_1`). `CharacterModel::clip(code, holding)` gains the spawn's situation (style, class, combat,
  swimming, mounted, self) and runs the slot's rules; the style itself is a small pure function in `game/` (the
  hands' models, the shield test, the last attack, the local player's item types, the class), beside
  `holds_item`. The rules run when the situation or the slot changes, not every frame.
- Look-only: the spawn's collision, nameplate, sounds and every rule are untouched, as for the texture packs and
  M2.
- Trying and reloading without a restart (`docs/commands.md`): `/debug_anipack_play <animation>` reads one
  animation of the model's file in the packs (`assets::read_pack_animation`, on the file thread's reader, from a
  copy of the skeleton) and the renderer plays it on the whole body, looping (`ActorRenderer::set_debug_clip`).
  `/debug_anipack reload` reads the files again for every model a library built (each noted with its library's
  mutex, `assets::note_pack_model`): a copy of each model the packs reach is stripped of what they gave and given
  it again on the reader (`reapply_animation_packs`), then laid into the model in place on the frame's thread,
  under that mutex (`merge_pack_reload`). No clip is erased or moved, since the layers hold pointers to the clips
  they play; a clip code a pack gave a model with none of its own, and gives no more, stays until a restart. Such
  models are built non-const for that.

## Export: the model into Blender

The first step an author needs is the model itself, with its skeleton and its existing clips as reference.
Built (`write_character_glb`, `src/assets/gltf_character.h`; `chrdump --gltf`, `tools/chrdump.cpp`):

- **`chrdump [--luclin] --gltf <file.glb> CODE`** reads the model the way the client builds it (archives per
  eqclient.ini, `--luclin` for the Luclin models) and writes a binary glTF 2.0:
  - the body mesh in its default look (`CharacterLibrary::dress` with a default appearance), for reference. Each
    textured material's image is decoded as the client draws it (a Luclin model's layered materials composed) and
    written as a PNG beside the .glb, named by the material (`DAMCH0101_MDF.png`), so Blender shows it textured.
    `--primary N` and `--secondary N` dress it holding item model `IT<N>`, skinned to the bone the game hangs it
    from (R_POINT, L_POINT or SHIELD_POINT), so an author can see how a weapon faces through a new clip. Only an
    extension item's own moving parts are left out;
  - the armature: every bone a node named with the model's exact track name (DAMPEBIP01_TRACK, ...), in the model's
    bone order, parented as the skeleton is, its rest pose (the "" clip) the node's transform;
  - every clip the model has (its own and its borrowed, takes included; an EQG model's classic codes too) as a
    named animation (L01, C01B, ...), so the author sees the baseline timing and can work over it or discard it.
    Its keys are the clip's frames at its `frame_ms`, every bone keyed in every clip (a channel that never changes
    with one key), so the clip reads back as it plays. The animation's extras give `hailstone_frame_ms` and
    `hailstone_borrowed`;
  - skinned: the inverse bind matrices are the rest pose's (WLD vertices follow one bone, weights {1, 0, 0, 0},
    [wld.md](../formats/wld.md)), an EQG model's its own.
- The turn from EQ's Z up to glTF's Y up is on the root bones alone; every other bone's local transform is EQ's
  own. Blender's importer turns Y up back to Z up, so the root rests there as in EQ.
- The game folder is read-only: an output path inside it is refused.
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
   the face, hair and robe bones, the points) hold the model's own stand (the first frame of its P01), following
   their parents: a Luclin rest pose is far from any pose the game shows in some of them (the Dark Elf's
   `HEAD_POINT` 120 degrees, the deltoids up to 57, the knees), and its feet point down. The feet are calibrated
   from that stand too. Each result is baked to keys
   on the Dark Elf armature as an action named by its clip code.
5. **Ground:** each clip is put on the floor by the lowest vertex of the bones the map drives, once for the clip
   or, for clips that go down to the floor (sits, deaths, ducks, jumps, turns), on every frame. Vertices of
   unmapped bones are left out: the Dark Elf's robe, held in the stand, hangs below a seated body and lifted it
   0.85. Clips grounded per frame are baked on each model of a skeleton family, not copied: the grounding is the
   body's. The scripts in [tools/animation/blender](../../tools/animation/blender/README.md) do all of this.
6. **Check:** bones that flip, feet that sink or slide, clips of the wrong length and bones left at rest show in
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
- Tests for the manifest: rules in order and the first match winning; every condition of a rule holding; `default`
  and a slot without one; `game:` references, and a `[clip game:<code>]` section's settings reaching them (and their
  held take) but not the slot without a rule; a clip named by a code taking its section's settings; each clip setting (`range` trimming, `stride` setting the rate,
  `hold_last`); a missing animation, an unknown condition or setting logged and skipped; precedence per slot across
  two packs; a donor's file reaching a borrowing model and the model's own file winning.
- Tests for sets: `pick` draws among its animations; `sequence` goes in order and wraps; a combo starts after
  `combo_every` single plays (a fixed number, and every count of a range reached), then a new count is drawn; a
  `pick` combo draws among its animations each time (a repeated name twice as often); a
  `run` combo plays its list back to back on one play, drops the swings that come while it plays (no follow-up after
  it, and they do not count) and is still cut by death, a nuke cast and sitting; a `step` combo goes one part per
  play and a pause past `reset_ms` ends it part-way; a style change starts the count again; each spawn and slot keeps
  its own (a test clock, `tests/manual_clock.h`, and a seeded generator).
- Tests for weapon styles: the reader's styled names (`L01_2H`, `P01B_SH`, a style it does not know refused); the
  fallback chain (`2S`, `2B` and `2P` to `2H`; `DW` and `SH` to `1H`; then the held take, then the base); the
  style from the hands (a shield, both hands, the local player's item types, a C03 or C04 attack then a primary
  change, the guess before an attack); the class from a skill-caps table (one two-handed skill gives its kind,
  several give `2H`, an NPC class `2H`); a pack without styled clips playing as before.
- A live check: the Dark Elf walking, fighting and casting on the author's client with the pack in the stack.

## Open points

- **Race keys:** a pack manifest mapping a race and gender to a model code (`[race 6 male]` → DAM), so one file
  set covers a race's models without naming codes: later, once codes prove the right key.
- **Triggered new codes:** a clip code the game's action mapping never requests plays on nothing; replacing or
  supplying a code the mapping reaches is what a pack does, and adding whole new animations wants a trigger (a
  server's action or an add-on), which is its own matter.
- **Two-handed item models:** a table of the item model numbers that are two-handed weapons (staves,
  greatswords, halberds), so another player's style is known before their first swing ("Weapon styles"). Not
  ActorTagInfo.txt unless it proves to carry the kind; a hand-made table would need a source that is not the
  game's data files.
- **More styles:** mounted, a bow, or the one-handed kinds (`1S`, `1B`, `1P`), if authors ask for them. Each falls
  back to an existing style, so adding one later changes no pack.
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
