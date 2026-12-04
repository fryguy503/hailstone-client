# M2 models

The `m2` extension ([extensions.md](extensions.md)) is for models in the M2 format, read from a folder of MPQ
archives ([formats/mpq.md](formats/mpq.md)). The folder may be another game's data folder the player owns, or
archives of freely licensed models made with any MPQ tool. Hailstone ships no models. It reads the folder and never
writes there. Like the glTF model overrides ([graphics.md](graphics.md) "Model overrides"), this changes the look
only: collision, picking and every game rule keep the zone's own meshes.

Here the **reference client** is the game client the M2, MPQ, BLP and DBC formats were made for, whose reconstruction
the rules are checked against (reference only, no code copied), and a **reference data folder** is its data folder.

It is built in unless CMake is given `-DHAILSTONE_M2=OFF`. It needs bzip2, which CMake fetches (version 1.0.8).

## Status

| Part | State |
|---|---|
| MPQ archives: reading, and a folder's search order | done |
| BLP textures ([formats/blp.md](formats/blp.md)), decoded wherever a texture is | done |
| Static M2 models ([formats/m2.md](formats/m2.md)), versions 264 and 272: in place of zone objects, and added | done |
| Item models: weapons and shields in hand, on the ground and in the item preview, by Item.dbc id or by model, and their glows and own moving parts in hand ("Item models") | done |
| M2 animation: sequences, bones and their tracks read and sampled, a model posed ([formats/m2.md](formats/m2.md) "Animation"); not yet drawn | done |
| M2 particle emitters and ribbons read and run over time ([formats/m2.md](formats/m2.md) "Particles") | done |
| M2 spell effects: looks from `eqspell_overrides.txt` and `spell_visuals.txt` (or the archive folder's spell tables) on EQ's cast and impact stages, at the spawn's points; `m2spells` ("Spell effects") | done |
| Spell kit sounds at the cast and impact stages, in place of the game's | done |
| The missile's sound, looping on it as it flies | done |
| The state kit: a look on a spawn while a buff or debuff lasts (the player's, its pet's, its target's) | done |
| The missile stage: a look's missile model on the server's spell missiles (bolt spells) and on a projectile thrown for it (other instant damage, modern lighting) | done |
| Ribbons drawn: in spell effects and on held items | done |
| Particles drawn as models: a cone of cold's shards, a whirlwind's funnel, floating skulls | done |
| WMO models: an extension of their own | later |
| Animated M2 drawn: a held item's batches' colour, transparency and texture motion, and its layers | done |
| Posed M2 drawn (bones moving the mesh) in the character renderer, characters ([research/m2-characters.md](research/m2-characters.md): a proposal) | later |

## The archive folder

The texture pack names its archive folder, in `m2/assets.txt`, so choosing the pack (`display.texture_folder`, or
the viewer's `--textures`) is all a player sets. `key = value` lines, `#` starting a comment:

```ini
mpq = D:\Games\WoW335\Data     # one holding a Data folder of archives, or the archives themselves;
                                # absolute, or relative to the pack's folder
mpq_locale = enUS               # optional: the locale folder to search; not given: enUS when there is one,
                                # else the first
```

A pack without the file, or without `mpq`, reads no archives: its models come from loose files in `m2/` and
`models/<zone>/` alone. The file is read each time the pack is set, with the pack's other files. Naming it opens
nothing: the archives open the first time a model asks for them, so a client without models from them starts as
before. An absolute folder is one machine's, so a pack given to someone else needs its `mpq` changed, unless both
keep the archives at the same place relative to the pack.

`assets.mpq` and `assets.mpq_locale` in `hailstone.ini`, where the folder was named before, are no longer read; the
log says so once when they are still set.

## Models in zones

In the texture pack's `models/<zone>/` folder (the folder `display.texture_folder`, or the viewer's `--textures`,
chooses; folder and file names in any case), beside the `.glb` replacements ([graphics.md](graphics.md) "Model
overrides"):

- **`<object>.m2`**, with its `<object>00.skin` beside it: drawn in place of the zone object of that name
  (`TREE1_ACTORDEF` or `TREE1`), as a `.glb` is.
- **`<object>.m2ref`**: a few `key = value` lines, `#` starting a comment, drawn in place of that object:

  ```
  model = World\Doodads\Trees\Tree01.m2                                  # a name in the archive folder (m2/assets.txt)
  # or: file = tree.m2                                                   # an .m2 beside the .m2ref
  scale = 1      # the model's units times this; 1 when not given
  turn = 90      # degrees about the up axis, counter-clockwise seen from above; 0 when not given
  texture = Item\ObjectComponents\Weapon\Sword01Blue.blp   # fills the replaceable texture slots (an item's or a
                                                         # creature's skin), which are left out without it
  ```
- **`placements.txt`**: objects added to the zone, one a line, `#` starting a comment:

  ```
  # model file      x      y     z   [turn [scale]]
  tree.m2ref        760   -70    0
  lamppost.m2ref    690   -25    0    90
  barrel.glb        680    12    0    45   1.5
  ```

  The model file is an `.m2`, `.m2ref` or `.glb` of the same folder. x, y and z are the zone's frame: the three
  numbers `/loc` prints, in its order (the frame the zone's own objects are placed in, `game::door_transform`).
  turn is in degrees, counter-clockwise seen from above. Each model file is loaded once and drawn at each of its
  places. An added object is drawn only: nothing collides with it.

An `.m2ref` may also move the model: `roll = <degrees>` about the forward axis (x), `tilt = <degrees>` about the left
axis (y) and `offset = <x> <y> <z>`. The model is scaled, rolled, tilted and turned in that order, then moved by the
offset.

A model's units are its own: scale sets its size in the zone. The models of a reference data folder are in yards. Its
trees at scale 3 stand well over the zone's own (docs/unknowns.md); authors choose the scale for each model.

### Textures

An M2's textures are named by file (`World\...\Tree.blp`). When a zone loads, the extension gives it each BLP its
drawn objects name, from the archive folder, or else from a file of that name (without its folders) in the zone's
models folder. A texture pack's replacement of the same name still comes first, as for any texture. A loose `.m2`
can therefore ship with its `.blp` files beside it.

### What is drawn

The static mesh, a part a batch. Layers drawn over others, replaceable textures and the modulate blends are left
out ([formats/m2.md](formats/m2.md) "What is drawn"). What is left out is logged when the model loads. A model left
with nothing to draw, such as a character model whose skin comes from the game's tables, is not used.

## Item models

An item's model is the number in its `idfile` (`IT63` is 63), which the item, spawn and wear-change packets carry. The
texture pack's `m2/eq_item_model_overrides.txt` gives a model number an M2, drawn held in a hand, dropped on the ground
and in the item preview. It comes before the game's own model of the number, so a low number (`IT63`) replaces the
game's model of it everywhere it is shown. Numbers from 1,000,000,000 up are the pack's alone: the game's archives
are not searched for them.

Held items, and the dressed characters holding them, are built again when the texture pack changes, so a pack set in a
character's own settings (after character select built the items without it) shows from that zone on. A change
in the options shows on the next zone, as the pack's textures do.

### The m2/ folder and its override files

Everything the extension reads from the texture pack, but for a zone's objects (`models/<zone>/`), is in the pack's
`m2/` folder (any case): the override files, and the loose `.m2`, `.skin`, `.anim` and `.blp` files they name that
the archive folder does not have. A name is looked for in the archive folder first, so a loose file adds a model or
a texture and never replaces one the archives have. The folders of before, `items/` and `effects/`, are not read.

The extension's override files are blocks of `key = value` lines, each block starting at a `[kind number]` header
and running to the next one:

- `#` starts a comment, to the end of the line.
- Kinds and keys are matched in any case; blank lines and spaces around words do not count.
- Numbers are 1 to 2,147,483,647.
- A header that does not read, and the lines up to the next header, are skipped. So is a line that is not
  `key = value`, or one before the first header.
- The same header given twice: the later block is used.
- A value that does not read leaves its block out. An unknown key is skipped. Each problem is logged with its line.

### `m2/eq_item_model_overrides.txt`

One `[model <n>]` block for each model number. The file starts best with this example, all keys given; it is
commented out, so it is never read as a model:

```ini
# eq_item_model_overrides.txt: EQ item models (the IT<n> an item's record names), replaced or added.
# A full example with every key. It's commented out; copy it, remove the '#'s, and change what you need.
#
# [model 1000012345]          # the IT number: below 1000000000 changes EQ's own model,
#                             # from 1000000000 up is a model only this pack has
# itemdbc     = 19019         # the look of Item.dbc row 19019: its model, texture, kind and glows
#                             # (item_visuals.txt's [itemdbc 19019], else the archive folder's
#                             # tables); every key below overrides what it gives
# m2model     = Item\ObjectComponents\Weapon\Sword_1H_Example.m2
#                             # the M2: a name in the archive folder, else a file in m2/;
#                             # left out (and no itemdbc): EQ's model is kept (below 1000000000 only)
# m2texture   = Item\ObjectComponents\Weapon\Sword_1H_Example.blp
#                             # the texture on the M2; left out: the M2's own
# kind        = blade         # how it's held: blade, shield, whip or other; left out: the game's rules
# scale       = 1.0           # size                                           (default 1)
# turn        = 0             # degrees about the up axis                      (default 0)
# roll        = 0             # degrees about the forward axis                 (default 0)
# tilt        = 0             # degrees about the left axis                    (default 0)
# offset      = 0 0 0         # x y z moved, forward, left, up                 (default 0 0 0)
# effect0_m2model = Spells\Example_Glow.m2
#                             # a glow at attachment point 0 (0-4), or none to drop that slot;
#                             # on EQ's own models the glow sits at the model's origin
# effect0_scale   = 1.0       # its size                                       (default 1)
# effect1_m2model = Spells\Example_Spark.m2
# effect1_scale   = 1.0
# own_effects = yes           # the M2's own moving parts (sparks, glowing and animated layers)
#                             # played on it; no: drawn still, without them  (default yes)

[model 1000000000]
itemdbc = 19019
scale   = 2

[model 63]
# EQ's own IT63, with a glow
effect0_m2model = Spells\Example_Glow.m2
```

- **New items take numbers from 1,000,000,000 to 2,147,483,647.** EQEmu's items go no higher than about 100,000, so
  a model there never takes the place of one the game has. A server owner gives a new item `idfile` `IT1000000000`
  and up. Above 2,147,483,647 the number does not fit the signed integer the server is thought to turn `idfile`
  into (docs/unknowns.md). A player without the model (a stock RoF2 client, or Hailstone without the pack) holds
  nothing in that hand. A block from 1,000,000,000 up must give `m2model` or `itemdbc`.
- **itemdbc** takes an item's whole look by its Item.dbc id: `item_visuals.txt`'s block for it, else the archive
  folder's Item, ItemDisplayInfo, ItemVisuals and ItemVisualEffects tables, read as the client reads them
  ([formats/dbc.md](formats/dbc.md) "The item tables"). Only held items have a look: weapons, shields and off-hand
  holdables. The block's own keys override what it gives, each on its own (a glow slot's model and size apart).
- **m2model** is looked for in the archive folder first, then as a file of that name in `m2/` (any case), then as
  a path under `m2/` (`Weapons/axe.m2`). Its skin is beside it. A block below 1,000,000,000 without one (nor an
  itemdbc) keeps the game's model of the number, with the block's `kind` and glows.
- **kind** says how the item is held where the game's rules go by the model number: `shield` puts a secondary on
  the shield point and gives a shield's block sound; `blade`, `whip` and `other` give those swing and block sounds.
  Without it the game's rules for the number decide (for a new number: held as a weapon, not a shield). Through
  itemdbc it is Hailstone's choice from the Item.dbc row: a shield's inventory type is `shield`; axes, polearms,
  swords, fist weapons, daggers and spears are `blade`; the rest `other`.
- **The grip is the origin**, as for the game's own item models. A reference data folder's weapons lie as the game's
  do: the blade along x from the grip, a shield's face across y. Its one-handed sword at scale 2 is a little longer
  than the game's IT1. `roll`, `tilt`, `turn` and `offset` fit any other model to the hand: it is scaled, then
  rolled, tilted and turned, then moved.
- **Glows** play their model over and over for as long as the item is shown, on the hand that holds it. On an M2,
  slot `i` is at the model's attachment `i`, and is left out when the model has none, as the client leaves it out.
  On the game's own models, which have no attachment points, every glow is at the model's origin (moved by
  `offset`; Hailstone's, as the game draws no such glow). A glow moves and scales with the model. Its model is read
  as a spell effect's ([Spell effects](#spell-effects)): the archive folder, else `m2/`; a table's `.mdx` name is
  the `.m2` of that name.
- **It is drawn animated**, unless `own_effects = no`: each batch with its colour, transparency and texture motion
  every frame (its first sequence looping, its global sequences on theirs), in the character renderer and lit as
  the item is; the layers over another too, the item's own (replaceable) texture's included; an add with alpha
  (blend 4) scaled by it; a texture that wraps repeats. A batch on the environment map is not drawn yet. Without
  it (`own_effects = no`, and on the ground) it is drawn still, without its layers.
- **Its posed parts** play on the hand as an effect, placed and turned exactly as the item: the M2's particle
  emitters and ribbons (such as the streaks off a sword's lightning), and the batches that hang from a bone that moves (a billboard, which turns to the camera, or one with
  more than one key), which the still mesh, drawn unposed, leaves out. A batch on the item's own texture stays in
  the still mesh. Bones that move the item's mesh itself wait for posed M2s in the character renderer.
- **Textures** are read as a zone's are: the archive folder, else a file of that name in `m2/`.

### `m2/item_visuals.txt` and m2items

`item_visuals.txt` holds `[itemdbc <n>]` blocks: the look of Item.dbc row `n`, with the keys `m2model`,
`m2texture`, `kind` and `effect<0-4>_m2model` / `_scale`. A block here is what `itemdbc = n` takes, before the
archive folder's tables; edit one to change that look everywhere it is used, or add one of your own numbered from
1,000,000,000 up. The file is optional: without it `itemdbc` reads the archive folder.

The `m2items` tool writes it from an archive folder, a block for each held item, to a folder you name (never the
archive folder). When that folder has no `assets.txt`, it writes one naming the archive folder by its full path, so
the folder copied into a pack as its `m2/` reads those archives:

```sh
m2items /storage1/eq/m2/Data out/
```

```ini
[itemdbc 19019]
# Sword_1H_Example (display 12345, class 2 subclass 7, inventory type 13, item visual 156)
# attachment points: 0, 1, 2, 3, 4
m2model   = Item\ObjectComponents\Weapon\Sword_1H_Example.m2
m2texture = Item\ObjectComponents\Weapon\Sword_1H_Example.blp
kind      = blade
effect0_m2model = Spells\Example_Glow.m2
effect1_m2model = Spells\Example_Spark.m2
```

Item.dbc holds no item names (the server gives them), so the comment after each header is the model's name, the
display, the class, subclass and inventory type, and the item visual its glows come from. A second comment lists
the model's attachment points 0 to 4: an effect slot whose point the model lacks is not drawn, so a table that names
one glow in all five slots shows it only where the model has a point (`none` when it has none; `unknown` when the
model is not in the archive folder). Writing the file again
keeps its blocks numbered from 1,000,000,000 up, as they are written, and writes the rest anew. Copy it into the
pack's `m2/` folder to use it.

The files are read again each time the texture pack is set (at start, when a character's settings set it, when it
is changed), and each model, look and glow they give is worked out once for that pack, when it is first shown. A
character already drawn keeps the model it was drawn with until it is dressed again (its look changes, or the zone
loads again). The pack's `items/` folder of before (`IT<n>.m2ref` files) is not read; a line in the log says so.

## Spell effects

M2 models can play as an EQ spell's cast or impact stage, each at a point of the spawn (its head, chest, hands,
feet), and fly as its missile. Two files in the texture pack's `m2/` folder give spells their looks:

| File | Holds | Written by |
|---|---|---|
| `eqspell_overrides.txt` | `[spell <n>]` and `[effect <n>]`: which look, or which one model, each stage of an EQ spell gets | you; `m2spells` writes a starting one |
| `spell_visuals.txt` | `[spell_visual <n>]`: what a look is, the models each of its kits puts at the spawn's points, and its sounds | `m2spells`, plus your own from 1,000,000,000 up |

Both are read again each time the texture pack is set. `spells.txt`, the one-line-a-stage file of before, is no
longer read; the log says so when a pack still has one.

### `m2/eqspell_overrides.txt`

`[spell <n>]` is an EQ spell id; `[effect <n>]` an effect number (the spell file's `spell_anim`, or an
OP_SpellEffect or nimbus packet's). For each stage, what plays is the `[spell]` block's, else the `[effect]` block's,
else the game's own emitters. A `[spell]` block works for a spell the client's spell file lacks, and an `[effect]`
block for a number past the game's own effects (from 1,000,000,000 up, a number only the pack has).

```ini
# [spell 2345]                # or [effect 13]; from 1000000000 up: an effect only this pack has
#
# spelldbc     = 133          # every stage from Spell.dbc row 133's look; or:
# spell_visual = 67           # every stage from look 67 (spell_visuals.txt, else the archive folder)
#                             # (one of the two, or the per-stage keys below, which take their place)
#
# <stage> is casting (while casting, on the caster), landing (as it lands: on the target, and the
# look's cast and casterimpact kits on the caster), flight (in flight: the look's missile model on
# the server's spell missile, or on a projectile thrown for it) or lasting (while its buff or debuff
# lasts, on the spawn it is on); each stage uses one of _m2model, _spell_visual or _spelldbc:
# casting_m2model      = Spells\Holy_Precast_High_Base.m2
#                                # one M2, at the feet: a name in the archive folder, else a file
#                                # in m2/; none: nothing plays for this stage
# casting_spell_visual = 67      # a look: spell_visuals.txt's, else the archive folder's
# casting_spelldbc     = 133     # Spell.dbc row 133's look
# casting_scale        = 1.0     # size, times each model's own                 (default 1)
# casting_seconds      = 0       # how long it emits; 0: its animation's length, at least 1 s
#                                # (a missile plays until it lands)
# casting_keepeq       = no      # yes: EQ's own emitters play too              (default no)
# casting_sequence     = 0       # which animation of each M2 plays, by index   (default 0)
# casting_offset       = 0 0 0   # x y z moved: forward, left, up               (default 0 0 0)
# casting_turn         = 0       # degrees about the up axis, to the left       (default 0)
# casting_pitch        = 0       # degrees its front tips up, as a plane's nose (default 0):
#                                # 90 points its bottom forward, -90 its top
#
# landing_m2model      = Spells\Holy_ImpactDD_High_Base.m2
# landing_scale        = 2.0
# landing_seconds      = 3
# landing_keepeq       = yes
# landing_sequence     = 0
# landing_offset       = 0 0 0
# landing_turn         = 45
#
# flight_m2model       = Spells\Frostbolt.m2
#                                # none: no projectile is drawn (EQ's, or Hailstone's bolt)
# flight_scale         = 1.0
# flight_keepeq        = no      # yes: Hailstone's bolt, or the server missile's own emitters, too
#
# lasting_m2model      = Spells\Ice_Precast_Uber_Head.m2
#                                # while your buff or debuff lasts, on the spawn it is on: you, your
#                                # pet or your target (the only ones the client knows); on you, any
#                                # debuff too, whoever cast it
# lasting_scale        = 1.0
#
# Any key of spell_visuals.txt changes the look this block plays, for this spell (or effect) alone;
# spell_visuals.txt stays as m2spells writes it. Its <kit> is the look's, as spell_visuals.txt's
# example says (precast plays at the casting stage; cast, impact, casterimpact and targetimpact at
# landing; missile at flight; state at lasting):
# cast_attach0_pitch        = 90      # the cast kit's extra model 0 tipped forward (Cone of Cold's cone)
# impact_chest_m2model      = none    # a model dropped from the look
# precast_righthand_m2model = Spells\Fire_Precast_Hand.m2
#                                     # a model replaced, or added where the look has none
# precast_righthand_scale   = 2.0
# cast_sound                = Sound\Spells\ConeofColdHand.wav
```

The `landing_`, `flight_` and `lasting_` keys are the same. A block that gives one stage two of `_m2model`,
`_spell_visual` and `_spelldbc`, or both `spell_visual` and `spelldbc`, is left out. A look that cannot be found (a
`spell_visual` in neither place, a `spelldbc` row the archive folder lacks or with no look) is logged once, and the
game's own effect plays; so does a look with no model for the stage (one whose kit has a sound alone, or that has no
missile). Only `_m2model = none` leaves a stage with nothing.

The stages are named apart from the look's kits (precast, cast, impact...), because the look's own keys share the
file. Before, they were `cast_`, `impact_`, `missile_` and `state_`; the log names such a key with its new name and
skips it, but for `missile_m2model` and `missile_scale`, which are the look's own keys now.

#### Changing a look for one spell

Any key of `spell_visuals.txt` in a `[spell]` or `[effect]` block changes the look that block's stages play, for that
spell or effect alone, as `eq_item_model_overrides.txt` changes an item's look over `item_visuals.txt`'s:
`spell_visuals.txt` stays as m2spells writes it. A model's key changes that model and leaves the rest of it as the
look has it; `m2model = none` drops it; one the look lacks is added when its keys name an `m2model`, else they do
nothing (logged once). A kit's `sound` replaces the kit's. Cone of Cold (look 1007) with its cone pointed ahead and
its chest burst on the target left out:

```ini
[spell 5345]
spell_visual         = 1007
cast_attach0_pitch   = 90     # the look's cast kit's extra model 0: the cone, tipped forward
impact_chest_m2model = none
```

How a look's kits map onto EQ's stages:

| Stage | EQ's | Plays |
|---|---|---|
| casting | cast | the `precast` kit, on the caster |
| landing | impact | on the target: `targetimpact`, else `impact` (as `Spell_C_GetAppropriateImpactKit` picks); on the caster: `cast` and `casterimpact` |
| flight | missile | the `missile` model, on the projectile |
| lasting | (Hailstone's) | the `state` kit, on the spawn the buff or debuff is on, while it lasts |

The missile flies on what the spell throws:

- A bolt spell (target type 1): on the server's missile, in place of its flight's emitters and, in the modern
  lighting, of Hailstone's bolt that follows it ([graphics.md](graphics.md) "Spell bolts and comets"), which is drawn
  no more while the look flies (its light and sparks included; `flight_keepeq = yes` keeps the bolt).
- Other instant damage (a single-target nuke, a comet, an area round a target), in the modern lighting: a projectile
  is thrown for the look alone, timed as Hailstone's bolts are, and never drawn itself. The look flies the straight
  line from where it leaves to where it lands (a comet's fall is straight already), and the spell's impact waits
  for it to arrive. A spell with no missile look gets no projectile.

x is along its flight, z up; it plays its sequence over and over until the projectile lands or
bursts, then emits no more and ends when its last particles have. A spell with nothing thrown (heals, buffs, damage
over time; and in the classic lighting every spell but the bolt spells) has no missile stage.

### State looks

The lasting stage is Hailstone's: EQ has no stage for a buff that lasts. A look's `state` kit plays on a spawn for as
long as the spell's buff or debuff is on it, its models at the spawn's points as the cast and impact kits' are,
looping their sequence; as the buff fades it emits no more, and ends when its last particles have. One look a spell
on a spawn, however many slots hold it.

The player's own casts show one: a buff or debuff whose caster is the player, by its id (OP_Buff gives it for the
player's own buffs) or its name (the buff windows give it). So does a debuff (a detrimental spell) on the player,
whoever cast it: a mob's poison on you shows its look. Otherwise another's buff or debuff on the same spawn shows
none, nor does one whose caster is not known. And the client knows the buffs of three spawns only, so only they
show state looks:

- the player's own (its buff window);
- its focused pet's (the pet window's buffs);
- its target's, while targeted (OP_TargetBuffs): a look on the target ends when the target changes, and starts
  again when it is targeted again.

Every other spawn in view shows none. The Options window's spell particle density for the player's own spells on that
spawn applies: at Off, no state look. `keepeq` does not touch it (the game plays nothing for a lasting buff but its own
nimbus effects). The state kit's sound is not played: a look stays silent while it lasts.

### Sounds

A look's kits play their sounds with their models, where the game's stage sound would play
(`app::SoundEvents`, as the client's DoSpellEffect plays it): at cast the `precast` kit's on the caster; at impact
the target's kit's (`targetimpact`, else `impact`) on the struck spawn, and the `cast` and `casterimpact` kits' on the
caster. Of a kit's list one file plays, each as likely as its weight (SoundEntries' `m_freq`). A file is read once
for the pack from the archive folder, else from `m2/` by its name, and decoded (WAV or MP3) when it first plays; it
is placed and reaches as far as a spawn's own sounds do.

The game's sound of the stage is left out, unless `keepeq = yes`. It still plays when the look has no sound for the
stage (or none of its files reads), and for a stage of one `_m2model`, which has no sound of its own; `_m2model =
none` leaves the stage silent. Each sound plays once (docs/unknowns.md). The precast kit's starts with the cast and
lasts no longer than it: it fades out over 0.2 s when the cast time is up (and 0.25 s more, for the landing), when
the spell lands, when the cast is interrupted (OP_InterruptCast) or when the caster starts another.

The missile kit's sound loops on the missile while the look flies, as the reference client's CMissile plays it
(looping, fading in over 0.5 s, moved with the missile each frame, faded out over 0.15 s as it ends): from where the
look is, out to a spawn's sound's reach, and faded out as the projectile lands, bursts or goes. The game plays no
flying sound of its own, so `flight_keepeq` does not touch it.

### `m2/spell_visuals.txt` and m2spells

A look below 1,000,000,000 is a SpellVisual.dbc row of the archive folder: one that `spell_visuals.txt` does not give
is read from the archive folder's tables, as the reference client reads them (Spell.dbc `m_spellVisualID[0]` ->
SpellVisual.dbc's kits -> SpellVisualKit.dbc's effect slots and sound -> SpellVisualEffectName.dbc's model and scale,
SoundEntries.dbc's files; SpellVisualKitModelAttach.dbc's extra models). So the file is needed only to find a look,
or to make one of the pack's own (from 1,000,000,000 up). A block for a number below takes the place of the archive
folder's row, but m2spells writes those again; to change a look for a spell, give the change in the spell's block
("Changing a look for one spell").

```
m2spells [--locale LOCALE] ARCHIVES OUT_FOLDER
m2spells [--locale LOCALE] ARCHIVES find TEXT
```

The first writes `OUT_FOLDER/spell_visuals.txt`: a block for each look a Spell.dbc row uses (7,689 of a reference
data folder), its comment the spells that use it, those most of its spells share first, so a text search for a
spell's name finds its look. Blocks from 1,000,000,000 up already in the file are kept; the rest is written anew. It
writes a starting `eqspell_overrides.txt` and an `assets.txt` naming ARCHIVES when the folder has none, and never
writes into ARCHIVES. `find` lists the spells whose name holds TEXT, with the Spell.dbc row and the look of each:

```
Frost Nova                               spelldbc 122    spell_visual 17
```

```ini
# [spell_visual 1000000001]   # the look's number
#
# <kit> is when it plays: precast, cast, impact, casterimpact, targetimpact, missile (in flight;
# missile_m2model, missile_scale, missile_pitch and missile_sound only) and state (while it lasts) as
# above; channel (while channelling) is read and written, never played: EQ has no channelled spells.
# <point> is where on the spawn: head, chest, base (the feet), lefthand, righthand, breath,
# leftweapon, rightweapon, special1-3, world (the spot itself: stays there, doesn't follow).
#
# precast_righthand_m2model = Spells\Fire_Precast_Hand.m2
#                             # an M2 at that point: a name in the archive folder, else a file in m2/;
#                             # none: no model there (in eqspell_overrides.txt, dropped from the look)
# precast_righthand_scale   = 1.0     # its size                                (default 1)
# precast_righthand_pitch   = 0       # degrees its front tips up, as a plane's (default 0):
#                             # 90 points its bottom forward, -90 its top (a model the
#                             # reference client tips with a hand or jaw bone)
# precast_attach0_m2model   = Spells\Fire_Ring.m2
#                             # an extra model, numbered 0 and up within the kit
# precast_attach0_scale     = 1.0     # its size                                (default 1)
# precast_attach0_point     = chest   # where on the spawn, a <point> above     (default base)
# precast_attach0_offset    = 0 0 0.2 # x y z from that point: forward, left, up (default 0 0 0)
# precast_attach0_turn      = 0       # degrees about the up axis, to the left  (default 0)
# precast_attach0_pitch     = 0       # degrees its front tips up, as above      (default 0)
# precast_sound             = Sound\Spells\PreCastFireLow.wav
#                             # one file, or a weighted list: a.wav 50, b.wav 50 (one picked by weight)
```

The file written by `m2spells` starts with this example, with every point explained. A model's scale is the
SpellVisualEffectName row's; an extra model's place is SpellVisualKitModelAttach's attachment, offset and yaw. An
attachment that is not one of a kit's slots (AttachSelectKit's: 20 head, 34 chest, 19 base, 21 and 22 the hands, 17
breath, 23 to 25 special 1 to 3) stands at the feet, and its pitch and roll are not used: the written line's comment
says so.

### Where the models stand

Each model stands at its point, turned with the spawn's heading (not with the point's bone), the stage's offset,
turn and pitch over its own, and follows the spawn. The points are EQ's spell points, as the game's own emitters use
them:

| Point | EQ's |
|---|---|
| head, chest, lefthand, righthand | SPELLPOINT_HEAD, CHEST, LHAND, RHAND |
| breath | SPELLPOINT_MOUTH |
| leftweapon, rightweapon | the hand's (EQ's models have no weapon points) |
| special1-3 | the chest's |
| base | the feet |
| world | the feet where it started; it stays there |

