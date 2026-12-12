# M2 texture packs: a guide

This guide walks a pack author through drawing EQ's creatures, held items and spells with M2 models: where the models
come from, which tools write which files, what each file in the pack's `m2/` folder holds, and how to try a change in
game before writing it down. [m2-models.md](m2-models.md) is the reference behind it: every rule, the reasons, and
what the reference client does. This page links to it rather than repeating it.

Hailstone ships no models. A pack reads them from game files the player owns, and nothing here ever writes into those
files.

## The pack's m2/ folder

A texture pack is a folder under the client's `textures/` (chosen with `display.texture_folder`, the Options window,
or the viewer's `--textures`). Everything M2 is in its `m2/` folder:

```
textures/<pack>/
  m2/
    assets.txt                    where the models come from: an archive folder, a CASC install, or both
    eq_race_model_overrides.txt   EQ races drawn as M2 creatures          (you write it; m2races starts one)
    eq_race_model_mappings.txt    EQ's animations by M2 animation id      (m2races writes it; you may edit it)
    eq_item_model_overrides.txt   EQ item models (IT<n>) drawn as M2 items (you write it)
    item_visuals.txt              the looks of Item rows                   (m2items writes it)
    eqspell_overrides.txt         EQ spells given M2 looks                 (you write it; m2spells starts one)
    spell_visuals.txt             the looks of SpellVisual rows            (m2spells writes it)
    race_visuals.txt              a list of creature rows to choose from   (m2races writes it; not read by the client)
    race-images/                  a picture of each creature look, index.html to browse them (m2races --images)
    *.m2, *.skin, *.anim, *.blp   loose files the blocks name that the archives lack
  models/<zone>/
    <object>.m2, <object>.m2ref   zone objects replaced by M2s
    placements.txt                M2s added to a zone
```

Every file is optional. Each is read again whenever the pack is set: at start, when a character's settings set it,
or when it is changed in the options. A creature or item already drawn keeps its look until it is drawn again (the
next zone is the sure way).

