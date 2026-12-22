# M2 models

The `m2` extension ([extensions.md](extensions.md)) is for models in the M2 format, read from a folder of MPQ
archives ([formats/mpq.md](formats/mpq.md)). The folder may be another game's data folder the player owns, or
archives of freely licensed models made with any MPQ tool. Hailstone ships no models. It reads the folder and never
writes there. Like the glTF model overrides ([graphics.md](graphics.md) "Model overrides"), this changes the look
only: collision, picking and every game rule keep the zone's own meshes.

A walkthrough for pack authors, by setup and with examples of each tool, file and `/debug_m2_*` command, is
[m2-guide.md](m2-guide.md); this page is the reference behind it.

Here the **reference client** is the game client the M2, MPQ, BLP and DBC formats were made for, whose reconstruction
the rules are checked against (reference only, no code copied), and a **reference data folder** is its data folder.

It is built in unless CMake is given `-DHAILSTONE_M2=OFF`. It needs bzip2, which CMake fetches (version 1.0.8).

## Status

| Part | State |
|---|---|
| MPQ archives: reading, and a folder's search order | done |
| BLP textures ([formats/blp.md](formats/blp.md)), decoded wherever a texture is | done |
| Static M2 models ([formats/m2.md](formats/m2.md)), versions 264 and 272: in place of zone objects, and added | done |
| The chunked kind (MD21, versions 272 and 274) and the files it names by number ("Chunked models") | started: models, skins, textures, `.anim` files, shared skeletons; not bone files or a listfile |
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
| Creature models: a race drawn as an M2 creature, posed and animated by EQ's rules, and new races that borrow an EQ race's rules; `m2races` ("Creature models") | done |
| Character models (player races, dressed in EQ's armour) ([research/m2-characters.md](research/m2-characters.md): a proposal) | later |

## The archive folder

The texture pack names its archive folder, in `m2/assets.txt`, so choosing the pack (`display.texture_folder`, or
the viewer's `--textures`) is all a player sets. `key = value` lines, `#` starting a comment:

```ini
mpq = D:\Games\WoW335\Data     # one holding a Data folder of archives, or the archives themselves;
                                # absolute, or relative to the pack's folder
mpq_locale = enUS               # optional: the locale folder to search; not given: enUS when there is one,
                                # else the first
item_scale = 2                  # optional: every item model drawn as an M2 this many times its size, times its
                                # own block's scale (not the game's own models a block only puts glows on);
                                # not given: 2
spell_scale = 10                # optional: every spell look's models drawn this many times their size, times
                                # the stage's and each model's own scale; not given: 10
casc = D:\Games\World of Warcraft   # optional: a local CASC install searched after the archives ("A CASC
                                # install" below); absolute, or relative to the pack's folder
casc_product = wow              # optional: which of the install's products (wow, wow_classic ...); not given:
                                # the first its .build.info lists
```

The archive folder's weapons and shields are about half the size EQ's hands need (seen by eye on every item tried), so
an item drawn as an M2 is made twice its size (`kM2ItemToEqScale`) before its block's own `scale`, which fine-tunes
one; `item_scale` changes that for a pack whose M2s are of another size (1: as stored). The factor is not measured
against EQ's own items yet (docs/unknowns.md "M2 item sizes").

A spell look's models are the same: the archive folder's are about a tenth of the size EQ's spawns need (seen by eye
on the looks tried), so every model of a look, at every stage, is drawn ten times its size (`kM2SpellToEqScale`), and
its place from its point (a kit's extra model's offset) ten times as far, before the stage's `<stage>_scale` and the
model's own scale. `spell_scale` changes the 10 for the pack (1: as stored). A stage's own `<stage>_offset` is in
EQ's units already and is not scaled. Not measured either (docs/unknowns.md "M2 spell sizes").

A pack without the file, or without `mpq`, reads no archives: its models come from loose files in `m2/` and
`models/<zone>/` alone. The file is read each time the pack is set, with the pack's other files, except when a
character's settings go back to the pack before: the last two packs stay loaded, their `m2/` tables and their
archives or CASC install, so a window showing boxes whose characters use different packs (`display.texture_folder` in
a character's settings) reads neither again (opening a CASC install takes seconds). A third pack lets the oldest go.
Naming it opens nothing: the archives open the first time a model asks for them, so a client without models from them starts as
before. An absolute folder is one machine's, so a pack given to someone else needs its `mpq` changed, unless both
keep the archives at the same place relative to the pack.

`assets.mpq` and `assets.mpq_locale` in `hailstone.ini`, where the folder was named before, are no longer read; the
log says so once when they are still set.

### A CASC install

The newer clients keep their files in a CASC storage, not MPQ archives. `casc` names a local install of one (the
folder holding `.build.info`), read through CascLib (THIRD_PARTY.md), as one more source after the archive folder:

- The archives come first, in their usual order, so a pack's own or patched files still win, and a delete marker
  still hides a file. Only a name no archive has goes to the install.
- A name of a file by number (`fileid\4036647.m2`, or any name whose file name is a number, "Chunked models"
  below) is read from the install by that number (its FileDataID). The skins, textures, `.anim` and `.skel` files a
  chunked model names are found the same way, so a modified client's tables naming its creatures
  `retail\centaur\4036647.m2` draw them from the install. Another name is found by the hash of its name, which the
  install keeps for its older files only.
- The files are of `mpq_locale`'s language (enUS when not given). `mpq` may be left out: the install alone is then
  searched, and the creature, item and spell rows come from the install's own tables ("The install's own tables"
  below).
- Read-only and local only: nothing is written into the install, and nothing is downloaded. A file the install does
  not hold locally is missing; one encrypted with a key CascLib does not know is refused, and the log says so.
- An install that does not open is logged and left out; the archives read as before.

The tools take it too: `mpqdump`, `m2races`, `m2items` and `m2spells` take `--casc <install>` (and `--casc-product
<name>`), and `mpqdump --casc <install> - model fileid\4036647.m2` reads from the install alone. `m2races --listfile`
lists a folder's skin files the install holds as well as those of the archives.

#### The install's own tables

When the archive folder has no DBC table of a kind, the install's DB2 tables are read instead
([formats/dbc.md](formats/dbc.md) "DB2 tables (WDC5)"), their columns named by WoWDBDefs' definitions, shipped in
`m2/db2/dbdef/` beside the binary (CC BY-SA 4.0, read at run time; THIRD_PARTY.md). A newer build whose layouts the
shipped files lack is named in the log ("a newer build than the definitions"); the tools take `--dbdef <folder>` for a
newer WoWDBDefs `definitions` folder. An archive folder's DBC tables always win: the two are not mixed, as their row
numbers are not the same.

- **Creatures** (no `CreatureDisplayInfo.dbc` or `CreatureModelData.dbc`): a row's model and its skins by number
  (`TextureVariationFileDataID`: `fileid\4036659.blp`), so retail rows name the skins a player race's own rows leave
  out; its scale (the row's times the model's); its sounds (CreatureSoundData, SoundKitEntry's Ogg files by
  number); its geosets (CreatureDisplayInfoGeosetData, "Creature models" below). Its AnimationData gives ids and
  fallbacks but no names, and EQ's animations are found by name, so the pack's `eq_race_model_mappings.txt` gives
  them by id ("Animation mappings").
- **Items** (no `Item.dbc` or `ItemDisplayInfo.dbc`): an item's default appearance (ItemModifiedAppearance's
  modifier 0, else the first by order), its display's first model and texture by number (ModelFileData,
  TextureFileData), and its glows (ItemVisuals' models). A pack's `item_visuals.txt` row still comes first, but one
  whose model is in neither the archives, the install nor `m2/` (an `item_visuals.txt` made from 3.3.5 archives
  names its models by path, which a retail install mostly lacks) gives way to the install's own row, and the log
  says so. Its keys are all left behind with it; a block's own keys in `eq_item_model_overrides.txt` still apply.
- **Spells** (no `SpellVisual.dbc`): a spell's name and look (SpellName, SpellXSpellVisual's row of difficulty 0),
  a look's precast, cast, impact, state and channel kits (SpellVisualEvent's start events 1, 3, 6, 7 and 11, found
  by matching the 3.3.5 tables' slots, docs/unknowns.md), each kit's models (SpellVisualKitModelAttach,
  SpellVisualEffectName) and its missile's model (SpellVisualMissile). Not yet its other events, nor its sounds
  (SoundKit; the client plays Ogg files, but a look's sound kits are not read yet).

`m2races`, `m2items` and `m2spells` with `--casc <install> -` list the install's own rows: a retail install's 121,990
creature rows (9,508 models), 31,647 held items and 65,937 spell looks.

### A pack's cache

`m2cache` writes one MPQ holding only what a texture pack uses, so its author can play from it without the archive
folder or the CASC install (128 GB for retail). For the author's own use: the files are the game's, and a cache is
never shipped or committed.

```
m2cache [--dbdef FOLDER] PACK OUT.MPQ
```

It reads the pack's `m2/assets.txt` (its `mpq`, `mpq_locale`, `casc` and `casc_product`) and the tables as the client
does (DBC, else the install's DB2), then:

- **What the pack uses:** `eq_race_model_overrides.txt` (each `creaturedisplay` and `texture<n>` row, the row's model
  and skins, with `sounds = creature` its creature sounds, the block's `skin1` to `skin3` and sound files), `eq_item_model_overrides.txt` (each `itemdbc` row's look and
  `item_visuals.txt`'s for it, the block's own models, textures and glows), `eqspell_overrides.txt` (each look and
  Spell row a block or stage names, `spell_visuals.txt`'s look for it, the block's look keys, a stage's own model),
  and every `.m2ref` under `m2/` and `models/`.
- **Each model with what it reads:** the skin the client takes (the first that reads), its named textures, its
  `.anim` files, its shared skeletons and their parents, its particles' models.
- **Each file under the name the client asks for:** a path as a path (`Creature\Wolf\Wolf.m2`), a number as its
  `fileid\<number>.<extension>` name. A creature row's skins are kept in its model's folder by their names, and an
  item's model and texture in its kind's folder (`Item\ObjectComponents\Weapon\` or `Shield\`), with a model's
  skins and `.anim` files under names made from that, as the made tables name them.
- **The tables, made anew:** CreatureDisplayInfo, CreatureModelData, CreatureSoundData, Item, ItemDisplayInfo,
  ItemVisuals, ItemVisualEffects, Spell, SpellVisual, SpellVisualKit, SpellVisualEffectName,
  SpellVisualKitModelAttach and SoundEntries in the reference client's DBC layout, with only the rows used and only the fields Hailstone reads, so
  they give the same looks whether the rows were DBC or DB2 ones; AnimationData whole, as the archive folder has it.
  A CASC install's rows pick their geosets in a table of their own, which the reference client's CreatureDisplayInfo
  has no room for, so their pairs go into a `CreatureDisplayInfoGeosetData.dbc` of Hailstone's own beside it
  (docs/formats/dbc.md "Hailstone's own tables"), read back with the pair.
- **Files the pack has itself** (a block's model or texture in `m2/`) are not copied.

It prints what it kept and each file not found, with the block that wanted it. Then keep `OUT.MPQ` as the only
archive of a folder, point `m2/assets.txt`'s `mpq` at that folder and drop `casc`. Nothing is written into the
archive folder, the install or the pack; a run with `OUT.MPQ` inside either of the first two is refused.

### Chunked models

Newer models are of the chunked kind (versions 272 and 274, [formats/m2.md](formats/m2.md) "Chunked"). They name
their skins, textures and `.anim` files by number, not by the model's name. Hailstone gives such a file the name
`fileid\<number>.<extension>`:

- In the archive folder, that is the file its archives list as that number, with any extension, in any folder (an
  archive of files saved by number, `<folder>\775194.bin`). A model there can be named the same way:
  `m2model = fileid\916541.m2`, or `model = fileid\916541.m2` in an `.m2ref`. Any other name the archives lack
  whose file name is a number is found the same way, so an archive folder whose own tables name its creatures
  `retail\ethereal\5926159.m2` gives those creatures to `creaturedisplay` and `/debug_m2_creature_change`.
- In `m2/` or a zone's folder, it is a file named `<number>.<extension>` (`775194.blp`). A loose chunked model's skin
  is also found as `<name>00.skin`, as folders of such models name them.

A model on a shared skeleton (`.skel`, a player race's) takes its bones, sequences and attachments from it, and from
its parent skeleton (docs/formats/m2.md "Shared skeletons"), when it is a creature (`creaturedisplay`) or a spell
effect's model; `mpqdump model` names the skeletons read. Not yet: a texture a loose folder names by its path, not
its number, is not found (no listfile is read).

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

**Trying a look in game:** `/debug_m2_item_change <n> <itemdbc row | M2 name> [key=value ...]` draws every spawn
holding `IT<n>` as holding that look at once; `primary` or `secondary` in place of the number takes what your target
(yourself without one) holds in that hand. The rest are a `[model n]` block's keys (`scale=1.2 turn=90 offset=0 0 1
kind=shield`), read by the file's own parser, and the command prints the block to paste into
`eq_item_model_overrides.txt`. `/debug_m2_item_change <n> off` puts one back, `/debug_m2_item_change off` all. How it
works: the look gets a number of its own from 2,000,000,000 up (`assets::kFirstTriedItemModel`,
`ItemModelSource::try_look`), and the character renderer draws that number in place of `IT<n>` in a spawn's hands
(`ActorRenderer::set_item_swap`), so the spawn is dressed again and nothing cached for `IT<n>` is touched. Only the
hands: the item preview and items on the ground keep the number's own model. It lasts until the zone changes; nothing
is saved or sent to the server.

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
# scale       = 1.0           # size, over the M2 items' 2 (item_scale)        (default 1)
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
- **Its moving parts** (spinning rings, bobbing gems, a glow card that turns to the camera) are posed in the
  character renderer with the character holding it, lit and shadowed as the rest of it is: the item's own bones join
  the character's as extra bones hanging from the hand (`assets::ItemBones`, `CharacterMesh::PosedBones`), posed each
  frame on the scene clock with its first sequence looping and its global sequences on theirs, billboards facing the
  camera. An item every part of which moves draws whole, as any other (before, it was not drawn at all: 116 of the
  reference data folder's 1,486 weapons and shields). On the ground and in the item preview it is drawn at rest.
  Past 256 bones, or the palette's 65,536 entries, it is held still. A first sequence kept in an `.anim` file is not
  read: those parts stand at rest.
- **Its particles and ribbons** (such as the streaks off a sword's lightning) play on the hand as an effect, placed
  and turned exactly as the item.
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

## Creature models

The texture pack's `m2/eq_race_model_overrides.txt` draws an EQ race as a creature of the archive folder: a
`CreatureDisplayInfo` row's model, skins, geosets and scale. Each spawn of the race is drawn as it, everywhere a spawn's
model is (the world, corpses, illusions, the model viewer's spawns), posed and animated by EQ's own rules. Collision,
picking, sounds, the nameplate's rules and every game rule stay EQ's. The design, and what is still to come (player
races dressed in armour), is [research/m2-characters.md](research/m2-characters.md).

```ini
# m2/eq_race_model_overrides.txt
[race 42]                     # wolves
creaturedisplay = 165         # CreatureDisplayInfo row: model, skins, geosets, scale (race_visuals.txt lists them)
texture1 = 161                # EQ body texture 1's look (texture0 to texture254), in place of creaturedisplay's
scale = 1.0                   # over EQ's own size for the spawn (default 1)
held_scale = 1.0              # EQ's items in its hands this many times the size its scale gives them (default 1)
skin1 = Creature\Wolf\WolfSkinGrey.blp  # a file for its skin 1, 2 or 3 in place of the row's (skin1 to skin3)
STDA = ReadyUnarmed           # which animation plays for an EQ animation: its tag or classic code (C05, P01 ...),
C05 = Attack1H 1              #   an AnimationData name (or id: STND = 0), and which of its variations (default 0)
grip = 0 90 0                 # how EQ's items sit in its hands: turn, tilt, roll (degrees) [x y z] (below)
grip_shield = 0 0 0 0 0.2 0   #   grip_right, grip_left, grip_shield: one point; grip: all three

[race 12000]                  # a new race (below)
like = 42
name = Dire Panther
name_plural = Dire Panthers
creaturedisplay = 1234
```

- **The look.** `CCharacterComponent::ReplaceMonsterSkin` @0x004F20C0: each of the row's three skins is a file of the
  model's own folder, in replaceable texture 11, 12 or 13. `ApplyMonsterGeosets` @0x004E7790: four bits a geoset
  group, 100s to 800s; a group's bits not 0 show that variant of it alone. The rest of the model draws as a held
  item's does (its batches' colour, transparency and texture motion, their layers).
- **A CASC install's geosets.** A newer client keeps a row's geosets in a table of their own,
  `CreatureDisplayInfoGeosetData` (rows of a display, a geoset index and a value; `CreatureDisplayInfo` has no geoset
  column there). Each pair shows variant (index + 1) x 100 + value (index 0 value 3: 103), groups past 800s too, and
  a group the row names no pair for is hidden (`assets::geoset_ids_of`, docs/unknowns.md): a retail humanoid's rows
  pick its legs (1xx) always and its shoulder pads (3xx) only sometimes. The ungrouped parts (0 to 99) always show. A
  row of no pairs at all keeps the rule above (every variant). Before this table was read every variant of every
  group showed at once: four sets of shoulder pads overlapping. A pack's cache (m2cache) keeps the pairs in a table
  beside its 3.3.5 ones ("A pack's cache"), so a cached row picks the same.
- **Skins of the block's own.** `skin1` to `skin3` name the files for replaceable textures 11 to 13, in place of the
  row's, as written (a path, or `fileid\<n>.blp`). A row whose skins its own client composes at run time, such as a
  newer player race's (a modified client's centaur and ethereal rows), names none: every part needing one is left
  out, and a model all of whose parts need one is not drawn ("nothing of it is drawn"). Hailstone's own, not the
  reference client's.
- **Parts seen only in another animation.** The reference client animates a batch's colour, alpha (its colour alpha
  times its transparency weight) and texture motion on the sequence the model plays (`CM2Model::AnimateMT`
  @0x0082F0F0) and skips, each frame, a batch whose alpha is under 0.0001 (`CM2Scene::Animate` @0x00821A20). A
  converted model does the same per spawn:
  - Each clip names the parts whose colour, alpha or texture motion it changes from the stand
    (`AnimationClip::part_looks`; a track on a global sequence changes nothing, as it runs on the scene's clock in
    any clip). A spawn playing such a clip gets surface records of its own for the frame, those parts sampled on the
    clip's M2 sequence at its time (`MaterialAnimation::sample_in`; held at the end of a one-shot, so a corpse keeps
    its death's last frame), their global sequences on the scene's clock. Every other spawn of the model shares one
    set, playing the stand's keys.
  - A part under 0.0001 is not drawn in any pass, shadows included. The DreadLord's bats and the fire elemental's
    falling bracers show at their deaths; its arm bracers vanish as they fall.
  - A part seen in none of the clips the conversion keeps is left out of the mesh.
  - An opaque part whose alpha is under 1 (0.99999) is drawn in the blended pass, blended by its alpha, ahead of the
    blended parts, as the reference client sorts it with its transparent batches (`CM2Scene::Animate`) and blends an
    opaque material there (`s_blendModes`): a fire elemental's body fades out as it dies. An alpha-keyed part's cut is
    times its alpha (`CM2SceneRender::SetupMaterial` @0x0081FE90), so it keeps its shape while it fades. Shadows take
    such a part whole until it is under 0.0001.
  - What is not done is in docs/unknowns.md ("An M2 creature's parts seen in one animation"): the upper body's own
    clip is not followed.
  - Spell effects (EQ's, M2 spell looks, particles at the spell points) are not affected.
- **The model** is converted, when first drawn, into the character model EQG models are (`assets/m2/m2_creatures.h`):
  its vertices in bind space with their four weights, each bone posed about its pivot, its clips sampled every 33 ms.
  Everything EQ does with a spawn's model then works unchanged.
- **Size.** M2 units are about a third of EQ's: a model is drawn 3 times its size, times its row's scale and its
  model's (`CreatureModelData`), times the block's `scale`, and then sized by EQ's own height rules for the spawn as
  any model is (docs/unknowns.md). Its feet stand where the EQ model's would: its root is lowered by moddat.ini's
  `ROffset` of the race's EQ model, as an EQG model's.
- **Animations.** EQ's rules choose what plays (`game/spawn_animation.h`): a tag such as `STND` or `NRUN` on a
  new-style race, a classic code such as `P01` or `L02` on another. Each tag plays an `AnimationData` animation of the
  model (the table below; a block's `<tag or code> = <name> [variation]` changes one for that race), and the classic
  codes are aliases of the tags as an EQG model's are. A model without the animation plays what its `AnimationData`
  fallbacks reach first (`CM2Model::SequenceFallbackById` @0x00826350: Run falls to Walk, Attack1H to AttackUnarmed,
  then Stand), backwards where a fallback row says so. A tag none of whose fallbacks the model has is left to EQ's own
  fallbacks (the stand at last). A one-shot plays on the whole body: an attack while running stops the legs
  (docs/unknowns.md).
- **Points.** EQ's held items go in the creature's hands (attachments 1 and 2; a shield at 0), its nameplate stands at
  attachment 18, and spell effects at its head (20), chest (34), feet (19), hands (21, 22) and mouth (17). A model
  without one of them uses EQ's rule for a model without the point, except the hands: a model without attachment 1 or
  2 holds EQ's items at its spell hand point (22 right, 21 left) instead, so a creature with only those still holds
  its weapons (docs/unknowns.md), and a shield without point 0 goes to the left hand. `m2races` marks such a hand
  "(its spell point)".
- **Held items' size.** EQ's items in a creature's hands are drawn at the creature's own scale (its row's scale times
  its race block's `scale`, `CharacterModel::held_scale`), as its hands are: a row that shrinks a large model (an
  Ancient of Lore at 0.2) shrinks what it holds with it, and a block that doubles a creature doubles its weapons.
  Their emitters and glows follow. The conversion from M2 units to EQ's (`kM2ToEqScale`) is not part of it. A model
  whose hands are out of proportion to EQ's items (a large creature at its row's scale holding a dagger-sized sword)
  takes the block's `held_scale` on top (2: twice that size); try one with `/debug_m2_creature_change <row> [scale]
  held=<factor>`, and `/debug_m2_creature_change` alone prints it as a line of the block.
- **Grips.** An M2 attachment has a place and its bone's own axes; EQ's items are made for EQ's grip bones, so an EQ
  sword in an M2 hand may point anywhere. The race's block turns each hand point (`assets::CreatureGrip`):
  `grip_right`, `grip_left` and `grip_shield` (`grip` all three, a point's own key winning) take a turn, a tilt and a
  roll in degrees, about the point's up (z), left (y) and forward (x) axes in that order (an item override's turn,
  tilt and roll), and perhaps an offset `x y z` (forward, left, up in the point's frame, before the turns; EQ units
  at the creature's size before EQ's own size for the spawn). None given: the attachment's own axes. There is no
  rule to find the right turn (no reference client holds EQ's items): target a creature holding a weapon and try
  turns of 90 with `/debug_m2_creature_grip right 0 90 0` (or `left`, `shield`, `all`; an offset after the roll;
  `none` for no grips), which draws it in that grip at once (`assets::with_grips`); `/debug_m2_creature_grip` alone
  prints its grips as the lines to paste into the race's block. The file itself is read when the pack is set (at
  start, or when the pack is changed in the options). A creature with grips has a code of its own (`creature_code`'s
  "G"), so its dressed meshes are not shared with the same look gripped otherwise.
- **Particles and ribbons.** The creature's own emitters and ribbons (an elemental's flames, a wraith's smoke) run as a
  glow of its model (`app::ActorGlows`, `game::make_m2_spawn_effect`): each on its bone as the spawn is drawn, its
  tracks (rate, visibility, colour) on the M2 sequence the spawn's clip was made of, at the clip's time, so an emitter
  that only burns in a cast or at a death does so then. Particles live in the world: a moving creature leaves its
  flames and smoke behind it, as in the reference client. Sizes follow the conversion's scale and the spawn's.
- **Walk and run speed.** A sequence the reference client counts as moving (walks, runs, swims, flying and the like:
  `IsLocomotionAnimId` @0x00714E80) carries the model its `move_speed` a second at its own pace. Its clip keeps that
  speed at the conversion's scale (`AnimationClip::move_speed`), and while it loops, the spawn's speed over it, at the
  spawn's size, is its rate (`game::own_stride_rate`), as the reference client sets it (`CGUnit_C::PlayBaseAnimation`):
  the feet keep to the ground at any speed. EQ's own rate (`PlayerAnimation_SelectMovementAnim`'s stride, 0x4afc90's
  per race) is made for the step of EQ's models, so it plays only the clips without a move speed: a stand, a jump,
  a walk that fell back to another animation. A run started from a walk (and back) starts at the same place in its
  step ("Blends between clips").
- **Global sequences and billboards.** A bone whose translation, rotation or scale runs on a global sequence, and a
  billboard bone (flags 0x78), are the model's live bones (`CharacterModel::live_bones`). After the clip is sampled
  and blended, each global channel takes its loop's value on the scene's clock (the clock the parts' own global
  sequences keep), sampled every 33 ms over the loop; then the bones are composed parents first, each billboard
  turned to face the camera as `m2_pose` turns it (`CM2Model::AnimateMT`'s bone pass), its children with it
  (`assets::m2_creature_compose`). Wings that beat, tails and flames that sway on their own, and the flat sprites of
  wraiths and elementals stay right whatever the clip. The model and item viewers draw them unturned, on clock 0.
- **Blends between clips.** From one of a creature's clips to another, the cross-fade is the reference client's
  (`CM2Model::SetPrimaryBoneSequence` @0x00826C40, `render::GroupTrack::start`), not EQ's 100 or 175 ms:
  - it lasts the new sequence's own blend time (`AnimationClip::blend_ms`; 0, none), the clip faded out weighing
    `t * t * (3 - 2t)` of the way left (`assets::m2_blend_weight`), not a straight fade;
  - while the clip fading out still weighs more than half, a new clip does not start the fade again: it takes the
    place of the one fading in, and the fade goes on, so a quick change of clips does not jerk;
  - a walk or run into another starts at the same place in its step (its time times the new length over the old,
    as `CGUnit_C::PlayBaseAnimation` starts it);
  - the parts' colour, alpha and texture motion (`MaterialAnimation::sample_in`), and the creature's own emitters'
    and ribbons' tracks (`EffectRun::set_spawn_pose`), are mixed track by track with the clip faded out by its
    weight, as `M2AnimateTrack` @0x0082B340 mixes a track with the bone's secondary sequence. A visibility track
    (an emitter's, a ribbon's) and a ribbon's texture slot are not mixed: they take the new clip's at once. A track
    on a global sequence is not mixed either.

  The bones' poses are mixed as EQ mixes them (the clips' poses, not each track), with M2's weight. A clip of EQ's
  own (a borrowed one, the rest pose) fades in and out with EQ's times.

| EQ tags | Animation |
|---|---|
| STND, STDA, WALK, BWLK, NRUN | Stand, ReadyUnarmed, Walk, Walkbackwards, Run |
| TURN, LTRN, CRCH, CWLK | ShuffleRight, ShuffleLeft, StealthStand, StealthWalk |
| NSIT, SIDL, STNG, STDG, KNEL | SitGround, SitGround, SitGroundDown, SitGroundUp, KneelLoop |
| JMPA, JMPU, FALL, TWTR, SWIM, STUN | JumpStart, Jump, Fall, SwimIdle, Swim, Stun |
| SLPR, BLPR, CATK; STPR, BSTB | Attack1H; Attack1HPierce |
| SLSC, BLSC, STSC, SATK; SL2H; BL2H, ST2H | AttackOff; Attack2H; Attack2HL |
| TOSS, BASH, PATK, WATK, MHA1, MHA2, BATK | AttackThrown, ShieldBash, AttackUnarmed (MHA2 AttackUnarmedOff), AttackBow |
| KICK, RKCK, MKCK | Kick |
| FLCH, SPAS, MSHT, CRMP | CombatWound, CombatWound, CombatCritical, Death |
| DODG, PRRY, RPST | Dodge, Parry1H, ShieldBlock |
| GCST, GAPO; DCST; MCST | SpellCastOmni; SpellCastDirected; SpellCastArea |
| Socials | EmoteBow, EmoteSalute, EmoteWave, EmoteYes, EmoteApplaud, EmotePoint, EmoteLaugh, EmoteCheer, EmoteNo, EmoteKneel, EmoteShy, EmoteCry, EmoteDance, EmoteBeg; the rest EmoteTalk |

- **Trying a grip in game:** `/debug_m2_creature_grip` ("Grips" above).
- **Trying a look in game:** target a spawn and `/debug_m2_creature_change <creaturedisplay> [scale] [skin1=<file>]
  [skin2=<file>] [skin3=<file>]` (scale 1 when not given) draws it as that row at once, with its race block's
  animation choices and those skin files in place of the row's (`/debug_m2_creature_change 60074
  skin1=fileid\4036659.blp skin2=fileid\4036660.blp`); `off` puts its own model back. It lasts until the zone
  changes and is never saved. `/debug_m2_creature_change` alone prints the `[race n]` block's lines that draw it as it
  is drawn now: its `creaturedisplay` (and the `texture<n>` key for its EQ body texture alone, as a comment), its
  `scale`, skins and any grips tried (`CharacterModel::look`, `look_scale`, `look_skins`, `grips`), to paste into the
  file; the block's other keys (animations, `like`, `name`) are as they were.

### Animation mappings

EQ's animations find a creature's by AnimationData name: STND plays "Stand", CRMP "Death" (the table above). A model
holds only the numbers (an M2 sequence is an id and a variation), and the archive folder's `AnimationData.dbc` names
them. A CASC install's AnimationData has ids and fallbacks but no names, so with creatures from an install alone
every name fails and a model stands at rest. The ids are the same in both clients (all 583 of a stock 3.3.5 table's
are in a retail one with the same behaviour ids), so a pack gives them by id in `m2/eq_race_model_mappings.txt`:

```ini
[m2 animation mapping]
# Stand
STND = 0
# Death
CRMP = 1
# CombatCritical
MSHT = 10
```

- `m2races` writes it into the pack's `m2/` when there is none (`--mappings`: anew), from the archive folder's
  AnimationData: every tag of the table above, its name as the comment above it, its id; a name the table lacks
  is written commented out. Run it once with a 3.3.5 folder; after that the pack's creatures animate from an install
  alone. It is the pack's file, made from the player's own: no name list is shipped.
- A line is `<tag or classic code> = <id or name> [variation]`, or a comma-separated list of them tried left to
  right: `STND = 0, 12345` plays 12345 for a model that has no sequence 0 (the ids need no AnimationData row: a
  model's own sequences are matched). When the model has none of them, the first goes through AnimationData's
  fallbacks, as one alone does. A pack author may point a tag at any id. A race block's animation keys take lists too.
- What a tag plays: its race block's own key first, then this file, then the table's name for it. A tag in none
  plays EQ's own fallback, as before.
- With no `AnimationData.dbc`, the install's AnimationData gives each id its fallback (a missing animation falls back
  as the table says); its flags are not read (docs/unknowns.md).

### Creature sounds

A race drawn as a creature sounds as its EQ race (or its `like` race) does: EQ's 44 sound kinds of `racedata.txt`, by
EQ's rules for when each plays. A block can give it the creature's own sounds instead (Hailstone's, not the reference
client's: it is opt-in, and a race without the keys sounds as RoF2 has it):

```ini
[race 402]
creaturedisplay = 60074
sounds = creature                      # the row's creature sounds; its other kinds silent (eq: all EQ's own)
sound_death = Sound\Creature\Centaur\CentaurDeath.wav
sound_hit1 = a.wav 50, b.wav 50        # a kind's files, picked by weight, over the creature's or EQ's
sound_idle1 = none                     # a kind that is silent
sound_walk = eq                        # a kind that plays EQ's own (here: the race's footsteps)
```

- **The creature's sounds** are its row's CreatureSoundData (the row's own SoundID, else its model's, which most rows
  take: 24,183 of a stock folder's 24,262), each a SoundEntries
  row of files, or with a CASC install's tables a SoundKit's files by number (Ogg Vorbis files, decoded with
  libvorbis). They take EQ's kinds as Hailstone matches them (`eq_kind_sounds`; docs/unknowns.md): `loop` the loop;
  `idle1` the stand sound (else a fidget), `idle2` the fidgets (else the stand); `jump` the jump start; `hit1` to
  `hit4` the injury; `gasp1` and `gasp2` the critical injury (else the injury); `death` the death; `attack1` and
  `attack2` the exertion, `attack3` the critical exertion (else the exertion).
- **Every other kind is silent** with `sounds = creature`: steps, swimming, weapon swings, kicks and the rest, and any
  of the kinds above the creature has no sound of. A creature was not made to sound as an EQ race does, and an EQ
  race's sound on it would be odd. `sound_<kind> = eq` gives a kind back its EQ race's sound (`sound_walk = eq`: the
  race's footsteps; the creature's own are by ground, not files of their own).
- **`sound_<kind>`** names one kind's files: `sound_<kind> = <file> [weight], ...`, `none` for silence, or `eq` for
  its EQ race's own. A name is
  the archive folder's (or the install's), else a file of that name in `m2/`. The kinds, in EQ's order: loop, idle1,
  idle2, jump, hit1 to hit4, gasp1, gasp2, death, drown, walk, run, crouch, attack1 to attack3, swim, treadwater,
  climb, sit, kick, bash, firebow, monkattack1, monkattack2, monkspecial, primaryblunt, primaryslash, primarystab,
  punch, roundhouse, secondaryblunt, secondaryslash, secondarystab, swimattack, twohandedblunt, twohandedslash,
  twohandedstab, secondarypunch, jumpacross, walkbackwards, crouchwalk.
- EQ's rules still say when a kind plays (a hit, a death, an animation's sound); only the file changes. A sound plays
  at the spawn's place as its EQ sound would, at the same volume options.
- Not yet: a loop sound of the creature's is not looped (the race has no loop sound then), and the M2 file's own
  timed events (footsteps on the frames they land) are not read.
- `m2races` lists each row's creature sounds under its model (`sounds <n> (creaturedisplay ...): death ...; hit1/
  hit2/hit3/hit4 ...`), the EQ kinds `sounds = creature` would give it.
- **Trying them in game:** with a spawn drawn as a creature (its race's block, or `/debug_m2_creature_change <row>`),
  `/debug_m2_creature_change sounds` lists its row's creature sounds by kind, and `/debug_m2_creature_change sound
  <kind> [eq]` plays one kind on it now, as the game would: its race block's own if the block gives that kind, else
  its row's creature sound (as `sounds = creature` would: silent for a kind the row has none of, which it says), else
  EQ's; `eq` plays EQ's own, to compare. It says which it played.

### New races

A server may give an NPC a race RoF2's race table has no row for, and a pack may draw it. EQEmu sends an NPC's `model`
column, when set, in place of its race (`Mob::FillSpawnStruct`), and `#feature race` takes any 16-bit number, so a
server owner keeps the race its own rules want and sends the new number. The docs suggest 10,000 and up, clear of
races EQEmu may add.

- **`like`** names the EQ race whose rules the new race takes: its race table row, heights, sounds, classic or
  new-style animation choice, player-model armour rule, mount and vehicle rules (`game::rules_race`). Without a look
  of its own, the new race is drawn as that race's EQ model. The spawn keeps its own number everywhere else.
- **`name`, `name_plural`**: its name where the game's strings have none.
- `like` is not taken for a race RoF2 has: a block for one changes its look alone.
- A race with no row and no block stays as RoF2 draws it, a human, as a stock client, or Hailstone without the pack,
  draws it.

### `m2races`

```
m2races [--listfile LISTFILE] [--images] ARCHIVES OUT_FOLDER
                                  writes OUT_FOLDER/race_visuals.txt (below); a starting eq_race_model_overrides.txt
                                  when there is none; --images: race-images/ too ("Race images" below)
m2races ARCHIVES find TEXT        the rows of the creature models whose name holds TEXT
```

`race_visuals.txt` is a list to choose from, not read by the client, and written anew each time. Nothing is written
into ARCHIVES. Each creature model is listed by name, with notes:

```
# Creature\Gnoll\gnoll.m2
#   Run, Walk, Stand, Ready1H, ReadyUnarmed, Attack1H, Death, ...
#   height 2.04, length 1.59: about 6.1 tall in EQ at scale 1 (an EQ human is 6), before EQ's own size for the spawn
#   lacks kick (Kick) plays AttackUnarmed; cast (SpellCastOmni) plays SpellCast; sit (SitGround) plays Stand; ...
#   holds EQ items at: right hand, left hand, shield; nameplate at its point; spell effects at: head, chest, ...
creaturedisplay 174  scale 1.10  skins RiverPawGnollWhelpSkin
creaturedisplay 161, 4613, 25265  scale 1.00  skins WolfSkinCoyote, WolfSkinCoyoteAlpha
```

- The animations it has, by `AnimationData` name, each once.
- Its height and length at rest, and about how tall that is in EQ at scale 1 (3 times: "Size" above).
- Which of EQ's main animations (stand, walk, run, attack, kick, hit, death, cast, sit, swim, jump) it lacks, and what
  plays instead: its `AnimationData` fallback, or EQ's own.
- Where EQ's held items, the nameplate and spell effects go on it ("Points" above).
- The skins (replaceable textures 11 to 13) it draws that some of its rows leave unnamed, with the `.blp` files of its
  folder, one a line, to give with `skin1` to `skin3` in a block or `/debug_m2_creature_change`. Which file fills
  which slot is not given; a small "reflect" file is a reflection map, not a skin. The parts each slot draws (the part
  numbers `mpqdump ... model` prints, runs as ranges) help tell them apart: the centaur's `skin1` draws its body
  (`13 parts (0-7, 26, 27, 32, 34, 36)`), its `skin2` the armour over it, and each file is painted for its own parts,
  so one in the wrong slot shows smeared. A model named by number
  (`retail\centaur\4036647.m2`) has its folder's files by number too, and no archive names them. `--listfile` takes
  a listfile of numbers and names kept apart from the archives, read where it lies
  (`4036659;creature/centaur2_male/centaur2_male_body_1.blp`). It gives the model's folder and its files, each
  listed as `fileid\<number>.blp` with its listfile name. Only files the archives hold are listed.

  ```
  #   skin1, skin2 (replaceable textures) not named by every row (skin1 draws 13 parts (0-7, 26, 27, 32, 34, 36);
  #   skin2 draws 34 parts (...)); its folder's files, for skin<n> = <file> ...
  #     fileid\4036659.blp  centaur2_male_body_1
  #     fileid\4036660.blp  centaur2_male_armor_black
  ```
- Its own particle emitters and ribbons, when it has any ("Particles and ribbons" above).
- Its parts hidden all through the stand ("Parts seen only in another animation" above), by the animations they are
  seen in: `hidden at the stand: 22 parts seen in Death` (the DreadLord's bats), shown while a spawn plays one of
  those. A part seen in no animation is listed too; every part of the model counts, whatever a row's geosets show. A
  variation is numbered after its name (`Stand 2`, a fidget): the stand is variation 0. Lists are cut after six names.

Then its rows: those that look the same (scale, geosets and skins) are on one line, as they differ only in what the
client does not draw here (sounds, blood, a portrait); any one of them gives that look. The player races' NPCs are
left out (`assets::character_npc`): rows (guards, merchants) whose face, hair and gear `CreatureDisplayInfoExtra`
gives, for the character models still to come. A row is one when it names such a row (`ExtendedDisplayInfoID`), or
when its model is in `Character\`; and for a model named by number, every other row of a model such a row draws goes
with them (`assets::without_character_npcs`). A named model keeps its other rows, its folder telling what it is
(Mists of Pandaria's `Creature\LilliansSoul` has one row dressed and one not). A CASC install names its models by number (`fileid\1000764.m2`), so there the
column is what tells them apart, and it has rows of a player race's model that name no such row (302, 3319, 23886
on `fileid\1000764.m2`); drawn without that table, such a model shows no more than its eyes' glow.

### Race images

`m2races --images ARCHIVES <pack>/m2` also writes a picture list beside `race_visuals.txt`, and the client draws the
pictures from it in one run, so a creature can be chosen by sight:

```
textures/<pack>/m2/race-images/
  index.html      every picture by model, its rows, scales and skins under it, with a search: open it in a browser
  jobs.txt        the pictures to draw (written by m2races; the client reads it)
  images/
    41304.jpg     one look, named for its first creaturedisplay row
```

- **One picture a look.** A look is a model with its skins (all three, worn together) and geosets. Rows that differ
  only in scale, or in what is not drawn (sounds, blood, a portrait), share one picture, named for the first of them
  in the table's order (`assets::race_images`). `41304, 70208, 90600` with the same skins is `41304.jpg`; `41305` at
  scale 4 with those skins is the same picture. A cat drawn as `White` at scale 0.35 and 0.5 is one picture.
- **Drawing them.** m2races prints the command:
  `hailstone --textures <pack> --model-batch <pack>/m2/race-images/jobs.txt` (`--textures` may be left out: the pack
  is the folder the list is in). The client starts its renderer once, then draws each look alone in a small window,
  in its stand at its first frame, from in front, round to its left and a little above (`app::batch_view_direction`).
  The camera stands back until the sphere round the model's rest bounds fits (`app::fit_distance`), so a creature of
  any size fills the picture. Each is saved as a JPEG (`core/jpeg_write.h`, quality 90) of `--batch-size` pixels
  each way (512), on a grey backdrop. Pictures already there are kept, so a second run draws only what is new;
  `--batch-redo` draws them all again, and deleting one draws it again. A look that cannot be drawn is logged and
  passed over. The run's log is `logs/<start>-<pid>-viewer.log`.
- **Several at once.** A run draws one model at a time, on one CPU core. `--batch-part K/N` makes it draw the K-th of N
  shares of the list (every N-th look, from the K-th, by its place in the whole list: `app::batch_part_takes`), so N
  runs started together with `1/N` to `N/N` draw it all between them, none twice, each in its own window. Each copy logs
  to a `logs/<start>-<pid>-viewer.log` of its own. Each copy holds its own models and archives in
  memory. `tools/m2_create_race_images.py <pack>/m2 --instances N` starts them (below).
- **What is in each file.** Its comment (a JPEG COM segment, shown by exiftool, IrfanView, GIMP and most viewers'
  information panels, not by Windows Explorer) gives its rows, model, scales, skins and geosets:

  ```
  creaturedisplay: 41304, 70208, 90600, 41305
  model: Creature\AncientOfLore\AncientOfLore.m2
  scale: 1.00, 4.00
  skins: 588767, 588769, 588768
  ```
- **Names for files named by number.** A CASC install names its models and skins by number (`fileid\1339502.m2`).
  With `--listfile` (a listfile of numbers and names, such as wow-listfile's `community-listfile.csv`), m2races
  writes each one's listed name after it, in `race_visuals.txt` (the model's heading and each look's skins), the
  pictures' comments and `index.html`, whose search finds them: `fileid\1339502.m2
  (creature/vrykulfemale2/vrykulfemale2.m2)`, `1352638 (vrykulfemale2_1_kvaldiergreen)`. The pack's
  `tools/m2_create_race_images.py` passes the `community-listfile.csv` in the folder it is given (else any
  `*listfile*.csv` there or in the pack's folder).
- **All in one: `tools/m2_create_race_images.py`.** Given the pack's `m2` folder (or the pack's own), it reads its
  `assets.txt` for the archive folder or CASC install, runs m2races with the listfile it finds, then the client's
  batch, and reports the looks it could not draw:

  ```
  python tools/m2_create_race_images.py <pack>/m2                draws the pictures not drawn yet
  python tools/m2_create_race_images.py <pack>/m2 --redo         deletes them and draws them all again
  python tools/m2_create_race_images.py <pack>/m2 --instances 4  four copies of the client at once
  python tools/m2_create_race_images.py <pack>/m2 --stop         ends a run on that pack, from another prompt
  ```

  The build copies it, and the item one, into the client's `tools/` beside m2races and m2items, so it runs from
  there too. The client is found above the pack (`<hailstone>/textures/<pack>/m2`), above the script, or in the
  checkout's build folders, m2races in the client's `tools/`; `--hailstone` and `--m2races` name them, `--game-dir` the EQ folder (else `hailstone.ini`'s).
  Ctrl+C with the console's focus stops the run and its copies as `--stop` does; the pictures saved are kept.
- **Not drawn in them:** the creature's own particles and ribbons, and EQ's held items.

### Item images

`m2items --images ARCHIVES <pack>/m2` does the same for held items, beside `item_visuals.txt`:

```
textures/<pack>/m2/item-images/
  index.html      every picture by kind of item (one-handed swords, shields ...), its rows, model and texture
  jobs.txt        the pictures to draw (item:<itemdbc> a line; the client reads it)
  images/
    19019.jpg     one look, named for its first Item.dbc row
```

- **One picture a model and texture.** Items that share both (any case) share a picture, named for the first of them
  by id (`assets::item_images`), whatever their glows. The pictures are in sections by the first row's class and
  subclass (`assets::item_kind_name`), then by model. Under the search, a box for each kind of item (with its count,
  and All and None) shows or hides its section; the browser remembers which are cleared.
- **Drawn as the pack draws it.** The batch tries each row as `/debug_m2_item_change` does (`itemdbc = <n>`), so it is
  read the way a pack's `[model n]` block with that itemdbc is: the pack's `item_visuals.txt` row, else the archive
  folder's tables, at `item_scale`. It is drawn alone, as the item preview shows an item (`assets::item_stand_in`), the
  camera fitted round it as for a creature.
- **What is in each file:** its rows, model, texture, displays, kind and the glows its rows name:

  ```
  itemdbc: 12345, 12346
  model: Item\ObjectComponents\Weapon\Sword_1H_Example.m2
  texture: Item\ObjectComponents\Weapon\Sword_1H_Example.blp
  display: 54321
  kind: One-handed swords
  glows (not drawn): Spells\Example_Glow.m2
  ```
- **Names for files named by number:** with `--listfile`, as m2races' (the models, textures and glows).
- **All in one: `tools/m2_create_item_images.py`,** as the race one, running m2items: `python
  tools/m2_create_item_images.py <pack>/m2 --instances 4`, with the same options (`--m2items` for the tool).
- **Not drawn in them:** the item's glows and its own particles and ribbons.

### Spell images

`m2spells --images ARCHIVES <pack>/m2` writes `spell-images/` beside `spell_visuals.txt`, and the client draws each
look as a short video and a still:

```
textures/<pack>/m2/spell-images/
  index.html      every look by its first spell's initial, its spells and models under it, with a search
  jobs.txt        the looks to draw (spell:<spell_visual> a line; the client reads it)
  images/
    13.webm       the look cast, flying and landing: VP8 in WebM, 1536 x 512
    13.jpg        a still of it, a moment after it lands
```

- **One video a look's models.** Looks whose kits play the same models in the same places and sizes share one,
  whatever their sounds (`assets::spell_images`); a look that draws nothing (sounds alone, or only a channel kit,
  which EQ never plays) has none. A 3.3.5 folder's 10,875 looks are 5,027 videos.
- **What plays.** The batch tries each look as `/debug_m2_spell_change` does (`spell_visual = <n>`, as a spell of
  the pack's own range), so it plays as the pack would play it in game (`app::SpellStrip`). Two figures stand in a
  strip, the Luclin wood elf woman (race 4, gender 1) at spawn size 6, each turned a little toward the other:
  - 0 to 1 s: the caster casts (the precast kit), playing a casting clip (T02, else T03 or T04);
  - 1 to 1.6 s: the missile flies from her chest to the target's (when the look has one);
  - then it lands: the impact or targetimpact kit on the target, cast and casterimpact on the caster, and the
    lasting state kit on the target, for 1.2 s more.

  The camera stays put, fitted to all of it: the look is played through once unseen first to find how far it
  reaches. The still is taken 0.35 s after it lands.
- **The video.** `--batch-fps` frames a second (10; the script's `--fps`, 5 to 30), each frame drawn a few times at its
  moment so the temporal upscaler settles, then encoded by the client's own VP8 encoder (`core/vp8_encode.h`, from
  RFC 6386: a key frame, then each macroblock coded only where it changed) into WebM (`core/webm_write.h`). Chrome,
  Edge and Firefox play it from a local file; a look comes to some 30 to 200 KB. The look's comment is the video's
  COMMENT tag and the still's JPEG comment.
- **The page.** `index.html` shows the stills, three times as wide as tall; a look's video plays while the pointer is
  over it, loaded only then, and in the zoom (click it), the still in its place when there is no video.
- **Player spells, unless `--all-spells`.** Most looks belong to creatures' and items' spells, so m2spells pictures
  only the looks of spells a player learns (`SpellDbcTables::player_spells`): those SkillLineAbility puts in a skill
  line of one of the categories `--skill-categories` gives (SkillLine's: 7 class skills and pet abilities, the
  default; 9 secondary skills such as racials and riding; 11 professions; comma-separated), and the spells those
  trigger, one step on (Blizzard's ticks, Arcane Missiles' missiles). A look is kept when any spell using it is one of
  them. `--all-spells` pictures every look. `spell_visuals.txt` lists every look either way.
  - A 3.3.5 folder's category 7 is the class trees and pets, talents among them: 687 of 7,689 looks, 553 videos.
  - A CASC install's category 7 also holds its Internal (769), Mounts (777) and Companions (778) lines, left out,
    and most of its class abilities are talents (TraitDefinition), each talent's spell taken in with class skills:
    a retail install's 1,212 of 115,705 looks, 1,049 videos.
- **All in one: `tools/m2_create_spell_images.py`,** as the race and item ones, running m2spells: `python
  tools/m2_create_spell_images.py <pack>/m2 --instances 4 --fps 10` (`--skill-categories 7,9` adds racials and
  riding, `--all-spells` every look). `--redo` deletes the videos with the stills.
- **Not drawn in them:** the looks' sounds, EQ's own emitters (`keepeq`), and a channel kit.

## Spell effects

M2 models can play as an EQ spell's cast or impact stage, each at a point of the spawn (its head, chest, hands,
feet), and fly as its missile. Two files in the texture pack's `m2/` folder give spells their looks:

| File | Holds | Written by |
|---|---|---|
| `eqspell_overrides.txt` | `[spell <n>]` and `[effect <n>]`: which look, or which one model, each stage of an EQ spell gets | you; `m2spells` writes a starting one |
| `spell_visuals.txt` | `[spell_visual <n>]`: what a look is, the models each of its kits puts at the spawn's points, and its sounds | `m2spells`, plus your own from 1,000,000,000 up |

Both are read again each time the texture pack is set. `spells.txt`, the one-line-a-stage file of before, is no
longer read; the log says so when a pack still has one.

**Trying a look in game:** `/debug_m2_spell_change <spell> [key=value ...]` gives a spell a `[spell n]` block of
its own (`effect <n> ...` an `[effect n]` block), read by the file's own parser, in place of the file's block of that
kind and number (the whole block: the file's other stages are not kept) until the zone changes, and prints it to
paste (`game::m2_try_spell_block`). It plays wherever the spell does: your casts and anyone else's. The spell's id
alone says what each stage plays now and why (`m2_describe_spell`): the block that gives it, its look, the models
and sounds of the kits the look plays there, any that does not read, and why a look is not found. `off` after the
number puts the file's block back, `off` alone every one; the command alone lists the spells last cast near you
with their ids and effect numbers. `/debug_m2_spell_play <spell> [casting|landing]` then plays the cast stage on you
and the landing on your target (yourself without one) when the cast time is up, through the cues the server's
OP_BeginCast and OP_Action would queue (`GameConnection::play_spell_stage_locally`): their particles and sounds, and
nothing else (no packet, cast, buff or hit). The flight and lasting stages are not played by it yet.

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
# casting_scale        = 1.0     # size, times spell_scale and each model's own (default 1)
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
mpqdump PATH model NAME [OUT.glb]    reads an M2, its skin and its .anim files: its animation (bones, sequences),
                                     its particle emitters and their textures, its bounds, the static mesh, what is
                                     left out, how its faces wind, its parts and batches (below); with OUT.glb the
                                     mesh as a binary glTF
mpqdump --locale deDE PATH ...    a folder's other locale
```

It writes only the file it is asked to extract, where it is told to.

`model`'s parts and batches are for finding out why something of a model shows where it should not:

```
parts:
  part 7: geoset 0, 48 vertices, z 3.00 .. 3.78, bones 0 (a root)
batches (seen: alpha at least 0.0001, under which the reference client draws none):
  batch 0: part 7, texture 0 (type 11), material 15 (blend 0, flags 0x4), layer 0; seen only in Death
```

- A part (skin section): its geoset (0 always shown; 101 ... a creature's row picks one of a group), its vertices,
  its height at rest, and the bones that move it, most vertices first (a root: no parent).
- A batch: its part, its texture (an index into the model's; a type other than 0 is a replaceable texture, 11 to 13
  a creature's skins), its material's blend and flags, its layer (0 the base, more drawn over it), and the
  animations it is seen in (`m2_batch_seen`): every one, none, `seen only in ...` or `hidden in ...`, whichever list
  is shorter. Animations are named from the archives' `AnimationData` (by id without it), a variation after the name.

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

The M2s of the four folders, counted again with the chunked kind (the last folder's are all chunked, its files named
by number):

| Folder | Models | Static meshes | Every batch left out | Refused |
|---|---|---|---|---|
| A reference data folder | 22,112 (all version 264) | 13,911 | 8,201 | none |
| 10 patch archives | 3,945 (1 of version 272) | 3,427 | 504 | none |
| 59 patch archives | 29,969 (11 of version 272, 21 of 274) | 14,042 | 14,965 | 7: 6 of version 256, 1 of 263 |
| 6 archives of files named by number | 644 (7 of version 272, 637 of 274) | 598 | 16 | none (30 with no skin in the folder) |

Their animation, read and posed by the animation test (each sequence at four times):

| Folder | Sequences | In `.anim` files | Tracks out of order (trimmed) | `.anim` refused | Poses outside their box |
|---|---|---|---|---|---|
| A reference data folder | 88,409 | 6,329, all found | 1 | none | 8,296 of 353,636 (2.3%) |
| 10 patch archives | 48,144 | 3,233 (133 with no file) | 7,051 | 4: 2 keys past the file's end, 2 another model's | 7,680 of 192,028 (4.0%) |
| 59 patch archives | 210,838 | 15,939 (1,309 with no file) | 8,441 | 815: 108 keys past the file's end, 707 another model's | 52,462 of 834,856 (6.3%) |
| 6 archives of files named by number | 19,650 (39 models' in shared skeletons) | 3,094, by number (3 with no file) | none | none | 1,586 of 78,588 (2.0%) |

The 4 models whose skin does not fit them (a part's vertices past the model's) now read, that part left out; as
characters, every batch of theirs is left out here (their textures come from the tables). The tracks out of order
are fewer than before since the `.anim` files made for another model are refused, not read.

The test fails past 5% out, which only the 59 patch archives go past. What puts them out is in their files, not in
the posing:

- Most of the poses out are of models whose boxes are smaller than the model at rest (converted models whose boxes
  were kept from another): counted against the box or the model at rest, whichever is larger, 0.9% are out in the first
  two folders and 2.0% in the 59 patch archives.
- 2,356 of the 59 patch archives' poses (5 of the 10's) are not finite: 17 player models of one archive whose
  `.anim` files are an earlier archive's, most likely made for the model it replaced. Their keys fit the file, so read, and posed
  the bones to nonsense; a bone key not finite or past 1e16 now refuses such a file (docs/unknowns.md). Two of the refused `.anim` files are the same mismatch (a model replaced in one archive, its
  `.anim` files left as an earlier one's).
- The other 106 refused `.anim` files are one custom race's, male and female: each holds its sequence's keys packed
  track after track, but the model's tracks still give the keys' places as if they were in the model (all but the
  first). Hailstone refuses such a file, leaving the sequence at rest.

The 39 models of the last folder whose bones are in a shared skeleton (13 of them
built on a parent's) are posed with it. A rotation taken the other way round puts three
times as many out in the first folder. An `.anim` refused, or missing, leaves its sequence at rest.

Their particle emitters, read and each run for three seconds by the particle test:

| Folder | Emitters (plane, sphere, spline) | Ribbons | Refused | Particles live at the end |
|---|---|---|---|---|
| A reference data folder | 25,440 (18,528, 6,779, 133) | 1,502 (1,249 with 65,287 edges at the end, all finite) | none | 596,283, all finite |
| 10 patch archives | 3,315 (2,187, 1,118, 10) | 120 | none | 46,034, all finite |
| 59 patch archives | 23,322 (17,225, 6,087, 10) | 800 | none; one model names a particle model the folder lacks | 495,052, all finite |
| 6 archives of files named by number | 484 (259, 195, 30) | 4 | none | 5,251, all finite |

The one model each patch folder refused here before (its particle model name's count out of range) was of version
272, whose emitters were read 476 bytes apart instead of 492; it reads now.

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