The reference client hangs a kit's models on the hand or jaw bone, which turn them as the arm or head moves (how far
in a cast is not known: docs/unknowns.md). Stood upright at a point, a model built for that may point the wrong way: Cone of Cold's hand models
spray down (their -z) and its breath model up (+z). `pitch` tips a model's front up by its degrees, as a plane's
nose, after its turn: `pitch = 90` points its bottom forward, `pitch = -90` its top. A stage's (`landing_pitch`)
tips all its models; one model's (`cast_attach0_pitch`, `precast_righthand_pitch`, in the spell's block or a look of
spell_visuals.txt) that one.

A point the spawn's model lacks is at its feet. When the spawn goes, its effects stay where it was. In the model
viewer, `--spell-effect N --spell-stage S` plays effect N's stage on the models (each both caster and target), and
`--spell-id N` plays it as EQ spell N, for `[spell N]` blocks.

A still shows a particle effect at one moment only. To watch one, the viewer records a clip:
`--frame-dt 0.0666667 --frames 90 --record DIR --record-width 640` saves six seconds at 15 frames a second as
`DIR/frame_00000.png` ..., at half size (each saved frame waits for the GPU and is compressed, so a full-size
recording at 30 frames a second is slow); then `ffmpeg -framerate 15 -i DIR/frame_%05d.png -c:v libx264 -pix_fmt
yuv420p clip.mp4`.

