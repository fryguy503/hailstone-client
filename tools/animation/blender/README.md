# Blender tools for animation packs

Scripts that build an animation pack's clips in Blender by retargeting a bought animation library onto a Luclin
player model's skeleton ([docs/research/animation-packs.md](../../../docs/research/animation-packs.md)). They run
inside Blender (5.3), not as part of the build, and ship nothing: the model comes from the player's own game folder
(`chrdump --luclin --gltf`), the animations from the library the author bought.

| File | What it does |
|---|---|
| `retarget_rpg.py` | `retarget(src_action, out_name, ...)`: one clip from the library's rig onto a target rig through a T-pose, grounded on the target's own body, held items following the library's weapon bones. |
| `build_clips.py` | `build(names)` bakes recipes from `clips.json` on DAM and again on each rig of its skeleton family; `build_family(code, names, prefix)` bakes on one other rig. |
| `eq_pose.py` | post-steps on a baked clip: the game's own arm pose, a held item turned, an arm mirrored, a turn taken out of the hips, an arm swing added in step with the legs (`step_swing`), DAM's two-handed grip copied onto another body (`grip_from`), a held item tilted (`tilt_point`), and the robe following the legs (`robe_follow`). |
| `show_clip.py` | `show(name)`, `show_chain(clips, blend=True)`: plays clips on the rigs beside their sources, labelled, with the game's cross-fades. |
| `export_pack.py` | run headless on a copy of the `.blend`: writes one model's clips as `<MODEL>.glb` (the rig and its actions only, no mesh or game clip), then trims it (`trim_glb`: channels that never change dropped or cut to one key, the animation data in one buffer view; about 60% smaller, the same poses): `blender --background copy.blend --python export_pack.py -- CODE OUT_DIR clips.json`. `trim_glb` also runs without Blender on a file already exported. |
| `import_rig.py` | `import_rig(code, y)`: a rig's `chrdump` export and its held items into a family's `.blend`, its game clips muted (see "A new family's `.blend`"). |
| `manifest_defaults.py` | gives every animation a manifest names a `[clip <name>]` section at its defaults (`speed = 1.0`, loop left to the slot), keeping existing ones: run it after adding clips to a manifest. |
| `clips.example.json` | the recipe list's format, with made-up names (see "clips.json"). |
| `bone_map_rpg_pack.json` | the library rig's bones to the Luclin skeleton's. |

## Folders

- The scripts find each other and the bone map beside themselves: exec them with their path,
  `exec(open(p).read(), {"__file__": p})`. Without `__file__` they use `HAILSTONE_ANIM_TOOLS`.