| File | Read by the client | Written by | Reference |
|---|---|---|---|
| `assets.txt` | yes | you; m2items and m2spells write one when the folder has none | [The archive folder](m2-models.md#the-archive-folder) |
| `eq_race_model_overrides.txt` | yes | you; m2races writes a starting one | [Creature models](m2-models.md#creature-models) |
| `eq_race_model_mappings.txt` | yes | m2races; edit it freely | [Animation mappings](m2-models.md#animation-mappings) |
| `eq_item_model_overrides.txt` | yes | you | [Item models](m2-models.md#item-models) |
| `item_visuals.txt` | yes | m2items, plus your own blocks from 1,000,000,000 up | [item_visuals.txt and m2items](m2-models.md#m2item_visualstxt-and-m2items) |
| `eqspell_overrides.txt` | yes | you; m2spells writes a starting one | [eqspell_overrides.txt](m2-models.md#m2eqspell_overridestxt) |
| `spell_visuals.txt` | yes | m2spells, plus your own blocks from 1,000,000,000 up | [spell_visuals.txt and m2spells](m2-models.md#m2spell_visualstxt-and-m2spells) |
| `race_visuals.txt` | no: a list to choose from | m2races, anew each run | [m2races](m2-models.md#m2races) |

Any other `.txt` file in `m2/` is not read. A listing you saved yourself (the tools' `--casc <install> -` output, for
example) can sit there under any name.

## Where the models come from

`m2/assets.txt` names the sources, `key = value` a line, `#` starting a comment. A folder may be absolute or relative
to the pack's folder.

| Key | Value | When not given |
|---|---|---|
| `mpq` | a folder holding a `Data` folder of MPQ archives, or the archives themselves | no archives are read |
| `mpq_locale` | the locale folder and language to read: `enUS`, `deDE` ... | `enUS` when there is one, else the first |
| `casc` | a local CASC install: the folder holding `.build.info` | no install is read |
| `casc_product` | which of the install's products: `wow`, `wow_classic` ... | the first its `.build.info` lists |
| `item_scale` | every M2 item drawn this many times its size, before its block's `scale` | 2 |
| `spell_scale` | every M2 spell look's models drawn this many times their size, before the stage's `<stage>_scale` | 10 |

Four setups cover what a pack can do:

### 1. An archive folder (a 3.3.5 client's Data folder)

```ini
mpq = D:\Games\WoW335\Data
```

Models, textures, animations and tables (DBC) all come from the archives. Creature animations are found by their
AnimationData names, so the mappings file is not needed (one still applies when it is there).

### 2. A CASC install alone (a newer client)

```ini
# mpq = ...                       (left out)
casc = D:\Games\World of Warcraft
casc_product = wow                # optional
mpq_locale = enUS                 # optional: the install's language
```

Models are read from the install by file number (`fileid\4036647.m2`) and the creature, item and spell rows from its
DB2 tables, their columns from the definitions shipped in the client's `m2/db2/dbdef/`. Two things differ from an
archive folder:

- **Animations need `eq_race_model_mappings.txt`.** The install's AnimationData has no names, so without the file a
  creature stands in its rest pose (a T-pose). Write the file once with m2races from any 3.3.5 folder ("The tools"
  below), or copy one from another pack: it holds animation ids, which are the same in both clients.
- **Skins come with the rows.** The install's CreatureDisplayInfo names each row's skins by file number
  (`TextureVariationFileDataID`), so a retail row draws skinned as it is: `/debug_m2_creature_change 100205` is a
  skinned centaur with no `skin1` to `skin3`.

Sounds are the install's Ogg files. Nothing is downloaded: a file the install does not hold locally is missing, and
an encrypted one is refused (the log says which).

### 3. Both

```ini
mpq = D:\Games\WoW335\Data
casc = D:\Games\World of Warcraft
```

The archives come first, then the install for a name the archives lack. Tables are never mixed: when the archive
folder has a DBC table of a kind, it is read and the install's DB2 table of that kind is not. This suits a modified
3.3.5 client whose own tables name retail models by number (`retail\centaur\4036647.m2`): the rows come from its
DBCs, the models from the install.

Such a client's rows for a newer player race (centaurs, ethereals) name no skins: its own client composes them at
run time, and a DBC row names skins by file name, not number. Those rows draw without their skinned parts until a
race block gives `skin1` to `skin3`; the community listfile finds the files ("Finding a creature's skins" below).
The same row number read from the install alone (setup 2) has its skins.

### 4. A pack's cache

`m2cache` packs only what the pack's override files use into one MPQ, from whichever sources `assets.txt` names, so
an author can play without the full install. It is for the author's own use: its files are the game's, so a cache is
never shared or committed.

```sh
m2cache textures/mypack D:\Cache\Data\mypack-cache.mpq
```

Then point the pack at the folder holding only that MPQ and drop `casc`:

```ini
mpq = D:\Cache\Data
```

Run it again after adding blocks: the cache has only what the files used when it was made.

## The tools

They are built with the client into its `tools/` folder (`build/hailstone/tools/m2races`; on Windows
`build\x64\hailstone\tools\m2races.exe`, with the DLLs they need beside them) and run from a terminal. None writes into an archive
folder or install; each refuses to.

| Tool | What it does |
|---|---|
| `m2races` | writes `race_visuals.txt` (every creature model, its rows, animations, size, skins and sounds), a starting `eq_race_model_overrides.txt`, and `eq_race_model_mappings.txt`; `find TEXT` searches the models |
| `m2items` | writes `item_visuals.txt`: a block for each held item (weapons, shields, off-hand items) |
| `m2spells` | writes `spell_visuals.txt` (a block for each spell look) and a starting `eqspell_overrides.txt`; `find TEXT` searches spell names |
| `m2cache` | writes a pack's cache MPQ ("A pack's cache" above) |
| `mpqdump` | looks inside: lists, finds, extracts and decodes files, prints a model's parts or a table's rows |

Options the first three share:

| Option | Meaning |
|---|---|
| `--locale LOCALE` | the archives' locale folder |
| `--casc INSTALL` | a CASC install, searched after the archives |
| `--casc-product NAME` | the install's product |
| `--dbdef FOLDER` | a newer WoWDBDefs `definitions` folder, tried before the shipped one |
| `-` in place of `ARCHIVES` | no archive folder: the install alone (with `--casc`) |

m2races alone also takes `--listfile LISTFILE` (a `number;path` listfile, to name a model's skin files: "Finding a
creature's skins" below) and
`--mappings` (write `eq_race_model_mappings.txt` again over the one there) and `--images` (a picture of each
creature look in `race-images/`, drawn by `hailstone --model-batch`, with `index.html` to browse them:
[Race images](m2-models.md#race-images)). m2items takes `--listfile` and `--images` too: a picture of each held
item's model and texture in `item-images/` ([Item images](m2-models.md#item-images)), and m2spells a short video of
each spell look in `spell-images/` ([Spell images](m2-models.md#spell-images)).

### Examples, by setup

An archive folder, writing straight into a pack:

```sh
m2races  D:\Games\WoW335\Data textures\mypack\m2
m2items  D:\Games\WoW335\Data textures\mypack\m2
m2spells D:\Games\WoW335\Data textures\mypack\m2
```

Each keeps what is yours: `eq_race_model_overrides.txt`, `eqspell_overrides.txt` and `assets.txt` are written only
when absent, the mappings file only when absent or with `--mappings`, and blocks from 1,000,000,000 up survive in
`item_visuals.txt` and `spell_visuals.txt`. `race_visuals.txt` and the rest of the visuals files are written anew.
Back them up first if you edited them below 1,000,000,000.

A CASC install alone, listing its rows (`-` for no archive folder; the second argument is the output folder):

```sh
m2races  --casc "D:\Games\World of Warcraft" - out\retail
m2items  --casc "D:\Games\World of Warcraft" - out\retail
m2spells --casc "D:\Games\World of Warcraft" - out\retail
```

Write them to a folder of their own, not the pack's `m2/`: a pack reading both sources would take the archive folder's
DBC rows, and the numbers of the two sets of rows are not the same.

The mappings file for a CASC-only pack, made from a 3.3.5 folder:

```sh
m2races --mappings D:\Games\WoW335\Data out\mappings
copy out\mappings\eq_race_model_mappings.txt textures\mypack\m2\
```

(It writes `race_visuals.txt` into `out\mappings` too, which you can ignore.)

Searching:

```sh
m2races  D:\Games\WoW335\Data find gnoll           # creature models whose name holds "gnoll", and their rows
m2spells D:\Games\WoW335\Data find "frost nova"    # Frost Nova    spelldbc 122    spell_visual 17
m2races  --listfile community-listfile.csv --casc "D:\Games\World of Warcraft" D:\Games\Modded\Data out\modded
                                                   # a modified client's numbered skins, by their listfile names
```

Looking inside:

```sh
mpqdump D:\Games\WoW335\Data                                   # the archives, in search order
mpqdump D:\Games\WoW335\Data find Creature\Wolf\Wolf.m2        # which archive it is read from
mpqdump D:\Games\WoW335\Data model Creature\Wolf\Wolf.m2       # animations, parts, batches, emitters
mpqdump D:\Games\WoW335\Data model Creature\Wolf\Wolf.m2 wolf.glb
mpqdump D:\Games\WoW335\Data texture Creature\Wolf\WolfSkinGrey.blp grey.png
mpqdump --casc "D:\Games\World of Warcraft" - model fileid\4036647.m2
mpqdump --casc "D:\Games\World of Warcraft" - db2 CreatureDisplayInfo 5   # a DB2 table's first 5 rows
```

### Finding a creature's skins: the community listfile

Needed with a modified client's tables (setup 3), not with an install alone, whose rows name their skins. A model
named by number (a modified client's `retail\centaur\4036647.m2`) keeps its skins by number too, and when the
client's CreatureDisplayInfo rows leave them unnamed (a newer player race's centaurs and ethereals), nothing in the
archives or the install says which numbered `.blp` files are its. The community listfile does: a list
of `number;path` lines that names the game's files by number, kept by the wowdev community (the
[wow-listfile](https://github.com/wowdev/wow-listfile) repository; `community-listfile.csv` in its releases).

- **Who reads it:** m2races alone, from where you keep it, with `--listfile`. The client never reads it, Hailstone
  ships none, and it does not belong in the pack. It is only a way to find file numbers.
- **What it gives:** for each model named by number, its folder in the listfile
  (`creature/centaur2_male/`), and that folder's `.blp` files that the archives or the install hold, each as the
  `fileid\<number>.blp` to give `skin1` to `skin3`, with its listfile name beside it.
- **When you need it:** `race_visuals.txt` says so under the model: "its folder's files are named by number:
  --listfile lists them". Models named by path (all of a 3.3.5 folder's) list their folders' files without it.

The steps, for a modified client's centaur row, its tables in an archive folder and its models in an install:

1. Download `community-listfile.csv` from the wow-listfile repository's latest release, anywhere outside the pack.
2. Run m2races with it, the install, and an output folder of its own:

   ```sh
   m2races --listfile D:\Downloads\community-listfile.csv --casc "D:\Games\World of Warcraft" ^
           D:\Games\Modded\Data out\modded
   ```

3. In `out\modded\race_visuals.txt`, find the model (search for its number, `4036647`). Under it:

   ```
   #   skin1, skin2 (replaceable textures) not named by every row (skin1 draws 13 parts (0-7, 26, 27, 32, 34, 36);
   #   skin2 draws 34 parts (...)); its folder's files, for skin<n> = <file> ...
   #     fileid\4036659.blp  centaur2_male_body_1
   #     fileid\4036660.blp  centaur2_male_armor_black
   ```

   The names say what each file is (a body, an armour), and the parts each slot draws tell the slots apart: the
   centaur's `skin1` draws its body, its `skin2` the armour over it. A small "reflect" file is a reflection map,
   not a skin.
4. Try them in game on a target, swapping the two if the model looks smeared:

   ```
   /debug_m2_creature_change 100205 skin1=fileid\4036659.blp skin2=fileid\4036660.blp
   /debug_m2_creature_change
   ```

   The second prints the `[race n]` lines, skins included, to paste into `eq_race_model_overrides.txt`.

A newer game build may hold files the listfile does not name yet; m2races then says "the listfile names neither it
nor its folder's files". Download a newer listfile.

## Trying a change in game

The `/debug_m2_*` commands draw a change at once, without editing a file, and print the lines to paste. A change
lasts until the zone changes; nothing is saved or sent to the server. Each acts on your target, or on yourself with
no target. They need the pack to be set and its sources to read.

### Creatures: /debug_m2_creature_change

| Command | Does |
|---|---|
| `/debug_m2_creature_change <row> [scale] [skin1=<file>] [skin2=<file>] [skin3=<file>] [held=<factor>]` | draws the target as that CreatureDisplayInfo row, with its race block's animations; `held=` sizes the EQ items it holds (a block's `held_scale`) |
| `/debug_m2_creature_change` | prints the `[race n]` lines that draw it as it is drawn now |
| `/debug_m2_creature_change off` | its own model again |
| `/debug_m2_creature_change sounds` | lists the row's creature sounds, by EQ sound kind |
| `/debug_m2_creature_change sound <kind> [eq]` | plays one kind now as the game would; `eq`: EQ's own, to compare |

```
/debug_m2_creature_change 165                  a wolf, from a 3.3.5 folder
/debug_m2_creature_change 165 1.4              the same, 1.4 times the size
/debug_m2_creature_change 1455 held=4          a large model whose hands dwarf EQ's weapons: them 4 times the size
/debug_m2_creature_change 100205               a retail row, from a CASC install (needs the mappings file)
/debug_m2_creature_change 60074 1 skin1=fileid\4036659.blp skin2=fileid\4036660.blp
                                               a row whose skins are left to the client, given by number
/debug_m2_creature_change 60074 skin1=Creature\Centaur\CentaurSkin.blp
                                               a skin by path, from an archive folder or the pack's m2/
/debug_m2_creature_change sounds               death ...; hit1/hit2/hit3/hit4 ...; attack1 ...
/debug_m2_creature_change sound death          the creature's death sound (or the block's, or silence)
/debug_m2_creature_change sound death eq       EQ's own death sound for the race
/debug_m2_creature_change                      [race 42] / creaturedisplay = 165 / scale = 1.4 ...
```

The row number is the one `race_visuals.txt` lists (`creaturedisplay 165 ...`). A row whose model reads but draws
nothing is missing its skins; try the files `race_visuals.txt` lists under the model.

### Creatures: /debug_m2_creature_grip

EQ's weapons are made for EQ's grip bones, so a sword in an M2 creature's hand may point anywhere. Target a creature
holding a weapon and turn the hand's point until it looks right:

```
/debug_m2_creature_grip right 0 90 0           turn, tilt, roll (degrees) of the right hand's point
/debug_m2_creature_grip left 0 90 0
/debug_m2_creature_grip shield 0 0 90
/debug_m2_creature_grip all 0 90 0 0 0.2 0     all three, moved 0.2 up after the turns (forward, left, up)
/debug_m2_creature_grip none                   every grip off: the model's own points
/debug_m2_creature_grip                        prints grip_right / grip_left / grip_shield lines to paste
```

Try turns of 90 first. It works only on a spawn already drawn as an M2 creature.

### Items: /debug_m2_item_change

| Command | Does |
|---|---|
| `/debug_m2_item_change <n> <itemdbc row \| M2 name> [key=value ...]` | every spawn holding `IT<n>` holds that look |
| `/debug_m2_item_change primary ...` / `secondary ...` | the item in your target's hand, whatever its number |
| `/debug_m2_item_change <n> off` | `IT<n>` as it was |
| `/debug_m2_item_change off` | every item as it was |

```
/debug_m2_item_change 63 19019                                  IT63 as Item row 19019's look
/debug_m2_item_change primary 19019                             what the target holds in its main hand
/debug_m2_item_change 63 Item\ObjectComponents\Weapon\Sword_1H_Example.m2
/debug_m2_item_change 63 19019 scale=1.2 turn=90                any [model n] key, as key=value
/debug_m2_item_change secondary 2042 kind=shield offset=0 0 1
/debug_m2_item_change 63 19019 effect0_m2model=Spells\Example_Glow.m2
```

Each prints the `[model n]` block to paste into `eq_item_model_overrides.txt`. It changes the hands only: the item
preview and items on the ground keep their own look.

### Spells: /debug_m2_spell_change and /debug_m2_spell_play

| Command | Does |
|---|---|
| `/debug_m2_spell_change` | lists the spells last cast near you: id, name, effect number, caster |
| `/debug_m2_spell_change <spell>` | says what each stage of the spell plays now, and why |
| `/debug_m2_spell_change <spell> key=value ...` | gives the spell a tried `[spell n]` block in place of the file's; prints it to paste |
| `/debug_m2_spell_change effect <n> ...` | the same for an `[effect n]` block |
| `/debug_m2_spell_change <spell> off` / `off` | the file's block again, for one spell or every one |
| `/debug_m2_spell_play <spell> [casting \| landing]` | plays the cast on you, then the landing on your target when its cast time is up |

```
/debug_m2_spell_change                         spell 5345 Tempest Wind, effect 284, by a storm giant ...
/debug_m2_spell_change 5345                    what Tempest Wind plays at each stage:
                                               casting: spell_visual 1007, from m2/eqspell_overrides.txt [spell 5345]
                                                 precast on the caster: lefthand Spells\...m2; sound ...
                                               landing: ...  flight: no block gives it: EQ's own plays ...
/debug_m2_spell_change 5345 spell_visual=1007 cast_attach0_pitch=90 impact_chest_m2model=none
/debug_m2_spell_change 2345 landing_m2model=Spells\Holy_ImpactDD_High_Base.m2 landing_scale=2 landing_keepeq=yes
/debug_m2_spell_change effect 13 casting_spelldbc=133 casting_offset=0 0 1
/debug_m2_spell_play 5345                      the cast on you, then the landing on your target
/debug_m2_spell_play 5345 landing              the landing alone, now
/debug_m2_spell_change 5345 off                the file's block again
/debug_m2_spell_change 93 spelldbc=133 casting_scale=2 landing_scale=2 flight_scale=2 lasting_scale=2
                                               Fireball's look at twice spell_scale's size, every stage
```

A tried block takes the place of the file's whole block, so give every stage you want in it. There is no one
scale for a whole block: each stage has its own (`casting_scale`, `landing_scale`, `flight_scale`,
`lasting_scale`), so a look twice its size needs all four. They multiply `assets.txt`'s `spell_scale` (10 when not
given), which sizes every look of the pack at once. It plays for every caster of the spell, not just
your own play, until the zone changes. The explanation names what does not read (a
model, a sound file, a look the tables lack), which is the usual reason a stage shows EQ's own effect.
`/debug_m2_spell_play` sends nothing: no cast, buff or hit happens, only the particles and sounds. It does not play
the flight or lasting stages yet; cast the spell for those, or use the model viewer, which plays a stage on a model
without a server: `--spell-effect N --spell-stage S`, or `--spell-id N` for a `[spell N]` block
([Where the models stand](m2-models.md#where-the-models-stand)).

## The files

All the override files share one syntax ([The m2/ folder and its override
files](m2-models.md#the-m2-folder-and-its-override-files)):

- Blocks of `key = value` lines, each starting at a `[kind number]` header.
- `#` starts a comment, to the end of the line. Case does not matter; blank lines and spaces around words do not count.
- Numbers are 1 to 2,147,483,647.
- A header that does not read skips its block. A line that is not `key = value`, or before the first header, is
  skipped. A value that does not read leaves its block out. An unknown key is skipped. Each problem is logged with
  its line number.
- The same header twice: the later block is used.

A file name is looked for in the archive folder first, then the install, then as a file of that name in the pack's
`m2/`. A number (`fileid\4036647.m2`) is a file of the install, or of an archive that keeps files by number.

### eq_race_model_overrides.txt: `[race <n>]`

`n` is an EQ race number, or a new race's from 10,000 up.

| Key | Value | Example |
|---|---|---|
| `creaturedisplay` | the CreatureDisplayInfo row: model, skins, geosets, scale | `creaturedisplay = 165` |
| `texture<n>` | the row for EQ body texture `n` (0 to 254), in place of `creaturedisplay` | `texture1 = 161` |
| `scale` | size over EQ's own for the spawn (default 1) | `scale = 1.2` |
| `skin1` to `skin3` | the file for that skin slot, in place of the row's | `skin1 = fileid\4036659.blp` |
| an EQ tag or classic code | which animation plays for it: a name or id, a variation, or a list tried in order | `STDA = ReadyUnarmed`, `C05 = Attack1H 1`, `STND = 0, 12345` |
| `grip`, `grip_right`, `grip_left`, `grip_shield` | turn, tilt, roll (degrees) [x y z] for EQ's items in its hands | `grip = 0 90 0` |
| `sounds` | `creature`: the creature's own sounds, its other kinds silent; `eq`: EQ's (the default) | `sounds = creature` |
| `sound_<kind>` | one kind's files (weighted), `none`, or `eq` for its EQ race's | `sound_hit1 = a.wav 50, b.wav 50` |
| `like` | a new race: the EQ race whose rules it takes | `like = 42` |
| `name`, `name_plural` | a new race's name | `name = Dire Panther` |

```ini
[race 42]                       # wolves
creaturedisplay = 165
scale = 1.1
STDA = ReadyUnarmed
grip = 0 90 0
sounds = creature
sound_walk = eq                 # EQ's footsteps

[race 402]                      # a modified client's centaur row, its skins given
creaturedisplay = 100205        #   (from a CASC install alone, the row has them: skin1 and skin2 not needed)
skin1 = fileid\4036659.blp
skin2 = fileid\4036660.blp

[race 12000]                    # a new race
like = 42
name = Dire Panther
name_plural = Dire Panthers
creaturedisplay = 1234
```

The EQ tags and the animations they play by default are in the table under
[Creature models](m2-models.md#creature-models); the sound kinds are listed in
[Creature sounds](m2-models.md#creature-sounds).

### eq_race_model_mappings.txt: `[m2 animation mapping]`

One block for the whole pack. Each line gives an EQ tag (or classic code) the M2 animation it plays, by id or
AnimationData name, with an optional variation; a comma list is tried left to right, the first the model has winning.
m2races writes a line for every tag, the animation's name in the comment above it.

```ini
[m2 animation mapping]
# Stand
STND = 0
# Death
CRMP = 1
# a model without Stand (0) plays 12345 instead
STDA = 0, 12345
# a variation: the second Attack1H
C05 = 17 1
```

What a tag plays: its race block's key first, then this file, then the animation named in the reference's table. A
tag none of them gives (or whose animation the model lacks, after its fallbacks) plays EQ's own fallback.

### eq_item_model_overrides.txt: `[model <n>]`

`n` is the number of an item's `IT<n>`. Below 1,000,000,000 it changes EQ's own model of that number; from
1,000,000,000 up it is a model only the pack has (the server gives the item `idfile` `IT1000000000` and up).

| Key | Value | Default |
|---|---|---|
| `itemdbc` | an Item row's whole look (item_visuals.txt's block, else the tables); the keys below override it | none |
| `m2model` | the M2 | EQ's model (below 1,000,000,000) |
| `m2texture` | the texture on it | the M2's own |
| `kind` | how it is held: `blade`, `shield`, `whip` or `other` | the game's rules |
| `scale` | size, over `item_scale` | 1 |
| `turn`, `roll`, `tilt` | degrees about the up, forward and left axes | 0 |
| `offset` | x y z: forward, left, up | 0 0 0 |
| `effect0_m2model` to `effect4_m2model` | a glow at that attachment point, or `none` | the look's |
| `effect0_scale` to `effect4_scale` | its size | 1 |
| `own_effects` | `no`: drawn still, without its moving parts and layers | yes |

```ini
[model 1000000000]
itemdbc = 19019
scale   = 2

[model 63]                      # EQ's own IT63, with a glow
effect0_m2model = Spells\Example_Glow.m2
```

### item_visuals.txt: `[itemdbc <n>]`

What `itemdbc = n` takes, before the tables. Keys: `m2model`, `m2texture`, `kind`, and `effect<0-4>_m2model` /
`_scale`. Edit a block to change that look everywhere it is used; add your own from 1,000,000,000 up, which m2items
keeps when it writes the file again.

### eqspell_overrides.txt: `[spell <n>]` and `[effect <n>]`

`n` is an EQ spell id, or an EQ spell effect number. A block gives the whole spell a look, or each stage its own.

| Key | Value |
|---|---|
| `spelldbc` | every stage from a Spell row's look |
| `spell_visual` | every stage from a look (spell_visuals.txt's, else the tables) |
| `<stage>_m2model` | one model for the stage, or `none` for nothing |
| `<stage>_spell_visual`, `<stage>_spelldbc` | a look for that stage alone |
| `<stage>_scale` | size, times `spell_scale` and each model's own (default 1) |
| `<stage>_seconds` | how long it emits; 0: its animation's length, at least 1 s |
| `<stage>_keepeq` | `yes`: EQ's own effect plays too (default no) |
| `<stage>_sequence` | which animation of each model plays, by index (default 0) |
| `<stage>_offset`, `<stage>_turn`, `<stage>_pitch` | moved (forward, left, up); degrees turned; degrees tipped up |
| any key of spell_visuals.txt | changes the look for this spell alone (below) |

`<stage>` is `casting` (on the caster while casting), `landing` (as it lands), `flight` (the missile in flight) or
`lasting` (while its buff or debuff lasts). A stage takes one of `_m2model`, `_spell_visual` and `_spelldbc`.

```ini
[spell 2345]
spelldbc = 133                  # every stage from Spell row 133's look

[spell 5345]                    # Tempest Wind, given 3.3.5's Cone of Cold look (1007)
spell_visual         = 1007
cast_attach0_pitch   = 90       # the cone, tipped forward
impact_chest_m2model = none     # its chest burst on the target left out

[effect 13]
landing_m2model  = Spells\Holy_ImpactDD_High_Base.m2
landing_scale    = 2.0
landing_keepeq   = yes
```

### spell_visuals.txt: `[spell_visual <n>]`

A look: its kits, the models each puts at the spawn's points, and their sounds. m2spells writes a block for each look
a spell uses, with the spells' names in a comment, so a text search for a spell finds its look. Keys are
`<kit>_<point>_<what>` and `<kit>_attach<i>_<what>`:

- `<kit>`: `precast`, `cast`, `impact`, `casterimpact`, `targetimpact`, `missile` (`missile_m2model`,
  `missile_scale`, `missile_pitch` and `missile_sound` only), `state`, `channel` (read, never played).
- `<point>`: `head`, `chest`, `base` (the feet), `lefthand`, `righthand`, `breath`, `leftweapon`, `rightweapon`,
  `special1` to `special3`, `world` (stays where it started).
- `<what>` for a point: `m2model`, `scale`, `pitch`. For an extra model `attach<i>`: `m2model`, `scale`, `point`,
  `offset`, `turn`, `pitch`.
- `<kit>_sound`: one file, or a weighted list (`a.wav 50, b.wav 50`).

```ini
[spell_visual 1000000001]
precast_righthand_m2model = Spells\Fire_Precast_Hand.m2
precast_righthand_scale   = 1.5
precast_attach0_m2model   = Spells\Fire_Ring.m2
precast_attach0_point     = chest
precast_attach0_offset    = 0 0 0.2
precast_sound             = Sound\Spells\PreCastFireLow.wav
impact_chest_m2model      = Spells\Fire_Impact.m2
```

The head of the file m2spells writes explains every key again, as a comment.

### Zone models: models/<zone>/

`<object>.m2` (with its `<object>00.skin`) or `<object>.m2ref` replaces the zone object of that name. An `.m2ref`
takes `model` (a name in the archives) or `file` (an `.m2` beside it), `scale`, `turn`, `roll`, `tilt`, `offset` and
`texture`. `placements.txt` adds objects: `<file> x y z [turn [scale]]` a line, x y z as `/loc` prints them. See
[Models in zones](m2-models.md#models-in-zones).

## When something is wrong

| What you see | Why, and what to do |
|---|---|
| A creature in its rest pose (a T-pose) | No AnimationData names: a CASC install alone. Put `eq_race_model_mappings.txt` in `m2/` |
| An animation plays the wrong move | Its tag's id: change the line in the mappings file, or give the tag in the race's block |
| A creature drawn without its body, or not at all | Its row names no skins: give `skin1` to `skin3` (race_visuals.txt lists the files; for a model named by number, run m2races with the community listfile) |
| A creature smeared | A skin file in the wrong slot: swap `skin1` and `skin2` |
| A weapon pointing the wrong way in a creature's hand | `/debug_m2_creature_grip` |
| A creature silent in a kind | `sounds = creature` silences kinds it has no sound of; `sound_<kind> = eq` |
| Nothing changed after editing a file | Set the pack again, or change zone: a drawn spawn keeps its look |
| A model or row not found | The log names the file or row and the block that wanted it; `mpqdump ... find NAME` |
| A CASC file refused | It is encrypted with a key CascLib does not have, or not held locally (nothing is downloaded) |
| "a newer build than the definitions" in the log | The install is newer than the shipped `.dbd` files: the tools' `--dbdef` with a newer WoWDBDefs |