How a model is drawn ([formats/m2.md](formats/m2.md) "Particles" and "Batch colour and texture motion"), playing
the sequence its stage names:

- **Its mesh**, posed on its bones each frame while it emits, each batch with its animated colour, transparency and
  texture coordinates: the glow rings, ray rings and swishes such models are built from. A texture whose M2 flags say
  it wraps (0x1 across, 0x2 up and down) repeats, so a scrolled one runs on without a seam; the rest are clamped at
  their edges, as particles are.
- **Its particles**: a head quad faces the camera, turned by its spin, its cell from the texture's grid; a tail is a
  strip back along the particle's velocity, its texture running from the particle to the tail's end, or a quad facing
  the camera when it is too short to see. An emitter that names a model draws each particle as that model instead
  (Cone of Cold's shards, a whirlwind's funnel, the skulls of disease and shadow hits): turned as the emitter, tumbling,
  sized by the particle's size and tinted by its colour and alpha, its own sequence playing from the particle's birth.
  At most 1,024 an emitter; the particle model's own emitters do not run.
- **Its ribbons**: strips left behind a moving point, each edge across it from below the point to above it, fading
  out over the ribbon's edge lifetime, as a swung blade's trail or an arc's streak.
- Additive batches, emitters and ribbons (blends 3 and 4) are added, the others blended by alpha, except the modulating ones
  (5 and 6), which are not drawn yet. The Options window's spell particle density and opacity do not apply yet.