- The work folder (`HAILSTONE_ANIM_WORK`, default `~/blender/dam`) holds the `.blend`, `clips.json` (the recipes:
  source file, options, poses; its `library` key is the library's folder) and the pack's manifest. Those hold the
  game's model and the library's names and stay out of the repository.

## clips.json

The recipe list `build_clips.py` bakes from, in the work folder. The real one names the bought library's files and
stays out of the repository; [clips.example.json](clips.example.json) shows the format with made-up names. Its keys:

- `library`: the library's folder; each `src` is a file under it.
- A recipe's `name` is the clip's name in the pack. Its first part is the game slot it was made for (`C05`, `P01`).
  The scripts read more of it: `_Up` in a walk or stand straightens the back (`STRAIGHTEN_CODES`), `_2H_` and `_SP2_`
  mark a two-handed clip (the grip copy), `_DW` and `_None` decide what `show_clip.py` shows held, and a `D05` clip
  ends with the tail laid down.
- `src` and `src_action`: the library file, and the name its imported action gets (shown beside the result).
- `options`: retarget() arguments. `ground_mode` `"each"` grounds every key on its own (sits, deaths, jumps, ducks,
  turns), `drop_repeated_last`, `no_follow` (a point that keeps still), `items` (a point's reference item and the
  library item it follows: `"L_POINT_TRACK": ["_IT166_L", "SRC_Sword_L", "blade"]` for a left-hand sword),
  `weapon_adjust`.
- `join`: pieces baked on one ground and played back to back; each piece's `frames` are the source frames it keeps.
- `mirror`: the source mirrored left for right first (the off hand's clips, which the library lacks).
- `from` + `pose`: a built clip copied and reposed by `eq_pose.py` (`arm`, the game clip whose right arm it takes;
  `match_shoulder`; `sword_aim`, the world direction the sword is turned to; `mirror_left`, `mirror_right`).
- `pose` on any recipe: steps after the retarget, such as `cancel_turn` (a turn taken out of the hips: the game
  turns the spawn), `aim_point` (an item turned on its point, eased in over `ramp`), `step_swing`, `narrow_stance`.

The real file keeps one recipe per line, so a diff shows a recipe's whole change.

## A new family's `.blend`

Each skeleton family is built in a `.blend` of its own, with DAM kept in it as the master: two-handed grips are copied
from DAM's clips (`grip_from`), new rigs are measured against his, and `show_chain`'s loop takes his track as its
template. The files so far, in `~/blender/<name>/`: `dam` (DAM, the elves), `ogre` (ogres, trolls), `short` (dwarves,
halflings, gnomes), `human` (humans, Erudites, barbarians), `beast` (Iksar, Vah Shir).

1. Export the rig and its held items with `chrdump` (this repository's tool, built with glTF output) from a game
   folder that has the rig's Luclin model switched on (`UseLuclin<Race><Gender>=TRUE` in a copy's `eqclient.ini`;
   with it off, `--luclin` gives the classic model). For `IKM` into `~/blender/ikm`:

   ```sh
   G=<game folder>; C=IKM; c=ikm; H=~/blender/$c/held; mkdir -p $H
   chrdump --game-dir $G --luclin --gltf ~/blender/$c/$c.glb $C
   chrdump --game-dir $G --luclin --primary 166 --gltf $H/${c}_it166.glb $C
   chrdump --game-dir $G --luclin --secondary 166 --gltf $H/${c}_it166_l.glb $C
   chrdump --game-dir $G --luclin --secondary 10533 --gltf $H/${c}_it10533.glb $C
   chrdump --game-dir $G --luclin --secondary 12324 --gltf $H/${c}_it12324.glb $C
   chrdump --game-dir $G --luclin --primary 10028 --gltf $H/${c}_it10028.glb $C
   chrdump --game-dir $G --luclin --primary 10750 --secondary 12431 --gltf $H/${c}_it10750_12431.glb $C
   ```

2. Start the `.blend` from an existing one, so DAM, the library's rig (`Skeleton`) and its items come along: save the
   old file, save it under the new name, then remove the old family's rigs, their actions (`<CODE>_*`), their scenes
   and their labels (`_label_<code>`), and purge the orphans. Keep a copy of the old file before large changes.
3. In the new file, `import_rig(code, y)` (import_rig.py) for each rig, 8 apart along y (DAM is at 0).
4. Build a few clips with `build_family(code, names, prefix=code)` and compare the rig with DAM before baking the
   rest: the two-handed grip (the hands' gap on `C03_RPG_2H_Up_B5`), the feet's heading in a walk and the built
   stand, the floor, and a skirt's clipping. A rig that differs gets a per-rig setting (`GRIP_RIGS`,
   `FOOT_HEADING_FROM`, `FOOT_TURN_IN`, `ROBE_TUNING`, `SHIELD_TILT`, `TAIL_LAY`), as the sections below record.
5. Bake every recipe in two runs of about 92 clips (`names[:92]`, `names[92:]`), saving after each, and check the
   game clips' NLA tracks are still muted.
6. Add the rig to `show_clip.py`'s `RIGS` (its items show and hide per clip only for rigs listed there), and export it
   with `export_pack.py` from a copy of the file. Its manifest starts as a copy of DAM.ini (males) or DAF.ini
   (females) with its own title line, in the work folder's `pack/`.

## Rules learned building the Dark Elf male's set

- The rig's own game clips (NLA tracks) stay muted while baking; grounding measures the posed body.
- Hidden objects are not evaluated: the retarget shows its reference items while it measures them.
- Grounding uses only vertices of bones the map drives (a robe held in the game's stand would lift a seated body).
- The library has no robe, so every built clip ends with `robe_follow` (eq_pose.py): the six ROBEPOINT chains turn
  toward the knees. Held in the game's stand, a skirt or robe let the legs swing through it.
- Clips grounded frame by frame (sits, deaths, jumps, ducks, turns) are baked per rig, never copied between rigs.

## Rules learned building the ogres and trolls

They are built in a `.blend` of their own (`~/blender/ogre/ogre.blend`, DAM kept as the master), with the same
recipes. A rig whose build differs from DAM's gets a per-rig setting rather than a rule for every rig:

- `GRIP_RIGS` (build_clips.py): two-handed clips copy DAM's left-hand grip, read from where the hands' bones are, not
  their rest axes; the clavicle turns when a wide-shouldered arm cannot reach.
- `HOLD_FROM_STAND` (retarget_rpg.py): bones kept in the rig's holding stand (P01B) instead of the library's, for a
  hand whose bones rest so far from DAM's that the calibration rolls them (the ogre male's thumbs and fingers).
- `SHIELD_TILT` (eq_pose.py): the shield turned away from a bulky hand.
- `ROBE_FROM_STAND`, `ROBE_ROLE_FIX` and `ROBE_TUNING` (eq_pose.py): a robe's chains placed from the rig's own stand,
  its forward taken from the hips where the stand faces off to one side, the back panels kept off forward knees,
  and stiff panels flared out from thick legs.
- `FOOT_HEADING_FROM` (retarget_rpg.py): measure each new rig's stand feet; one turned well out is corrected.
- A rebuild leaves no clip as the rig's active action (it would override show_chain's loop), but it does empty the
  loop's NLA strips for the rebuilt clips: show the chain again.

## The short races

The dwarves, halflings and gnomes (DWF, DWM, HOF, HOM, GNF, GNM) are built in `~/blender/short/short.blend`, DAM
kept as the master, with the same recipes and these per-rig settings:

- All six take DAM's two-handed grip (`GRIP_RIGS`) and the 20-degree shield tilt (`SHIELD_TILT`).
- The stand turns one foot out on DWF, DWM, HOF, GNF and GNM (`FOOT_HEADING_FROM`); HOM's feet are as DAM's.
- Before tuning a skirt, check what it is skinned to. The dwarf and gnome females' outfits have nothing on the
  ROBEPOINT bones: their skirt is part of the body mesh, on the pelvis and chest bones, and the robe settings cannot
  move it. The halfling female's hangs from the robe chains; `ROBE_TUNING` follows her knees further (`own`,
  `middle`) and flares it 15 degrees.

