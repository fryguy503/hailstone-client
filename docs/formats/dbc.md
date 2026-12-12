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

### WDB2

Cataclysm and Mists of Pandaria keep some tables as `.db2` files in their archives (`DBFilesClient\Item.db2`), in the
format before the DB2 tables a CASC install has. Its records and strings are a DBC's; its header is longer:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `WDB2` |
| 4 | 16 | rows, fields a row, record size, string block size, as a DBC |
| 20 | 4 | the table's hash |
| 24 | 4 | the build it was made for |
| 28 | 4 | when it was written (from build 12881 on, as are the next four) |
| 32 | 4 | the lowest id |
| 36 | 4 | the highest id |
| 40 | 4 | locale |
| 44 | 4 | size of a table of copied rows |

A highest id other than 0 puts an index before the records: 4 bytes an id and 2 bytes a string's length, for each id
from the lowest to the highest. Hailstone skips it (rows are found by their first field, as a DBC's), and refuses a
file with copied rows, which no table it reads has.

Hailstone refuses a file that is neither `WDBC` nor `WDB2`, whose records are narrower than their fields, or whose sizes do not
match the file. A field past the record, or a string offset past the block, reads as 0 or empty. A table's first
field is its id; the last row of an id given twice is the one found by it.

## Hailstone's own tables

`CreatureDisplayInfoGeosetData.dbc` has no counterpart in the reference client's data: a pack's cache made from a
CASC install (m2cache, docs/m2-models.md "A pack's cache") writes it, because a newer client keeps a creature row's
geoset choices in a table of their own, which the reference client's `CreatureDisplayInfo` cannot hold (its 4 bits a
group reach the 800s, and its 0 shows every variant where a newer row's unnamed group is hidden). Its columns are the
newer client's DB2 table's, by WoWDBDefs' names:

| Field | Column |
|---|---|
| 0 | ID (the row's own number) |
| 1 | CreatureDisplayInfoID |
| 2 | GeosetIndex (the group less one: 0 is the 100s) |
| 3 | GeosetValue (the variant: index 0 value 3 shows geoset 103) |

Read with the pair when there (`assets::CreatureDbcTables`); an archive folder of the reference client's has none,
and its rows keep `CreatureDisplayInfo`'s own geosets.

## The item tables

| Table | Fields read |
|---|---|
| `Item.dbc` (8 fields; `Item.db2` in Cataclysm and Mists of Pandaria) | 0 id, 1 class, 2 subclass, 5 display (ItemDisplayInfo id), 6 inventory type |
| `ItemDisplayInfo.dbc` (25; 26 in Mists of Pandaria) | 0 id, 1 first model name, 3 first model texture, the last but one item visual (ItemVisuals id: 23, or 24 of 26) |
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

## DB2 tables (WDC5)

A newer client keeps its tables as DB2 files of the WDC5 kind (`DBFilesClient\*.db2`, in a CASC install by number:
docs/m2-models.md "A CASC install"). `assets/dbc/db2.h` reads them. The format is the community's documentation
(wowdev.wiki, "DB2"), checked against a retail install's tables (build 12.1.7): `CreatureDisplayInfo`,
`CreatureModelData`, `AnimationData`, `TextureFileData` and `ModelFileData` all read.

- **Header** (204 bytes, little-endian): `WDC5`, a version (5), the build as 128 bytes of text, then the rows, fields,
  record size, string block size, table hash, layout hash, lowest and highest id, locale; flags (16 bits: 0x1 sparse,
  0x4 ids in a list) and the id field's index (16 bits); the fields with the ones not stored, the bit-packed block's
  offset, lookup columns, the field-storage block's size, the common block's size, the pallet block's size, and
  the sections.
- **Section headers**, 40 bytes each: the hash of the key it is encrypted with (0: none), its offset in the file, its
  rows, its string block's size, where variable-size records end (sparse), the id list's size in bytes, the
  relationship block's size, offset-map entries, copy-table entries.
- Each field's size and position (4 bytes each), then each field's **storage record** (24 bytes): its bit offset and
  bit size in the record (16 bits each), the size of its data in the pallet or common block, its kind, and three
  values. Kinds: 0 inline (bytes in the record; an array is several elements of the field's bits), 1 bits (unsigned),
  2 a default (the first value) with exceptions by row id in the common block, 3 bits indexing the field's pallet,
  4 bits indexing the field's pallet as arrays (the third value is the array's length), 5 signed bits.
- The **pallet block** (each pallet field's values, 4 bytes each, in field order), then the **common block** (each
  common field's id and value pairs, in field order).
- Each **section**, at its offset: its records (record size each), its strings, its id list (4 bytes a row), its copy
  table (new id, copied id), its offset map (sparse), its relationship block (entries, lowest and highest id, then
  each entry's parent id and the row's index in the section).

A row's id is its id-list entry, else its id field. A string field's value is an offset from where that field is
stored, as if every section's records were one block followed by every section's strings. A copy is the copied row
under the new id; its default-with-exceptions values are the copied row's. A section encrypted with a key not known
reads as zeros from CascLib (`CascStorage::read_zero_filling`): its rows are left out and counted
(`rows_left_out`); a retail `CreatureDisplayInfo` has 38 such rows of 121,994.

The file says how a field is stored, not what it means: which field is which (a model's file number, a scale) is
the caller's, by the table's layout hash. Not read: sparse tables (refused, with the reason). `mpqdump db2 NAME [N]`
shows how a table's fields are stored and its first rows.