Other viewers can show these effects differently: one model viewer draws every particle as a head and none as a
tail, so an emitter the client draws as tails (flag 0x40000) shows there as dots and blobs (docs/unknowns.md).

## Looking inside

`mpqdump` (built with the extension) lists, finds and extracts files:

```
mpqdump PATH                      an archive: its version and table sizes; a folder: its archives in search order
mpqdump PATH list                 the names the archives' listfiles give
mpqdump PATH check                reads every listed file of every archive; counts what reads and what is refused, by why
mpqdump PATH find NAME            which archive NAME is read from
mpqdump PATH extract NAME [OUT]   writes the file to OUT, or to its own name here
mpqdump PATH texture NAME [OUT.png]  decodes a texture (BLP, DDS ...): its format, and its first level as a PNG
mpqdump PATH model NAME [OUT.glb]    reads an M2 and its skin: its animation (bones, sequences), its particle
                                     emitters and their textures, its bounds, the static mesh, what is left out, how
                                     its faces wind; with OUT.glb the mesh as a binary glTF
mpqdump --locale deDE PATH ...    a folder's other locale
```

It writes only the file it is asked to extract, where it is told to.

## Checked against

A reference data folder of 18 archives (17 GB; `patch.MPQ` is past 4 GiB, so the hi-block table is used). `mpqdump
check` reads all 234,904 listed files (and finds 4,911 delete markers), about 27 GB unpacked, in about 90 seconds on
one thread, and refuses none. One archive there stores its files in smaller sectors than its header says
(formats/mpq.md "Sector size").