## The humans and Erudites

The human and Erudite males and females (HUM, ERM, HUF, ERF; the Erudites borrow the humans' skeletons) are built
in `~/blender/human/human.blend`, DAM kept as the master:

- The males take DAM's two-handed grip (`GRIP_RIGS`); the females' hands reach the hilt as built.
- The females' stand turns the left foot in, so their left foot is corrected (`FOOT_HEADING_FROM`).
- The Erudites' skirts hang from the robe chains. Both take `back_trail` 0, as the other males (the hips came
  through the back panels), and a 15-degree flare; the female also follows her knees further (`own`, `middle`),
  as the halfling female does.

## The barbarians

The barbarian male and female (BAM, BAF; each has its own skeleton) are built in `~/blender/human/human.blend` too:

- The male takes DAM's two-handed grip (`GRIP_RIGS`); the female's hands reach the hilt as built.
- The male's stand turns the left foot in, so his left foot is corrected (`FOOT_HEADING_FROM`).
- Both kilts take `back_trail` 0 and a 5-degree flare (`ROBE_TUNING`). Wider flares clipped less but looked far too
  wide.

## The Iksar and Vah Shir

The Iksar male and female (IKM, IKF) and the Vah Shir male and female (KEM, KEF; each has its own skeleton) are
built in `~/blender/beast/beast.blend`, DAM kept as the master. Their tails, which the library rig lacks, are made
from the game's own clips:

- `tail_from_game` copies the tail from the rig's game clip for the same slot (`<code>_C05` for the C05 combos, the
  stand where there is none), stretched over the clip; the root keeps the game's angle to the hips, since the tail
  hangs from the chest and the library bends the chest otherwise.
- `tail_floor` turns the root up wherever the tip would go into the floor (sits still dip about 0.1).
- `tail_lay` ends every death (D05) with the tail straight back from the hips and down to the floor at the tip; the
  Vah Shir male holds his near the hips first (`TAIL_LAY`), clear of his legs.

`build_family` runs all three on any rig with tail bones. The males and the Vah Shir female take DAM's two-handed
grip (`GRIP_RIGS`); the Iksar male's right foot and the Vah Shir's left are corrected (`FOOT_HEADING_FROM`). The Vah
Shir male has no robe bones, and `robe_follow` skips him.
