# M2 characters (proposal)

A design for drawing EQ spawns with M2 models from the reference data folder: which model a spawn gets, which of its
animations plays for an EQ animation, where things attach, and what it wears. Nothing here is built yet; the work is
tracked in docs/todo.md ("M2 models").

It is part of the M2 extension (docs/m2-models.md), on only when the texture pack has the files. Collision, picking,
heights, nameplate rules and every game rule stay EQ's; the models are a look, so nothing changes against a stock
server.

- Related: docs/m2-models.md (items, spell looks), docs/formats/m2.md, docs/formats/dbc.md,
  docs/formats/characters.md (EQ's own models and appearance).
- Reference: `CCharacterComponent` (the reference client's character dressing), cited by address below.

## Two kinds of model

| | Creature models | Character models |
|---|---|---|
| Tables | `CreatureModelData`, `CreatureDisplayInfo` | `ChrRaces` (a male and a female model a race) |
| Skin | 1 to 3 fixed textures a row (types 11-13) | A body texture built per character (1), hair (6), cape (2) |
| Shape | Fixed, or geosets the row picks (`ApplyMonsterGeosets` @0x004E7790) | Geosets by hair, beard, items |
| EQ match | Every other race: orcs, gnolls, wolves, skeletons ... | Player races, and their NPCs (guards, merchants) |

Creature models need no dressing and cover most of a zone's spawns; character models are where armour comes in.

## Choosing the model

A pack file, `m2/eq_race_model_overrides.txt`, in the style of the item and spell files:

```ini
[race 54]                  # orc, any gender and texture
creaturedisplay = 1234     # a CreatureDisplayInfo row: model, textures, geosets, scale

[race 54 texture 2]        # orc in texture 2
creaturedisplay = 1240

[race 1 male]              # human male: a character model, dressed (see "Armour and clothes")
character = 1 male         # ChrRaces row and gender
scale  = 1.0               # over EQ's own height scaling
offset = 0 0 0
turn   = 0
```

- The most specific block wins: race, then gender, then texture (HeadType too, if helmed creature races need it).
  A spawn with no block keeps EQ's model.
- EQ's height rules still decide the size (`game/spawn_heights.h`). M2 models have their origin at the feet, as EQG
  models do; `scale` corrects a model that comes out the wrong size.

A tool, `m2races`, as `m2items` and `m2spells`:

- writes `race_visuals.txt`: each `CreatureDisplayInfo` row and `ChrRaces` model, with its model file, textures, scale
  and the animations it has;
- `m2races ARCHIVES find TEXT` lists the rows whose model's name holds TEXT;
- writes a starting `eq_race_model_overrides.txt` (its example, commented out) when there is none.

## Animations

EQ's rules still choose what a spawn plays (`game/mechanics/anim_select.h`, `game/spawn_animation.h`): the clip code
(L02, C01, T05 ...). A mapping turns the code into an M2 sequence; it changes only what is drawn.

The mapping is by name. An M2 sequence's id is an `AnimationData.dbc` row, which has a name and a fallback; when a model
lacks an animation the reference client follows the fallbacks. The table is read from the archive folder and the
mapping names its rows, never bare ids, so the fallbacks are the reference client's own.

Proposed defaults (each name checked against `AnimationData.dbc` when read):

| EQ | What | M2 animation |
|---|---|---|
| P01 | stand | Stand |
| O01-O03 | idle fidgets | Stand's variations (`next_variation`), else Stand |
| L01, L02 | walk, run | Walk, Run, played at the movement speed / the sequence's `move_speed` |
| backwards | walking backwards | Walkbackwards |
| L03, L04, L05 | jump, fall | JumpStart, Jump, JumpEnd; Fall |
| L06, L08 | crouch walk, crouch | StealthWalk, StealthStand |
| L09, P06, swim | tread water, swim | SwimIdle, Swim |
| P02, P07 | sit down, sitting | SitGroundDown then SitGround; standing up SitGroundUp |
| P05 | kneel, loot | KneelStart, KneelLoop, KneelEnd (or Loot) |
| C01, C11 | kick, round kick | Kick |
| C02 | pierce | Attack1HPierce |
| C03, C04 | two-hand slash, blunt | Attack2H, Attack2HL |
| C05, C06, C08 | one hand, off hand, hand to hand | Attack1H, AttackOff, AttackUnarmed |
| C07 | bash | ShieldBash |
| C09 | archery | AttackBow or FireBow |
| D01, D02 | hit | CombatWound, CombatCritical |
| D05 | death | Death, then held on Dead |
| T04-T06 | casting | SpellCastOmni, SpellCastDirected, SpellCastArea |
| casting loop | | ReadySpellOmni or ChannelCastOmni |
| S01-S28 | socials | the Emote of each (EmoteCheer, EmoteWave, EmoteBow, EmoteDance ...); the rest EmoteTalk |

An EQ clip with no match (L07 climb, C10 the swimming attack, some socials) takes its `AnimationData` fallback and gets
a row in docs/unknowns.md.

The pack may change any line, for every M2 race or for one:

```ini
[animations]           # every M2 race
C07 = ShieldBash
[race 54]
C08 = AttackUnarmed 1  # a name, and which variation
```

Timing:

- A one-shot plays at its sequence's length; a loop loops.
- Walk and run play at the movement speed / `move_speed`, as the reference client scales them.
- Cross-fades take the sequence's `blend_time` in place of EQ's 100 and 175 ms.

Attacking while moving: EQ layers an attack over a run (`game/anim_layers.h`). How the reference client splits an M2
body for that is not confirmed. At first a one-shot plays on the whole body (a row in docs/unknowns.md); a split at
the spine's key bone comes later.

## Attachment points

| Use | M2 attachment id |
|---|---|
| Main hand, off hand | 1, 2 |
| Shield | 0 |
| Spell points | 20 head, 34 chest, 19 base, 21-22 hands, 17 breath, 23-25 special (`spell_point_of_attachment`) |
| Helm, shoulders, back | 11; 5 and 6; 12 |
| Nameplate height | 18 |
| Sheathed weapons | 26-33, if sheathed weapons are ever shown |

- Held items, EQ's and the M2 item overrides, go at the hands. EQ's items are built for another grip, so a race may
  need `grip_turn`, `grip_tilt` and `grip_offset` keys (the item file has `roll`, `tilt` and `offset` already).
- Spell looks stand at real points on these models, which settles most of "weapon points, special points" in
  docs/todo.md for M2 spawns.

## Armour and clothes

### How the reference client dresses a character model

1. **One body texture, built per character.** Skin, face, hair and underwear come from `CharSections`. Each worn item's
   pieces are then pasted into fixed regions of it (`Paste` @0x004EC550, `PrepSections` @0x004EE0D0, the
   `CreateRequestAU`..`CreateRequestFO` functions, one a region). The 8 regions: upper arm, lower arm, hand, upper
   torso, lower torso, upper leg, lower leg, foot. An `ItemDisplayInfo` row names a texture for each region it covers.
2. **Geosets switch mesh parts on and off:** gloves 4xx, boots 5xx, sleeves 8xx, kneepads 9xx, tabard 12xx, robe
   skirt 13xx, cape 15xx, belt 18xx. `ItemDisplayInfo`'s geoset groups pick them (`GeosRenderPrep` @0x004ED900);
   `HelmetGeosetVisData` hides hair and ears under a helm.
3. **Some items are models of their own:** the helm, an M2 per race and gender (`ComposeHelmModelFilePath`
   @0x004E7800, `AddHelm` @0x004EF0D0) at attachment 11; the shoulders, two M2s at 5 and 6 (`BuildShoulderItemPaths`
   @0x004EF4B0); the cape, a texture on the cape geoset.

### EQ's appearance onto it

EQ gives, a slot (9 of them): material, variation, elite material, hero's forge id and an ARGB tint; and face, hair
style and colour, beard, eyes, HeadType and show_helm (docs/formats/characters.md "Appearance").

A pack file maps EQ materials to `ItemDisplayInfo` rows, slot by slot:

```ini
# m2/eq_armor_overrides.txt
[material 3]                     # EQ plate, on every M2 character race
chest_itemdisplay = 40213        # upper and lower torso, upper arm, sleeve geoset
arms_itemdisplay  = 40213        # EQ's arms slot: the upper-arm region only
wrist_itemdisplay = 40217        # lower arm
hands_itemdisplay = 40217        # hand, lower arm, glove geoset
legs_itemdisplay  = 40215        # upper and lower leg, kneepads
feet_itemdisplay  = 40216        # foot, lower leg, boot geoset
head_itemdisplay  = 40210        # helm model, with show_helm
shoulders_itemdisplay = 40214    # optional: EQ has no shoulder slot

[material 3 race 1 female]       # one race and gender's own
[heroforge 12]                   # a hero's forge set, the same keys
[material 10]                    # a robe (EQ 10-16): a robe row, with the skirt geoset
```

- **Tints by region.** A slot's region pieces are multiplied by its tint before they are pasted, as EQ tints each
  slot's part, so one entry serves every dye. Helm and shoulder models take their slot's tint.
- **Slots that differ.** EQ's arms and wrist slots have no counterpart: arms is the upper-arm region, wrist the lower
  arm. Shoulders have no EQ slot: off unless a material names them, then shown with the chest.
- **Robes.** EQ chest 10-16 already hides the arms and legs pieces (the robe rules in `game/actor_look.cpp`); the robe
  row's skirt geoset and regions cover the same.
- **The head.** EQ face, hair style and colour, and beard map to `CharSections` indices and `CharHairGeosets` /
  `CharacterFacialHairStyles` rows per race, from a table the pack gives (`face 0 = 2`, `haircolor 3 = 5` ...), as
  EQ's palette does not line up with the reference one. show_helm and the head slot decide the helm model;
  `HelmetGeosetVisData` hides the hair under it.
- **Creature models** wear no slot armour, in EQ or here: the texture number picks the `CreatureDisplayInfo` row.

### Baked NPC textures

`CreatureDisplayInfoExtra` names pre-baked NPC body textures. A pack could map an NPC's whole look to one
(`[race 1 male texture n] npcdisplay = ...`) with nothing built at run time: quick for guards and merchants, without
slot tints or mixed pieces. An option beside the full path, not in place of it.

### The work underneath

- A body-texture builder: decodes the BLP region pieces (the BLP reader exists), tints and pastes them. Built off the
  main thread as dressing is now, and cached by the appearance's key, so identical guards share one (512 x 512 RGBA:
  about 1 MB a distinct look).
- Geosets: the skin's sections (`M2Skin::Section::id`) switched on and off; helm and shoulder models attached as child
  models.

## Where it lives in the code

- **A hook, `assets/actor_model_hooks.h`**, as `item_model_hooks.h`: for a spawn's race, gender, texture and
  appearance, a skinned mesh (up to 4 weights a vertex), its textures and batch surfaces, its attachments, and a
  function that poses it for an EQ clip code and time.
- **The M2 extension answers it**: the model, its `.anim` files (`read_m2_anim`), the dressing and the mapping. The
  client names no M2.
- **`ActorRenderer` gains an extension actor**: bones from the hook each frame, beside the held M2 item's batch colour,
  transparency and texture motion it draws now ("Posed M2s in the character renderer" in docs/todo.md).

Converting an M2 into the engine's WLD / EQG model is the other way. It would resample every track at a fixed rate and
lose per-track key times, global sequences, billboard bones and batch animation, which the held-item path keeps; so
not that.

Cost:

- Character models have about 100 to 200 bones. The frame's bone buffer holds 64k matrices: roughly 300 to 600 posed
  M2 spawns.
- Spawns playing one sequence at one time can share a pose; far ones can be posed less often.
- An M2's other skin profiles are its lower-detail meshes, for far spawns.

## Phases

1. **Creature models and animations.** `eq_race_model_overrides.txt`, `m2races`, the hook, the renderer's extension
   actor, the animation mapping with `AnimationData`'s fallbacks, and attachments for held items, spell points and the
   nameplate. It proves the renderer path and the mapping on models that need no dressing.
2. **Character models without armour.** The body texture with skin, face, hair and beard; the head table; hair and
   beard geosets.
3. **Armour.** `eq_armor_overrides.txt`: materials to `ItemDisplayInfo` by slot, tints by region, geosets, robes,
   helms with the hair hidden, shoulders when named; then hero's forge sets.
4. **The rest.** The upper and lower body split; lower-detail skins and shared poses; character select, the item
   preview and the model viewer; baked NPC textures.

## Open questions

Each becomes a docs/unknowns.md row when its phase is built:

- How the reference client splits a body to attack while moving.
- EQ clips with no M2 counterpart (climb, the swimming attack, some socials): `AnimationData`'s fallback meanwhile.
- Races with no counterpart (Drakkin, Froglok, Vah Shir, Iksar): a creature model the pack picks, or EQ's own model.
- EQ material and hero's forge numbers have no relation to `ItemDisplayInfo` rows, so the armour table is chosen by
  hand; `m2races` could list armour rows grouped by look to help.