Two folders of patch archives made with MPQ tools, of header versions 1 and 2, several past 2 GiB: one of 10 archives,
where `mpqdump check` reads all 51,463 files, and one of 59, where it reads all 348,446 (and 4,883 delete markers).
Neither has a file it refuses.

Every one of the first folder's 106,831 BLP files decodes. By kind: 49,154 DXT1, 7,813 DXT3, 13,278 DXT5, 10,994
palettized without alpha, 880 with 1-bit, 90 with 4-bit and 24,619 with 8-bit alpha, and 3 BGRA.

With `HAILSTONE_MPQ_DIR=<folder>` set, `hailstone_tests` runs three more tests, and without it all three pass and
check nothing:

- `-tc="MPQ archive set: a real folder*"` reads up to 400 each of the folder's `.m2`, `.skin`, `.wmo` and `.blp`
  files through the search order and checks each format's magic.
- `-tc="BLP: every BLP*"` decodes every BLP file the folder lists, and names one file of each kind it finds.
- `-tc="M2: a real archive*"` reads every M2 the folder lists with its skin, gives its static mesh, and counts what
  is refused (by why and version) and why batches are left out. `HAILSTONE_M2_SAMPLE=<n>` reads n of them.
- `-tc="M2: a real archive folder's animation*"` reads every M2's animation, and each sequence's `.anim` file, and
  poses each sequence at four times, counting the poses whose vertices leave the box the file gives the sequence.
