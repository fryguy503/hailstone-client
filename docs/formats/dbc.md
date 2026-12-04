# DBC tables

DBC files are the reference client's data tables, in its archives under `DBFilesClient\`
([m2-models.md](../m2-models.md)). Hailstone reads them ([src/assets/dbc/dbc.h](../../src/assets/dbc/dbc.h)) for the M2
extension: the item tables that give an Item.dbc row's model, texture and glows ([m2-models.md](../m2-models.md) "Item
models"), and the spell tables that give a spell's look ([m2-models.md](../m2-models.md) "Spell effects").

Sources: the community's DBC documentation, as format knowledge only ([THIRD_PARTY.md](../../THIRD_PARTY.md)), and
a reconstruction of the reference client's table records (reference only, no code copied), checked against the tables of
a reference data folder.

## Layout

All numbers are little-endian. A 20-byte header, then the records, then the strings.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `WDBC` |
| 4 | 4 | rows |
| 8 | 4 | fields a row |
| 12 | 4 | record size, bytes (at least 4 a field) |
| 16 | 4 | string block size, bytes |
| 20 | rows x record size | the records |
| ... | string block size | the strings, each ended by a NUL; the block starts with an empty one |

The file's size is exactly the header, the records and the block. Every field is 4 bytes: a whole number, a float
or a string's offset in the block, as the table's record says. The client opens each table by name, whole, from the
first archive that has it (`WowClientDB_Common<T>::Load`); a later patch replaces a table, never merges into it.

Hailstone refuses a file that is not `WDBC`, whose records are narrower than their fields, or whose sizes do not
match the file. A field past the record, or a string offset past the block, reads as 0 or empty. A table's first
field is its id; the last row of an id given twice is the one found by it.

## The item tables

| Table | Fields read |
|---|---|
| `Item.dbc` (8 fields) | 0 id, 1 class, 2 subclass, 5 display (ItemDisplayInfo id), 6 inventory type |
| `ItemDisplayInfo.dbc` (25) | 0 id, 1 first model name, 3 first model texture, 23 item visual (ItemVisuals id) |
| `ItemVisuals.dbc` (6) | 0 id, 1 to 5 the slots' ItemVisualEffects ids |
| `ItemVisualEffects.dbc` (2) | 0 id, 1 the model's name |

Held inventory types (the client's `INVENTORY_TYPES`): 13 one-hand, 14 shield, 15 ranged, 17 two-hand, 21 main hand,
22 off hand, 23 held in the off hand, 25 thrown, 26 ranged (right).

A held item's model is `Item\ObjectComponents\Weapon\` (`Shield\` for a shield) and the display's model name, its
texture the same folder, the display's texture name and `.blp` (`CCharacterComponent::AddHandItem`). The tables name
models `.mdx` or `.mdl`; the client loads the `.m2` of that name (`CM2Cache::CreateShared`). An item visual's slot
`i` is put on the item model's attachment `i`, and left out when the model has none
(`CCharacterComponent::ComponentUtilAddItemVisual`, `CM2Model::AttachToParent`).

## The spell tables

| Table | Fields read |
|---|---|
| `Spell.dbc` (234 fields) | 0 id, 131 and 132 `m_spellVisualID` (SpellVisual ids), 136 to 151 the name's locale columns |
| `SpellVisual.dbc` (32) | 0 id, 1 precast kit, 2 cast kit, 3 impact kit, 4 state kit, 6 channel kit, 8 missile model (a SpellVisualEffectName id), 11 missile sound (a SoundEntries id), 14 caster impact kit, 15 target impact kit |
| `SpellVisualKit.dbc` (38) | 0 id, 3 to 14 the effects (SpellVisualEffectName ids) at the head, chest, base, left and right hand, breath, left and right weapon, special 1 to 3 and the world, 15 sound (a SoundEntries id) |
| `SpellVisualEffectName.dbc` (7) | 0 id, 2 the model's name, 4 its scale |
| `SpellVisualKitModelAttach.dbc` (10) | 0 id, 1 the kit, 2 the effect (a SpellVisualEffectName id), 3 the M2 attachment, 4 to 6 the offset, 7 yaw, 8 pitch, 9 roll (radians) |
| `SoundEntries.dbc` (30) | 0 id, 2 name, 3 to 12 the files, 13 to 22 their weights, 23 the files' folder |

Kit records and their order are the client's (`SpellVisualRec`, `SpellVisualKitRec`, `SpellVisualKitModelAttachRec`);
a spell's look is its first SpellVisual id. A kit's effect slots go on the M2 attachments `AttachSelectKit` gives
them (20 head, 34 chest, 19 base, 21 and 22 the left and right hand, 17 breath, 23 to 25 special 1 to 3); an
impact's kit is the target's or caster's own, else the impact kit (`Spell_C_GetAppropriateImpactKit`).