- `-tc="M2: a real archive folder's particle*"` reads every M2's particle emitters and ribbons, and runs each emitter
  and ribbon for three seconds of the model's first sequence (a ribbon's point moving), checking every particle's
  look and every ribbon edge is a finite number. An emitter's particle model is read too and posed for each of its
  particles; one that does not read fails it. In a reference data folder 54 emitters of 13 models name one, all
  reading: 843 particles drawn as models after three seconds.

The M2s of the three folders, all read in 6, 11 and 30 seconds:

| Folder | Models | Static meshes | Every batch left out | Refused |
|---|---|---|---|---|
| A reference data folder | 22,112 (all version 264) | 13,911 | 8,201 | none |
| 10 patch archives | 3,945 (1 of version 272) | 3,427 | 503 | 1: its skin does not fit it |
| 59 patch archives | 29,948 (9 of version 272) | 14,027 | 14,955 | 12: 6 of version 256, 1 of 263, 2 chunked, 3 skins that do not fit |

Their animation, read and posed by the animation test (each sequence at four times):

| Folder | Sequences | In `.anim` files | Tracks out of order (trimmed) | `.anim` refused | Poses outside their box |
|---|---|---|---|---|---|
| A reference data folder | 88,409 | 6,329, all found | none | none | 8,296 of 353,636 (2.3%) |
| 10 patch archives | 48,144 | 3,233 (133 with no file) | 7,766 | 2: keys past the file's end | 7,718 of 192,036 (4.0%) |
| 59 patch archives | 209,875 | 15,929 (1,309 with no file) | 35,179 | 108: keys past the file's end | 55,332 of 833,832 (6.6%) |

The test fails past 5% out, which only the 59 patch archives pass. A rotation taken the other way round puts three
times as many out in the first folder. An `.anim` refused, or missing, leaves its sequence at rest.

Their particle emitters, read and each run for three seconds by the particle test:

| Folder | Emitters (plane, sphere, spline) | Ribbons | Refused | Particles live at the end |
|---|---|---|---|---|
| A reference data folder | 25,440 (18,528, 6,779, 133) | 1,502 (1,249 with 65,287 edges at the end, all finite) | none | 596,283, all finite |
| 10 patch archives | 3,312 (2,184, 1,118, 10) | 120 | 1 model: its particle model name's count out of range | 46,031, all finite |
| 59 patch archives | 23,239 (17,161, 6,068, 10) | 800 | the same model | 493,886, all finite |

The patch archives' converted models include one whose gravity track holds NaN; it is taken as no gravity.

In the zone viewer (`qeynos2`, with a data folder of its own and a test pack), M2 models drew in place of the zone's
trees and at the places `placements.txt` gives, textured from the archive folder, standing on the ground where
their places put them.

In the model viewer, with a test pack mapping effect 13's cast stage to `Spells\Holy_Precast_High_Base.m2` at scale
3, `--spell-effect 13` drew the M2's particles on a human (409 pixels of the frame changed against no effect, 45 for the
game's own effect 13); how they look was left to be judged by eye.

In the model viewer (`--model HUM/pri=1000000000/sec=1000000001`, with a test pack), a human held the folder's
one-handed sword in the right hand and its buckler on the shield point, both textured from the archive folder, beside
one holding the game's IT1 and IT200. Not checked: the items in other poses and races, on the ground, in the item
preview, or against a server.
