# Scripting and plugin reference

This page covers the TLOs and their members, the spawn search words, the
commands, the Lua modules (`mq`, `hailstone`, `ImGui`, `ui`, `hs`) and the compiled plugin SDK
(`sdk/hailstone_plugin.h`). It is for people writing add-ons by hand.

Read docs/plugins.md first. It covers where scripts and plugins live, how they are loaded, what a server's
`hailstone.cfg` allows, the capabilities and the sandbox. This page repeats those rules only where a function needs
one. docs/addons.md covers packaging and releasing an add-on, and docs/navigation.md covers `/nav`, `/stick` and the
`Navigation` TLO.

Names follow MacroQuest. Some compatibility details are still open. See the
[unverified script behavior](unknowns.md#scripts-macroquests-tlos) for the current choices and outstanding checks.

## Contents

- [Conventions](#conventions)
- [Capabilities](#capabilities)
- [Top-level objects](#top-level-objects)
- [Data types](#data-types)
- [Spawn searches](#spawn-searches)
- [Inventory slots](#inventory-slots)
- [Commands for scripts](#commands-for-scripts)
- [The `mq` module](#the-mq-module)
- [The `hailstone` module (Lua plugins)](#the-hailstone-module-lua-plugins)
- [Windows: `ImGui`, `ui` and `hs`](#windows-imgui-ui-and-hs)
- [Compiled plugins: the C SDK](#compiled-plugins-the-c-sdk)

## Conventions

**Three ways to read a TLO.** One TLO evaluator (`src/mq/tlo.h`) answers all three, so they give the same values:

| Where | Example |
|---|---|
| `${...}` text in a command line, `mq.parse`, a plugin's `ParseMacroData` | `/echo ${Me.Buff[1].Duration.TotalSeconds}` |
| Lua's `mq.TLO` | `mq.TLO.Me.Buff(1).Duration.TotalSeconds()` |
| a compiled plugin's `ParseMacroData` | `ParseMacroData("${Target.PctHPs}", buf, sizeof buf)` |

- **Indexes.** `[...]` in text is a call with arguments in Lua: `Spawn[npc radius 50]` is `mq.TLO.Spawn('npc radius
  50')`. Several Lua arguments are joined with commas, so `mq.TLO.Select('a', 'a', 'b')` is `Select[a,a,b]`.
- **Plain values.** In Lua, call a value with no arguments to get its plain value: a number, a string, a boolean or
  `nil`. `mq.TLO.Target()` gives the target's name, and `mq.TLO.Target.Level()` its level. A TLO value also works
  with `tostring`, `..`, `==`, `<` and `<=`, which use its plain value.
- **NULL.** An unknown TLO or member, a member of nothing (`Target.Level` with no target) and a value that does not
  exist are NULL. That is `nil` in Lua and the text `NULL` in `${...}`. It is never an error.
- **Case.** TLO and member names are not case sensitive (`${me.pcthps}` works).
- **Retained Lua values.** A root such as `mq.TLO.Target` looks up the current target. An indexed spawn or a
  spawn from `mq.getAllSpawns()` keeps its identity even if another spawn reuses its ID. A saved buff checks the
  owner, spell, caster and receipt time. A saved aura checks the player, position, spawn ID, icon and available
  spawn identity. A mismatch gives `nil`, including on saved methods. Look up the slot again to act on the
  current occupant. See [Saving a TLO for later](plugins.md#saving-a-tlo-for-later).
- **Text form.** In `${...}`, `TRUE`/`FALSE` stand for booleans and floats get two decimals.
- **Inheritance.** A member a type does not have is looked up on its parent: `character` → `spawn`, `buff` → `spell`,
  `groupmember` → `spawn`. If no type in the chain has the member, it is looked up on the plain value, so
  `Target.Name.Length` works.
- **Coordinates.** `X`, `Y`, `Loc` and the `loc` search word use MQ's coordinates, which are the server's (`/loc`
  order: Y first). The `hailstone` module and the C structs use the zone's own coordinates (`game/coords.h`), with x
  mirrored.
- **Timestamps** are milliseconds. A `timestamp` value's plain value is milliseconds too.
- **`${...}` is expanded once, innermost first.** Text that comes out of a value is never parsed again, so a spawn
  named `${Me.Name}` stays that text. This is a deliberate difference from MQ (docs/plugins.md "MQ commands").
- **Lua version.** Scripts, plugin windows and the UI packs run on Lua 5.5. Code written for 5.4 or older mostly runs
  unchanged. A `for` loop's variable may be assigned, as in 5.4 and LuaJIT (`for line in ... do line = line:sub(2)
  end`), though stock 5.5 made it read-only: Hailstone's Lua keeps it a copy, and assigning it never changes the loop
  (THIRD_PARTY.md). `global` is a keyword for 5.5's global declarations, but it may still be used as a name.

## Capabilities

Each function below names the capability it needs. docs/plugins.md "Capabilities" has the full rules.

| Bit | Name | Covers |
|---|---|---|
| 0x001 | `read` | TLOs, `${...}`, `mq.parse`, `ParseMacroData`, spawn events, the `hailstone` read functions, `get_*` |
| 0x002 | `commands` | commands outside the groups below; `mq.bind`, `AddCommand` |
| 0x004 | `target` | `/target`, `/assist`, `/xtarget`, ... |
| 0x008 | `actions` | `/cast`, `/disc`, `/doability`, `/useitem`, `/attack`, the client actions in the `hailstone` module and host table |
| 0x010 | `move` | `/face`, movement `/keypress`, `/follow`, `/sit`, `/stand`, `/nav`, ... |
| 0x020 | `chat` | plain text, `/say`, `/tell`, channels, emotes, `ucs_send` |
| 0x040 | `events` | `mq.event`, `OnIncomingChat`, `OnFilterChat`, `ucs_channel`, `ucs_subscribe` |
| 0x080 | `ui` | `mq.imgui`, `OnUpdateImGui`, plugin windows, options, menu entries |
| 0x100 | `packets` | `on_packet`, `send_packet`, `OnPacket` |
| 0x200 | `extend` | hooks, `set_flag`, `set_*` server knowledge |
| 0x400 | `login` | running before the zone-in |
| 0x800 | `net` | `tcp_*`, `ws_*`, `server_message`, `on_server_message` |
| 0x1000 | `web` | `mq.web`, `hs.Web*`, `web_*`, `/url`, `/www` |

The C names are `HAILSTONE_CAP_READ` ... `HAILSTONE_CAP_WEB`. A script asks for the bits it needs in its add-on
manifest's `caps` (docs/addons.md).

## Top-level objects

| TLO | Index | Gives | What |
|---|---|---|---|
| `Me` | | `character` | the player; NULL before the player is in a zone |
| `Target` | | `target` | the current target |
| `Spawn` | id, or a [search](#spawn-searches) | `spawn` | the spawn with that id, or the nearest that matches |
| `SpawnCount` | a search | int | how many spawns match (0 when not connected) |
| `NearestSpawn` | `n`, `n,search` or `search` | `spawn` | the nth nearest that matches (1 the nearest) |
| `Pet` | | `pet` | the player's pet: the one the pet window shows, else the first pet the player owns |
| `Debuff` | none, or `pet` | `debuff` | the disease, poison, curse and corruption counters on the player, or on the player's pet (NULL without one); below |
| `Group` | | `group` | the player's group; NULL when not grouped |
| `Raid` | | `raid` | the player's raid (always there: `Members` is 0 outside a raid; its plain value is NULL) |
| `Merchant` | | `merchant` | the merchant open (always there: `Open` says whether one is) |
| `DoorTarget` | | `switch` | the door `/doortarget` picked; NULL for none (the zone's doors going clear it) |
| `ItemTarget` | | `grounditem` | the ground item `/itemtarget` picked; NULL for none (the zone's ground objects going clear it) |
| `GroundItemCount` | | `int` | how many ground items (pickups) are in the zone |
| `Mercenary` | | `mercenary` | the player's mercenary (always there: its plain value is its state, `NONE` without one) |
| `Corpse` | | `corpse` | the corpse the loot window has open (always there: `Open` says whether one is) |
| `Zone` | | `zone` | the current zone |
| `Spell` | id or exact name | `spell` | a spell from the spell file |
| `Cursor` | | `item` | the item on the cursor |
| `InvSlot` | MQ's slot number or name | `invslot` | a slot: 0..33 the player's (`pack1`..`pack10`, `cursor` and the worn slots' names), 262.. the slots in the packs (ten a pack), 2000.. the bank (`bank1`..), 2032.. the slots in its bags, 2500.. the shared bank (`sharedbank1`..), 2532.. the slots in its bags; an unknown name is 0 |
| `FindItem` | name, `=exact name`, or item id | `item` | the first carried item whose name contains the text, or with that id: the cursor first, then worn and general slots, with bags' contents and the augments in any of them |
| `FindItemCount` | name, `=exact name`, or item id | int | how many such items are carried, augments in other items included, stacks counted |
| `FindItemBank` | name, `=exact name`, or item id | `item` | the first such item in the bank, then the shared bank, with bags' contents and augments (known with no banker open) |
| `FindItemBankCount` | name, `=exact name`, or item id | int | how many such items are banked there, augments in other items included, stacks counted |
| `AltAbility` | name, or ability (group) id | `altability` | any AA the AA table holds, owned or not (`Me.AltAbility`: only the player's). By name, the player's own rank when they have one, else its first rank; by id, its first rank |
| `Window` | window name | `window` | a window, to ask whether it is open |
| `Plugin` | plugin name | `plugin` | a compiled plugin, to ask whether it is loaded |
| `EverQuest` | | `everquest` | the game state and server name |
| `MacroQuest` | | `macroquest` | inherits `EverQuest` and shares `Build` (4), `BuildName` (`Emu`), `BuildDate`, `Version` and `Path[config]` / `Path[resources]` with `Hailstone` |
| `Hailstone` | | `hailstone` | client information. `NativeNameplateManager` is true on builds with the built-in manager |
| `Time` | | `time` | the computer's local time. The value and its members return nil if the system cannot convert the timestamp. |
| `GameTime` | | `gametime` | Norrath's time of day; NULL before the server sent it |
| `Heading` | degrees | `heading` | a heading made from a number (wrapped to 0..360) |
| `LineOfSight` | `y,x,z:y,x,z` | bool | line of sight between two points through the zone's collision (below) |
| `Navigation`, `Nav` | | `navigation` | the client's navigation (docs/navigation.md); MQ2Nav registers both names |
| `Stick` | | `stick` | `/stick`'s state (docs/navigation.md) |
| `MoveTo` | | `moveto` | `/moveto`'s state (docs/navigation.md) |
| `MoveUtils` | | `moveutils` | whether a `/moveto` or `/stick` walk is stuck (docs/navigation.md) |
| `AdvPath` | | `advpath` | `/afollow`'s state (docs/navigation.md) |
| `CursorAttachment` | | `cursorattachment` | what the mouse carries (MQ's): `Type` (`ITEM`, `MONEY`, `MEMORIZE_SPELL` for a spell from the book, and for a hot button `SPELL_GEM`, `INVSLOT`, `SOCIAL`, `MENU_BUTTON`, `ABILITY`, `COMBAT`, `SKILL`, `MELEE_ABILITY`, `PET_COMMAND`, `LEADERSHIP_ABILITY`, `ITEM_LINK`, `KRONO_SLOT`), `Index` (the book slot or the button's value; -1 for an item link, an item or money), `ItemID`, `Quantity` (a stack's count, money's count), `ButtonText`, `Item` (the held item, a slot's or a link's), `Spell` (a gem's or the book slot's), `IconID` (-1, as MQ's for RoF2). Every member is NULL with nothing on the mouse; its plain value is the type's name. `${Cursor}` is only the held item |
| `Skill` | n (1-based) or name | `skill` | a skill of the skill table: `Name`, `ID` (0-based), `ReuseTime` (ms), `AltTimer` (its combat type), `Activated`, `MinLevel[class]` (the player's class without one; a number, name or three-letter code), `SkillCap` (at the player's level and class, with items, AAs and buffs), `Auto` (FALSE: RoF2 has no auto skills list); its plain value is the name. Names are the game's (eqstr) |
| `Lua` | | `lua` | the client's Lua scripts (MQ2Lua's TLO): `Script[name]` a script the client holds (`Name`, `Status` `RUNNING` / `PAUSED` / `EXITED` / `ERROR`, `Arguments` comma-joined, `ReturnCount` 0), `Dir` / `Dir[lua]` and `Dir[modules]` the folders. Scripts have no process ids and an ended script is not kept for its return values, so `Script[pid]`, a bare `Script`, `PID`, `PIDs`, `StartTime`, `EndTime` and `Return` are NULL |
| `Int` | number | int | the number cut toward zero; NULL for NaN, infinity or a number beyond 64 bits |
| `Float` | number | float | the number |
| `Bool` | text | bool | false for empty, `false`, `null` or `0`; true otherwise |
| `String` | text | string | the text |
| `Select` | `x,a,b,c,...` | int | the 1-based position of `x` among the rest (not case sensitive), 0 when absent |
| `If` | `cond,whentrue,whenfalse` (or `~` as the separator when there are exactly two) | string | the text of one branch; NULL when the condition does not calculate |
| `Math` | | `math` | MQ's Math (below); `${Math}` alone is NULL |
| `Range` | | `range` | `Between[a,b:n]` (a ≤ n ≤ b) and `Inside[a,b:n]` (a < n < b) |

`LineOfSight` is NULL before the zone's collision is loaded, and for a coordinate that is not a finite number below
1 000 000 in size.

A compiled plugin can add TLOs (`AddTopLevelObject`). It cannot replace one that exists. Hailstone omits
`Ground`, `Macro` and third-party MQ plugin roots unless explicitly supported. `Navigation` and `Stick` are built in.
`Spell.StacksWithDiscs` returns NULL because its RoF2 data source is unconfirmed. The
[open compatibility list](unknowns.md#scripts-macroquests-tlos) also covers `Spell.WillLandPet`, AA ranks,
item spell selection and container fields, `Group.MarkNpc`, `Group.MasterLooter`, `Merchant.ItemsReceived`,
skill names, string comparisons and numeric edge cases. A callable member need not match every MQ release.

## Data types

### spawn

The value of `Target`, `Spawn[...]`, `NearestSpawn[...]`, `Pet` and members that give a spawn. Its plain value is
the clean name.

| Member | Gives | What |
|---|---|---|
| `ID` | int | spawn id |
| `Name` | string | the raw name (`a_rat01`) |
| `CleanName`, `DisplayName` | string | the name as shown (`a rat`) |
| `Surname`, `Title`, `Suffix` | string | |
| `Level` | int | |
| `Class` | `class` | |
| `Race` | `race` | |
| `Gender` | string | `male`, `female` or `neuter` |
| `Type` | string | `PC`, `NPC`, `Pet`, `Mercenary` or `Corpse` |
| `Deity` | `deity` | |
| `BodyType` | int | the spawn record's first property (11: untargetable) |
| `LocYXZ`, `MQLoc` / `EQLoc` | string | the position as `y, x, z` / `x, y, z`, two decimals |
| `PlayerState` | int | the spawn's player state bits |
| `FindBuff[search]` | `buff` | the first of its known buffs the [buff search](#buff-searches) matches (MQ gives a cachedbuff) |
| `DoTarget`, `DoFace` | bool | methods: run `/target id N`, `/face id N` |
| `Guild` | string | the guild's name from the server's guild list; NULL for no guild and for a guild the client has no name for |
| `PctHPs` | int | health percent |
| `CurrentHPs`, `MaxHPs` | int | for others the server sends only a percent, so these are the percent and 100 (`Me` has real values) |
| `PctMana`, `PctEndurance` | int | known only for group members; NULL otherwise |
| `X`, `Y`, `Z` | float | MQ's (the server's) coordinates |
| `Loc` | string | `"Y, X, Z"` with two decimals |
| `LocYX` | string | `"Y, X"` rounded |
| `Heading` | `heading` | the direction it faces |
| `HeadingTo` | `heading` | the direction from the player to it |
| `Distance` | float | distance from the player, ignoring height |
| `Distance3D` | float | distance from the player |
| `DistanceZ` | float | height difference from the player |
| `MaxRangeTo` | float | its melee radius, at least 14 |
| `Height` | float | its avatar height, as in MacroQuest: how far its position is above its feet, about half as tall as it is |
| `Moving` | bool | |
| `FeetWet` | bool | the feet are in water or another liquid |
| `Levitating` | bool | levitating (MacroQuest's: not flying, nor levitating while running) |
| `StandState` | int | 100 standing, 110 sitting, 111 ducking, 115 feigning |
| `Sitting`, `Standing`, `Ducking`, `Feigning` | bool | |
| `Dead` | bool | a corpse |
| `Targetable` | bool | its Targetable flag alone, as in MQ. The `targetable` search word also checks `BodyType` |
| `Named` | bool | MQ's test: an NPC whose name is not "a ..." or "an ..." and starts with a capital or `#` |
| `ConColor` | string | `GREY`, `GREEN`, `LIGHT BLUE`, `BLUE`, `WHITE`, `YELLOW` or `RED` |
| `Casting` | `spell` | the spell it is casting; NULL when it is not casting |
| `LineOfSight` | bool | the player's eyes to it through the zone's collision, the check the client's own abilities make; NULL before collision is loaded |
| `AFK`, `LFG`, `Linkdead`, `GM`, `Anonymous`, `Roleplaying`, `Trader`, `Buyer`, `Mercenary` | bool | |
| `Master`, `Owner` | `spawn` | a pet's owner |
| `Pet` | `spawn` | its pet (for the player, the pet the pet window shows) |
| `xtarget` | bool | on the player's extended target list |
| `BuffsPopulated` | bool | its buffs are known: always for the player, and for the target once the server sent OP_TargetBuffs |
| `BuffCount` | int | |
| `Buff[n\|name]` | `buff` | the nth buff, or one by name (exact first, else a part of it; `=name` exact only). With no index, the count |
| `MyBuff[n\|name]` | `buff` | the same, counting only buffs the player cast: by the caster's spawn id when known, otherwise by the caster's name (ignoring case) as the target and pet buff windows give it; a buff with no caster is not the player's |
| `BuffDuration[n\|name]`, `MyBuffDuration[n\|name]` | `timestamp` | time left on that buff |
| `Mezzed`, `Charmed`, `Feared`, `Rooted`, `Snared`, `Slowed`, `Silenced`, `Poisoned`, `Diseased`, `Cursed`, `Corrupted` | `buff` | the buff that puts it in that state; NULL when none does (below) |
| `Aggressive` | bool | its PlayerState has 4 or 8, as MQ tests it |
| `Primary`, `Secondary` | int | the model number of what it holds in the primary and secondary hand |
| `Equipment[slot]` | int | the model number worn in a slot, 0 when bare: `head`, `chest`, `arms`, `wrists`, `hands`, `legs`, `feet`, `primary`, `offhand`, or 0..8; NULL for another slot |
| `Body` | `body` | its body type, by name (`Humanoid`, `Undead`, ...) |
| `Mount` | `spawn` | the mount it rides; NULL when none |

A spawn's buffs are the player's own, or the target's as OP_TargetBuffs gave them. Stock EQEmu sends those only to
GMs, players with the Inspect Buffs AA or leadership, or when its `AlwaysSendTargetsBuffs` rule is on. Check
`BuffsPopulated` first. The states use the buff's spell effects (EQEmu's spdat.h): `Mezzed` SPA 31, `Charmed` 22,
`Feared` 23, `Rooted` 99, `Snared` SPA 3 with a negative value, `Slowed` SPA 11 below 100%, `Silenced` 96. `Poisoned`,
`Diseased`, `Cursed` and `Corrupted` are a buff with poison (SPA 36), disease (35), curse (116) or corruption (369)
counters.

### character

The value of `Me`. It has every `spawn` member, and these replace or add to them. Its plain value is the
character's name.

| Member | Gives | What |
|---|---|---|
| `Name`, `Level`, `Class`, `Race`, `Deity` | | from the player's profile (`Deity` a `deity`) |
| `GuildID` | int | the player's guild id; -1 for none (`Guild` gives the name) |
| `PctHPs`, `CurrentHPs`, `MaxHPs` | int | real values, the items' HP included (as the windows show them) |
| `PctMana`, `CurrentMana`, `MaxMana` | int | |
| `PctEndurance`, `CurrentEndurance`, `MaxEndurance` | int | |
| `Endurance` | int | MQ's old name for `CurrentEndurance` |
| `Exp`, `AAExp` | int | the raw values (0..330) |
| `PctExp`, `PctAAExp` | float | percent of the level or AA point |
| `AAPoints`, `AAPointsSpent` | int | |
| `AAPointsTotal` | int | the two summed |
| `AAPointsAssigned` | int | the first of the profile's assigned AA points |
| `AltAbility[name\|group]` | `altability` | an AA the player owns, by its name or its ability (group) id |
| `PctAggro`, `SecondaryPctAggro` | int | the aggro meter's percentages for the player and for the secondary (below) |
| `TargetOfTarget` | `spawn` | the target's target; NULL for none |
| `Instance` | int | the zone instance the player is in (0 for none) |
| `Invulnerable` | `buff` | the buff that makes the player invulnerable (SPA 40); NULL when none does |
| `CurrentFavor`, `CareerFavor` | int | tribute favour |
| `TributeActive` | bool | the player's tribute is on |
| `TributeTimer` | `ticks` | the active time left, in whole ticks of 6 s (as MQ's); while off, the full period the server last sent |
| `ActiveFavorCost` | int | the chosen benefits' cost per period (the benefit window's Active Cost). Also while tribute is off, where MQ gives NULL (a deliberate difference) |
| `SpellShieldBonus`, `SpellDamageBonus` | int | the items' spell shielding and spell damage. Spell shielding is the whole total, past RoF2's cap of 35 (which MQ applies, and the stats window shows), since a server may allow more |
| `PetBuff[n]` | `spell` | the spell in the pet's buff slot n |
| `PetBuff[name]` | int | the pet buff slot that holds that spell |
| `Buff[n\|name]` | `buff` | the nth long buff, or one by name; with no index, the count |
| `Song[n\|name]` | `buff` | the same for short buffs (songs) |
| `CountBuffs`, `CountSongs` | int | |
| `MaxBuffSlots` | int | the buff window's slots: RoF2's 42, whatever the character's level or AAs |
| `MaxSongSlots` | int | the song (short buff) window's slots: RoF2's 20 |
| `FreeBuffSlots` | int | `MaxBuffSlots` minus the long buffs |
| `Gem[n]` | `spell` | the spell in gem n |
| `Gem[name]` | int | the gem that holds that spell |
| `NumGems` | int | how many gems the player can use |
| `Book[n]` | `spell` | the spell in book slot n |
| `Book[name]` | int | the book slot that holds that spell |
| `SpellReady[n\|name]` | bool | the gem has a spell, it is ready and the player is not casting |
| `GemTimer[n\|name]` | `timestamp` | time left before the gem's spell may be cast: the longer of the gem's recast and the spell's linked timer; NULL for an empty gem |
| `Casting` | `spell` | the spell being cast |
| `CastTimeLeft` | `timestamp` | time left on the cast bar; 0 when not casting |
| `Combat` | bool | auto attack is on |
| `AutoFire` | bool | ranged auto attack is on |
| `ActiveDisc` | `spell` | the discipline running (the discipline buff slot); NULL when none |
| `CombatState` | string | `COMBAT`, `RESTING` or `ACTIVE` |
| `Sitting`, `Standing`, `Ducking`, `Feigning`, `Dead`, `Moving` | bool | |
| `Stunned`, `Invis`, `Sneaking` | bool | |
| `Hunger`, `Thirst` | int | |
| `Platinum`, `Gold`, `Silver`, `Copper` | int | carried coin |
| `Cash` | int | all carried coin, in copper |
| `Grouped` | bool | |
| `GroupSize` | int | the player included |
| `XTarget[n]` | `xtarget` | the spawn in extended target slot n; with no index, how many slots hold a spawn |
| `XTargetSlots` | int | the extended target list's slots |
| `ItemReady[name\|id]` | bool | the carried item `FindItem` finds (by id, `=exact name` or part of it; an augment too) has a click effect that is ready |
| `Inventory[slot]` | `item` | the item in a slot, by [name or number](#inventory-slots) |
| `Bank[n]` | `item` | the item in bank slot n (1-based) within the slots the account has; 25 and 26 the shared bank's. The bank need not be open |
| `SharedBank[n]` | `item` | the item in shared bank slot n (1 or 2) |
| `PlatinumBank`, `GoldBank`, `SilverBank`, `CopperBank` | int | the bank's coin |
| `PlatinumShared` | int | the shared bank's platinum |
| `CashBank` | int | the bank's coin, in copper |
| `FreeInventory` | int | empty general slots plus empty bag slots |
| `Pet` | `pet` | as the `Pet` TLO |
| `Aura[n\|name]` | `auratype` | the player's nth aura (1-based), or the first whose name starts with `name` (any case); no index is the first. NULL while the player has none |
| `Bandolier[name\|n]` | `bandolier` | a bandolier set by its name (any case) or number (1..20, clamped); NULL for a name no set has |
| `AbilityReady[name\|number]` | bool | a skill's reuse timer has run out |
| `CombatAbilityReady[name]` | bool | the same for a combat ability (a discipline); the name works without its "Rk. II" |
| `AltAbilityReady[name\|group]` | bool | the same for an activated AA |
| `Ability[name\|number]` | bool | the player has that skill (one the Ability Book lists) |
| `CombatAbility[n]` | `spell` | the player's nth combat ability |
| `CombatAbility[name]` | int | that combat ability's number |
| `AbilityTimer`, `CombatAbilityTimer`, `AltAbilityTimer` | `timestamp` | time left before it is ready |
| `HaveExpansion[n\|name]` | bool | the character's expansion flags (the profile's, as the server sets them): n 1..19 (Kunark .. Rain of Fear) or MQ's full name (`The Ruins of Kunark`, any case); FALSE past them |
| `Haste` | int | the melee haste total of items, AAs and buffs (TotalEffect of SPA 11) |
| `AbilityTimerTotal[skill]` | `timestamp` | the skill's whole reuse time; 0 for no such ability |
| `Skill[n\|name]` | int | the skill with the player's modifiers (GetAdjustedSkill); 0 for one the profile holds at 0; n is 1-based, a name the game's (eqstr) |
| `FindBuff[search]` | `buff` | the player's first buff slot the [buff search](#buff-searches) matches (empty slots included, as MQ's) |
| `BlockedBuff[n\|name]`, `BlockedPetBuff[...]` | `spell` | the blocked buff list's nth spell (1-based; below 1 is the first), or the first whose name starts with the text |
| `GroupAssistTarget`, `RaidAssistTarget[1..3]`, `GroupMarkNPC[1..3]`, `RaidMarkNPC[1..3]` | `spawn` | the main assists' targets and the marked NPCs |
| `Stand`, `Sit`, `StopCast`, `Dismount` | bool | methods: run `/stand on`, `/sit on`, `/stopcast`, `/dismount` as the script's own commands (their permissions apply) |
| `STR`, `STA`, `CHA`, `DEX`, `INT`, `AGI`, `WIS`, `svMagic`, `svFire`, `svCold`, `svPoison`, `svDisease`, `svCorruption` | int | the stats and saves as the stats window has them (items and buffs, capped) |
| `svPrismatic`, `svChromatic` | int | the five classic saves' average and lowest |
| `BaseSTR` .. `BaseWIS` | int | the profile's base stats |
| `HPBonus`, `ManaBonus`, `EnduranceBonus`, `AttackBonus`, `HPRegenBonus`, `ManaRegenBonus`, `EnduranceRegenBonus`, `HealAmountBonus`, `ClairvoyanceBonus`, `HeroicSTRBonus` .. `HeroicCHABonus` | int | the items' totals (augments included) |
| `CombatEffectsBonus`, `ShieldingBonus`, `AvoidanceBonus`, `AccuracyBonus`, `StunResistBonus`, `StrikeThroughBonus`, `DoTShieldBonus`, `DamageShieldMitigationBonus`, `DamageShieldBonus` | int | the items' whole totals, past RoF2's caps (MQ applies them, as the stats window does), since the server decides the caps. MQ's RoF2 build always gives 0 for `DamageShieldBonus`; Hailstone gives the total |
| `AttackSpeed` | int | the items' haste as the client works it out (100 + %, 0 for none) |
| `CurrentWeight` | int | |
| `HPRegen`, `ManaRegen`, `EnduranceRegen` | int | regeneration a tick with items and buffs, out of combat (the client's own rules) |
| `MaxLevel` | int | the highest level the character may reach |
| `AirSupply`, `MaxAirSupply`, `PctAirSupply` | int | the air left under water |
| `Drunk` | int | drunkenness (0..200) |
| `TotalCounters`, `CountersPoison`, `CountersDisease`, `CountersCurse`, `CountersCorruption` | int | the counters on the player's detrimental buffs |
| `CursorPlatinum`, `CursorGold`, `CursorSilver`, `CursorCopper` | int | money held on the cursor |
| `InInstance` | bool | the zone is an instance |
| `Spawn` | `spawn` | the player's spawn |
| `SPA[n]` | int | effect n's total over items, AAs and buffs |
| `ExpansionFlags` | int | the profile's expansion bits |
| `AmIGroupLeader` | bool | |
| `AggroLock`, `SecondaryAggroPlayer` | `spawn` | the aggro meter's locked target and its secondary |
| `ZoneBound` | `zone` | the bind point's zone; NULL with none |
| `ZoneBoundX`, `ZoneBoundY`, `ZoneBoundZ` | float | the bind point |
| `Language[n]` | string | language n's name (1..27) |
| `Language[name]` | int | that language's number (MQ's names; Hadal, 27, is NULL as in MQ) |
| `LanguageSkill[n\|name]` | int | the player's skill in it |
| `AltCurrency[n]` | int | the alternate currency of that number; 0 for one the server has not sent |
| `Doubloons`, `Orux`, `Phosphenes`, `Phosphites`, `Faycites`, `Chronobines`, `SilverTokens`, `GoldTokens`, `McKenzie`, `Bayle`, `Reclamation`, `Brellium`, `Motes`, `RebellionChits`, `DiamondCoins`, `BronzeFiats`, `Voucher`, `VeliumShards`, `CrystallizedFear`, `ShadowStones`, `DreadStones`, `MarksOfValor`, `MedalsOfHeroism`, `Commemoratives`, `Fists`, `Nobles`, `EnergyCrystals`, `PiecesofEight` | int | MQ's named alternate currencies (its numbers 10..37) |
| `RadiantCrystals`, `EbonCrystals`, `LDoNPoints` | int | from the profile |
| `Crippled`, `Maloed`, `Tashed`, `Hasted`, `Beneficial`, `DSed`, `RevDSed`, `Aego`, `Skin`, `Focus`, `Regen`, `Symbol`, `Clarity`, `Pred`, `Strength`, `Brells`, `SV`, `SE`, `HybridHP`, `Growth`, `Shining`, `Dotted` | `buff` | the player's first buff that is one (MQ's tests by category, subcategory, class and effect); NULL with none |

"Ready" means only that the reuse timer has run out. Checking endurance and mana is up to the script. Ability names
are matched as the Ability Book shows them.

The aggro meter's percentages (`PctAggro` here and on `target`, `xtarget` and `groupmember`) are the server's
(EQEmu's `Character:EnableAggroMeter` rule): 0 until it sends them.

### buff

A buff slot. It has every `spell` member (the buff's spell), and these. Its plain value is the spell's name.

| Member | Gives | What |
|---|---|---|
| `ID` | int | the slot in its window, 1-based (a song's counted in the song window, as MQ's); the spell's id is `Spell.ID` |
| `Spell` | `spell` | |
| `Level` | int | the caster's level |
| `Caster` | string | the caster's name |
| `Counters`, `HitCount` | int | the hits or counters left |
| `Mod` | float | the modifier |
| `Duration`, `Dur` | `timestamp` | time left; NULL for a permanent buff |
| `Remove` | bool | method: clicks off one of the player's own buffs (the 'actions' permission); NULL for a target's or pet's buff |

`Spawn.BuffDuration` and `MyBuffDuration` are NULL for a permanent buff as well.

### spell

The value of `Spell[...]`, `Me.Gem[n]`, `Me.Casting` and the like. Its plain value is the name.

| Member | Gives | What |
|---|---|---|
| `ID`, `Name` | | |
| `Level` | int | the level the player's class gets it, as the spell book shows it (a server plugin's answer on a multiclass server); NULL when the class cannot use it |
| `Mana` | int | |
| `Range`, `AERange` | float | |
| `CastTime`, `RecastTime`, `RecoveryTime` | `timestamp` | the cast time, the gem's recast and the recovery after the cast, in milliseconds (as MQ's; `.TotalSeconds` for seconds) |
| `MyCastTime` | `timestamp` | the cast time (not adjusted for focus) |
| `Duration` | `ticks` | the duration at the player's level, in ticks of 6 s |
| `DurationWindow` | int | 1 for a short buff (song window), else 0 |
| `MyRange` | float | the range with the player's range focus |
| `EnduranceCost` | int | |
| `Base[n]` | int | effect n's base value (1..12) |
| `Dispellable` | bool | |
| `Description` | string | the spell's description (dbstr type 6); NULL for none |
| `Subcategory` | string | its subcategory's name (dbstr type 5), `Unknown` for none; `SubcategoryID` the number |
| `SlowPct` | int | how much its first attack-speed effect below 100% slows, at the player's level; 0 for none |
| `WillLand` | int | the buff slot + 1 the client's own stacking rules (FindAffectSlot) give it cast on the player; 0 when it would not land |
| `StacksWith[name]` | bool | it would land over a buff of that spell alone (MQ's WillStackWith) |
| `StacksTarget` | bool | it is not too powerful for the target and stacks with each buff the target is known to have |
| `WillLandPet` | int | 0 when one of the pet's buffs would block it, else the first empty pet buff slot + 1 |
| `CounterType` | string | `Disease`, `Poison`, `Curse` or `Corruption`: the last counter effect it has; `None` |
| `CounterNumber` | int | the first counter effect's base (the counters it starts with); 0 for none |
| `TargetType` | string | `Single`, `Self`, `Group v1`, `PB AE`, `Targeted AE`, `Line of Sight`, ... |
| `SpellType` | string | `Beneficial` or `Detrimental` |
| `Beneficial` | bool | |
| `ResistType` | string | `Magic`, `Fire`, `Cold`, `Poison`, `Disease`, `Chromatic`, `Prismatic`, `Physical`, `Corruption` or `Unresistable` |
| `ResistAdj`, `Skill`, `SpellIcon`, `GemIcon` | int | raw spell file values |
| `Category` | string | its category's name (dbstr type 5), `Unknown` for none; `CategoryID` the number |
| `SpellGroup`, `SubSpellGroup` | int | raw spell file values |
| `Rank` | int | the record's rank (its 1 / 5 / 10 read as 1 / 2 / 3), else the rank the name ends in (` II` .. ` XXX`, `.II`, `.III`); 0 for none |
| `BaseName` | string | the name without its rank, cut three characters before its last `.` when the rank is above 1 (MQ's TruncateSpellRankName) |
| `RankName` | `spell` | the rank of this spell the player has: an AA whose name starts with it and casts a spell of its group, category and subcategory; a combat ability the window lists of its group whose name starts with it; the spell book's (this spell, or its non-zero group with a name starting with it); else this spell. An AA's rank is the one the `AltAbility` TLO takes |
| `NumEffects` | int | 12 |
| `HasSPA[n]` | bool | it has that effect in a slot; NULL without a number |
| `Attrib[n]`, `Base2[n]`, `Max[n]`, `Calc[n]` | int | effect slot n's effect, second base, maximum and formula (1..12; 0 past them; NULL without one or below 1) |
| `Trigger[n]` | `spell` | the spell slot n triggers (SPA 469 / 470: the highest rank of that spell group in the book; 374 / 340: that spell); with no trigger effect or no slot, its `AutoCast` spell; NULL when neither |
| `AutoCast` | int | the spell it casts on itself after landing (the record's recourse link) |
| `Extra` | string | the record's third text field (a summoned pet's or a teleport zone's name) |
| `ReagentID[n]`, `ReagentCount[n]`, `NoExpendReagentID[n]` | int | its reagents, 1..4 |
| `Stacks[ticks]`, `NewStacks[ticks]` | bool | it would land on the player; with a number, only over a buff with fewer ticks left (and never for a spell without a duration) |
| `WillStack[name]`, `NewStacksWith[name]` | bool | MQ's other names for `StacksWith` |
| `StacksSpawn[id\|name]` | bool | as `StacksTarget`, for that spawn |
| `EQSpellDuration` | `ticks` | MQ's other name for `Duration` |
| `DurationValue1` | int | the record's duration cap (ticks) |
| `HastePct` | int | how much its first attack-speed effect above 100% hastes, at the player's level; 0 for none |
| `CastByMe`, `CastByOther`, `CastOnYou`, `CastOnAnother`, `WearOff` | string | the spell's messages; MQ's words for an unknown spell when it has none |
| `RecastTimerID` | int | its linked timer (0 for none) |
| `MinCasterLevel` | int | the lowest level any class gets it; 1 when no player class does |
| `MaxLevel` | int | the first effect's maximum (MQ's name) |
| `PushBack` | float | |
| `Location`, `TimeOfDay` | int | where and when it may be cast (raw spell file values) |
| `IsSkill`, `Deletable` | bool | |
| `IsSwarmSpell` | bool | it summons swarm pets (SPA 152 or 300) |
| `PreventsRegen` | bool | detrimental and not marked to let fast regeneration run |
| `BookIcon` | int | MQ's other name for `SpellIcon` |
| `CategoryID` | int | its category's number |
| `StacksPet[ticks]` | bool | none of the pet's buffs blocks it, a blocking buff counting only when its duration is permanent or, with a number, it has more ticks left; TRUE without a pet |

The stacking and stats reads (`WillLand`, `StacksWith`, `StacksTarget`, `WillLandPet`, `Duration`, `MyRange`, and `Me.SpellShieldBonus` / `SpellDamageBonus`) work out the player's character once and share it until the client's state may have changed: the next frame, a packet the client sends, or a buff it drops itself. A script that asks them over each of a target's buffs in one frame pays for one build.

### item

An item in a slot. Its plain value is the item's name.

| Member | Gives | What |
|---|---|---|
| `ID`, `Name`, `Icon` | | |
| `Lore` | bool | |
| `NoDrop`, `NoRent` | bool | |
| `Stack` | int | how many are in the stack |
| `Stackable` | bool | |
| `StackSize` | int | the largest stack |
| `Charges` | int | -1 for unlimited |
| `TimerReady` | int | seconds left on its click reuse (the later of its own timer and its recast type's), 0 when ready; NULL for an item without a click effect |
| `Weight` | float | |
| `Value` | int | in copper |
| `Type` | string | `Container`, `1H Slashing`, `Armor`, `Food`, `Scroll`, `Augmentation`, ... |
| `Container` | int | a bag's slot count; 0 for an item that is not a bag |
| `Items` | int | how many items a bag holds |
| `Item[n]` | `item` | the item in bag slot n (1-based); only for a bag in a top-level slot |
| `ItemSlot` | int | the [slot](#inventory-slots) it is in |
| `ItemSlot2` | int | its place in the bag (0-based); -1 when it is not in a bag |
| `NoTrade` | bool | |
| `Tradeskills` | bool | |
| `Clicky`, `Proc`, `Worn`, `Focus`, `Scroll`, `Focus2` | `itemspell` | its click, proc, worn, focus, scroll and sixth (bard) effect blocks; `Mount`, `Illusion`, `Familiar` and `Blessing` are the click block, as in MQ's RoF2 build |
| `CastTime` | `timestamp` | its click effect's cast time (milliseconds); NULL without a click effect |
| `Spell` | `spell` | the spell of its first effect of click, scroll, proc, focus and worn, in that order (MQ's); NULL without one |
| `EffectType` | string | `Spell Scroll`, `Click Worn`, `Click Inventory`, `Click Unknown`, `Worn` or `Combat` (the first it has) |
| `Timer` | `ticks` | ticks left on its click effect's reuse (rounded up), 0 when ready; NULL without a click effect |
| `StackCount` | int | how many of this item the general slots and their bags hold; 0 for an item that does not stack |
| `FreeStack` | int | how many more the stacks of this item there could hold |
| `WornSlot[n]` | int | the nth slot it may be worn in |
| `WornSlot[name]` | bool | it may be worn in that slot |
| `ItemLink` | string | its item link's text; `ItemLink[CLICKABLE]` with the link marks, for a chat line |
| `Augs` | int | its visible augment sockets |
| `AugSlot[n]` | `augtype` | augment socket n (1..6) of a common item |
| `AC`, `HP`, `Mana`, `Endurance`, `STR` .. `WIS`, `svCold` .. `svCorruption`, `HPRegen`, `ManaRegen`, `EnduranceRegen`, `Attack`, `Haste`, `Range`, `AugType`, `AugRestrictions`, `Purity`, `HeroicSTR` .. `HeroicCHA`, `HealAmount`, `SpellDamage`, `Clairvoyance` | int | the item's own stats (augments not added); 0 for a container or a book, as MQ's |
| `Damage`, `ItemDelay`, `Size`, `Tribute` | int | |
| `Attuneable` (`Attunable`), `Quest`, `Collectible`, `NoDestroy`, `Expendable`, `Heirloom`, `Prestige` | bool | |
| `Magic` | bool | a common item marked magic |
| `HeroicSvMagic` .. `HeroicSvCorruption`, `Accuracy`, `Avoidance`, `SpellShield`, `DamShield`, `Shielding`, `StrikeThrough`, `StunResist`, `CombatEffects`, `DoTShielding`, `DamageShieldMitigation`, `RequiredLevel`, `RecommendedLevel`, `SizeCapacity`, `SkillModValue`, `SkillModMax` | int | the item's own, for any item |
| `AugSlot1` .. `AugSlot6` | int | the augment socket's type; 0 for anything but a common item |
| `InstrumentMod` | float | the bard modifier |
| `IDFile`, `IDFile2` | string | the model texts (`IT63`) |
| `WornSlots`, `Classes`, `Races`, `Deities` | int | how many it allows |
| `Class[n\|name]`, `Race[n\|name]`, `Deity[n\|name]` | `class`, `race`, `deity` | the nth it allows (1-based), or the one of that name (a class's three-letter code too) |
| `FirstFreeSlot` | int | a bag's first empty place (0-based); -1 when full or not a bag |
| `SlotsUsedByItem[name]` | int | a bag's places holding an item of that name (`=name` exact) |
| `ContentSize` | int | a bag's places |
| `SellPrice` | int | what the open merchant pays for it; NULL with none open |
| `BuyPrice`, `MerchQuantity` | int | the open merchant's price and count for its own stock; NULL otherwise |

`Delay`, `Light`, `BaneDMG`, `DMGBonus`, `Summoned`, `Artifact`, `Combinable`, `LoreText` and `Level` are NULL, as in MQ's RoF2 build (it lists them but answers none).

### itemspell

One of an item's spell blocks (`Item.Clicky`, `Item.Proc`, ...). Its plain value is the spell's name; NULL for an empty block, whose numbers are still read (0).

| Member | Gives | What |
|---|---|---|
| `SpellID` | int | |
| `Spell` | `spell` | |
| `RequiredLevel`, `EffectType`, `EffectiveCasterLevel`, `MaxCharges`, `CastTime`, `TimerID`, `RecastType`, `ProcRate` | int | the block's numbers (`CastTime` in milliseconds, `TimerID` the recast in seconds) |
| `OverrideName` (`OtherName`), `OtherID` | | the name the block carries and its number |

Hailstone: any other member is the spell's (`Clicky.Name`, `Clicky.ID`).

### group and groupmember

`Group` is NULL when the player is not grouped. Its plain value is the number of other members.

| `group` member | Gives | What |
|---|---|---|
| `Members` | int | members besides the player |
| `GroupSize` | int | the player included |
| `Member[n]` | `groupmember` | member n; 0 is the player |
| `Member[name]` | `groupmember` | the member of that name (any case); `.Index` gives its number |
| `Leader`, `MainTank`, `MainAssist`, `Puller` | `groupmember` | the member with that role |
| `MarkNpc` | `groupmember` | the member the leader delegated Mark NPC to |
| `MasterLooter` | `groupmember` | always NULL: RoF2's group has no master looter |

A `groupmember` has every `spawn` member (of its spawn when it is in the zone), and these. Its plain value is the
name.

| `groupmember` member | Gives | What |
|---|---|---|
| `Name` | string | |
| `Index` | int | its place in the group, 0 the player |
| `Spawn` | `spawn` | NULL when it is not in this zone |
| `Level` | int | also known when it is in another zone |
| `Leader`, `MainTank`, `MainAssist`, `Puller` | bool | |
| `MarkNpc` | bool | the leader delegated Mark NPC to it |
| `MasterLooter` | bool | always FALSE (RoF2 has none) |
| `Mercenary`, `Offline` | bool | |
| `Present` | bool | its spawn is in this zone (the player always) |
| `OtherZone` | bool | online but not in this zone |
| `PctAggro` | int | its aggro meter percentage |

| More `group` members | Gives | What |
|---|---|---|
| `Present` | int | the members besides the player whose spawn is in this zone |
| `Injured[pct]` | int | the members in the zone (the player too) with health above 0 and below the percent |
| `LowMana[pct]` | int | the same for mana (the others' as the group's mana updates give it) |
| `AnyoneMissing` | bool | a member besides the player is offline, out of the zone, or only a corpse here |
| `MercenaryCount` | int | the mercenaries in the zone |
| `TankMercCount`, `HealerMercCount`, `MeleeMercCount`, `CasterMercCount` | int | the same for a warrior, cleric, rogue or wizard mercenary |
| `AvgHPs` | int | the player's and the other members' in the zone health percent, averaged (100 when they add up to 0). MQ's player term is whole-number (current / max) * 100, 0 below full health; here it is the player's percent |
| `Cleric` | `spawn` | the first member (the player first) who is a player cleric in the zone |
| `MouseOver` | `groupmember` | always NULL: the TLOs cannot see the mouse's place in the UI |

### pet

The player's pet (`Pet`, `Me.Pet`): a `spawn` whose buffs are the pet window's (OP_PetBuffWindow), whether or not it
is targeted. Its other members are the spawn's; its `BuffCount`, `Mezzed` and the like also use the pet window's buffs
while the server has not sent the pet's buffs as a target's.

| Member | Gives | What |
|---|---|---|
| `Buff[n]` | `buff` | the buff in pet window slot n (1-based); NULL for an empty slot |
| `Buff[name]` | int | the slot of the first buff whose name starts with the text |
| `BuffDuration[n\|name]` | `timestamp` | time left on that buff; NULL for none or a permanent one |
| `Target` | `spawn` | the spawn the pet is attacking; NULL when it has none |
| `Combat` | bool | TRUE while the pet has a target (`Target` is not NULL) |

### raid and raidmember

`Raid` is always there; outside a raid `Members` is 0 and the rest NULL.

| `raid` member | Gives | What |
|---|---|---|
| `Members` | int | members, the player included |
| `Member[n]` | `raidmember` | the nth member, in the raid list's order |
| `Member[name]` | `raidmember` | that member |
| `Leader`, `Target` | `raidmember` | the leader; the member the raid window has selected |
| `Locked` | bool | |
| `LootType` | int | 1 leader, 2 group leaders, 3 looters, 4 everyone |
| `TotalLevels`, `AverageLevel` | int, float | |
| `MainAssist[n\|name]` | `raidmember` | as MQ's emulator build: a number 1..3 (or a name that is no main assist) gives the first main assist in the list; a main assist's name that member; NULL past 1..3 |

A `raidmember` has every `spawn` member (of its spawn when it is in the zone), and these. Its plain value is the
name.

| `raidmember` member | Gives | What |
|---|---|---|
| `Name`, `Level` | | |
| `Class` | `class` | |
| `Group` | int | its raid group, 1..12; 0 ungrouped |
| `GroupLeader`, `RaidLeader` | bool | |
| `Looter` | bool | it may loot: the leader, the group leaders with loot type 2, the looters with type 3 |
| `Spawn` | `spawn` | NULL when it is not in this zone |

### corpse

`Corpse` is the corpse the loot window has open. It has every `spawn` member (the corpse's). Its plain value is
`TRUE` while one is open, else `FALSE`.

| Member | Gives | What |
|---|---|---|
| `Open` | bool | a corpse is open |
| `Items` | int | the items in the window |
| `Item[n]` | `item` | the item in loot window slot n (1-based) |
| `Item[name]` | `item` | the first whose name contains the text; `=name` exact |

### target and xtarget

`Target` is a `target` and `Me.XTarget[n]` an `xtarget`: each has every `spawn` member and the same plain value.

| Member | Gives | What |
|---|---|---|
| `target.PctAggro`, `target.SecondaryPctAggro` | int | the aggro meter's percentages for the player and for the secondary |
| `target.SecondaryAggroPlayer` | `spawn` | the secondary: the next on the hate list when the player has aggro, else the one that has it |
| `target.AggroHolder` | `spawn` | the target's current target (MQ's documented meaning), from the aggro meter while it is on the target: the player when its percent is exactly 100 and the secondary's is not, else the secondary (the NPC's target, sent at 100). A player past 100% whom the NPC has not turned to does not hold it. With both at 100 (equal hate) the target's target decides when the server sent it, else NULL; NULL too while the meter is elsewhere or silent. MQ's code gives the meter's secondary label, which names the next on the list while the player holds aggro |
| `xtarget.PctAggro` | int | the player's aggro percentage on that slot's spawn |
| `xtarget.TargetType` | string | the slot's role (`Auto Hater`, `Group Tank`, ...; `UNKNOWN` past them) |
| `target.Crippled` .. `target.Dotted` | `buff` | the shortcuts `character` has, over the target's known buffs (`Shining` without the melee guard effect, as MQ's) |

### altability

An AA the player owns. Its plain value is its ability (group) id.

| Member | Gives | What |
|---|---|---|
| `ID`, `GroupID` | int | the ability's id, all its ranks share it |
| `Name`, `Description` | string | dbstr types 1 and 4 |
| `Rank`, `MaxRank` | int | the rank owned, and the last |
| `ReuseTime` | int | seconds, before reductions |
| `Cost`, `MinLevel`, `Type` | int | |
| `Passive` | bool | it casts no spell |
| `Spell` | `spell` | the spell it casts |

### Small types

| Type | Plain value | Members |
|---|---|---|
| `class` | its name | `ID`, `Name`, `ShortName` (`WAR`, `CLR`, ...) |
| `race` | its name | `ID`, `Name` |
| `heading` | the compass point (`N`, `NNE`, ...) | `Degrees` (clockwise from north), `DegreesCCW`, `ShortName`, `Name` (`north by northeast`), `Clock` (1..12) |
| `merchant` | `TRUE` while one is open, else `FALSE` | `Open`, `ItemsReceived` (open and its stock has come), `Items`, `Item[n\|name]` (`item`; n in the list's order, `=name` exact), `Markup` (its sell rate); every `spawn` member of the merchant |
| `switch` | its id | `ID`, `Name`, `X`, `Y`, `Z`, `DefaultX`, `DefaultY`, `DefaultZ` (the server's coordinates), `Heading` and `HeadingTo` (`heading`), `Open`, `State`, `IsTargeted`, `Distance` (on the flat, less half its size), `Distance3D` |
| `grounditem` | its drop id | `ID`, `Name` (its model, as `IT63_ACTORDEF`: the server sends no item name), `X`, `Y`, `Z` (the server's coordinates), `Heading` and `HeadingTo` (`heading`), `IsTargeted`, `Distance` (on the flat), `Distance3D` |
| `mercenary` | its state: `NONE`, `ACTIVE`, `SUSPENDED` or `DEAD` | `State`, `StateID`, `Index` (1-based), `Name` (its spawn's name, else the state); every `spawn` member of its spawn |
| `invslot` | its number | `ID`, `Item` (`item`, NULL for an empty slot), `Pack` (the `invslot` of the bag it is in; 0 for none), `Slot` (its place in that bag, 0-based), `Name` (`chest`, `pack1`, `bank3` ...; NULL for a slot in a bag) |
| `ticks` | ticks (6 s) | a `timestamp` on the same time: every `timestamp` member |
| `body` | its name | `ID`, `Name` |
| `augtype` | the augment's name; NULL for an empty socket | `Name`, `Item` (`item`), `Empty`, `Slot`, `Type` (the socket's type), `Visible` |
| `timestamp` | milliseconds | `Raw` (ms), `TotalSeconds`, `TotalMinutes`, `Hours`, `Minutes` (0..59), `Seconds` (0..59), `Ticks` (6 s, rounded up), `TimeHMS` (`h:mm:ss`), `Time` (`m:ss`) |
| `zone` | its long name | `ID`, `Name`, `ShortName`: the current zone's as the server sent them; another's (`Me.ZoneBound`) from the client's zone table |
| `deity` | its name | `ID` (201..216, 396 agnostic), `Name`, `Team` (`good`, `neutral`, `evil` or `none`) |
| `everquest` | `EverQuest` | `GameState` (`INGAME`, `CHARSELECT` or `PRECHARSELECT`; `INGAME` throughout a zone change), `Server` (the server's name), `UIScale` (always 1.0), `Ping` (the connection's average round trip, ms, as `/netstats` shows it), `Foreground` (the game's window has the focus) |
| `window` | `TRUE` or `FALSE` | `Open`, `Name` |
| `plugin` | its name when loaded, else NULL | `IsLoaded`, `Name` |
| `debuff` | `Count` | `Count` (all four), `Poisoned`, `Diseased`, `Cursed`, `Corrupted`: counters, summed over every buff; `Silenced`: bool, a buff silences (SPA 96) |
| `time` | `hh:mm:ss` | `Hour`, `Minute`, `Second`, `Day`, `Month`, `Year`, `DayOfWeek` (1 Sunday), `Date` (`MM/DD/YYYY`), `Time24`, `SecondsSinceMidnight`, `Night` (before 6:00 or from 19:00) |
| `gametime` | `hh:mm` | `Hour`, `Minute`, `Day`, `Month`, `Year`, `Night`, `Time24` |
| `navigation` | `Active` | `Active`, `Paused`, `MeshLoaded`, `MeshComplete`, `TilesBuilt`, `TilesTotal`, `Destination`, `Remaining`, `PathExists[dest]`, `PathLength[dest]` (-1 for no path), `Velocity` (the player's speed, units a second); docs/navigation.md "The Navigation TLO" |
| `stick` | `ON` or `OFF` | `Active`, `Status` (`ON`, `PAUSED` or `OFF`), `Distance`, `StickTarget` (spawn id, 0 none), `StickTargetName`, `Stopped` (within the stick's distance), `Behind` (and at the spawn's back); docs/navigation.md |
| `auratype` | its name | `ID` (its number, 1-based), `Name`, `SpawnID` (the aura's spawn), `Find[text]` (where the text first appears in the name, 1-based, any case). `Remove` (a method: removes that aura; the 'actions' permission) |
| `bandolier` | its name | `Active` (each of its four items is the one worn in its slot, an empty one an empty slot), `Index` (1..20), `Name`, `Item[1..4]` (primary, secondary, range, ammo; clamped). A set without a name is NULL to every member. To switch sets: `/bandolier activate <name>` |
| `bandolieritem` | its name | `ID`, `IconID`, `Name` |
| `advpath` | `TRUE` | `Active`, `State` (1 following, 0 not), `Status` (0 off, 1 on, 2 paused), `Following`, `Paused`, `WaitingWarp`, `Waypoints`, `Length`, `Monitor` (spawn), `Playing` and `Recording` (FALSE); docs/navigation.md |
| `moveto` | `ON`, `PAUSED` or `OFF` | `Moving`, `Stopped` (the last `/moveto` arrived), `ArrivalDist`, `Broken` (always FALSE); docs/navigation.md |
| `moveutils` | `STICK`, `MOVETO` or `NONE` | `Stuck` (a `/moveto` or `/stick` walk has stalled), `Command` (as the text); docs/navigation.md |
| `math` | NULL | `Calc[expr]`, `Sqrt`, `Abs`, `Sin`, `Cos`, `Tan`, `Asin`, `Acos`, `Atan` (degrees), `Rand[max]` or `Rand[min,max]`, `Not`, `Hex`, `Dec[hex]`, `Clamp[n,min,max]`, `Distance[y,x,z:y,x,z]` (a missing point or coordinate is the player's) |

`Debuff` is the MQ2Debuffs plugin's TLO, which E3 reads. Only detrimental spells count: some beneficial buffs carry
a counter effect too. Each counter effect (SPA 35 disease, 36 poison, 116 curse,
369 corruption) with a positive base adds the counters left once the client knows them (as the buff window's
counter numbers), else the counters the spell starts with; a cure's own effect (a negative base) adds none. The
pet's buffs come from the pet window's list, which carries no counters left, so `Debuff[pet]` always counts the
starting counters. `Silenced` is TRUE while any of the buffs has SPA 96 (as `Me.Silenced`, which gives the buff).
Only these members are here; MQ2Debuffs' others are missing.

`Window[name]` says whether a window of that name is open. The names are the game's own window names, which
the UI packs use too (`InventoryWindow`, `LootWnd`, `BankWnd`, `GroupWindow`, ...). Where the window only shows what
the client already knows, the answer comes from the client's state, so it holds with no UI loaded (a headless
client):

- `CastingWindow` (casting), `SpellBookWnd`, `LootWnd`, `MerchantWnd`;
- `BigBankWnd` (a 24-slot bank) or `BankWnd` (16), `GuildBankWnd`;
- `TradeWnd` (with a player), `GiveWnd` (with an NPC);
- `ConfirmationDialogBox`, `LargeDialogWindow`, `TaskSelectWnd`, `RespawnWnd`, `ProgressionSelectionWnd`,
  `TaskTemplateSelectWnd`;
- `pack1`..`pack10`, as MacroQuest's: the window of the bag in that general slot (`Pack1`..`Pack10`), TRUE while it
  shows, FALSE without a bag or with its window closed. With no UI loaded, TRUE while the slot holds a bag (its
  slots can be clicked with the window closed, which is what a script opens it for).
- `bank1`..`bank24` (the window of the bag in that bank slot, `BankPack<n>`) and `enviro` (the open world container's,
  `WorldContainer`), as MacroQuest's. `/notify` takes these names too.
- `inventory` is Hailstone's short name for `InventoryWindow`, in `/notify` too. MacroQuest does not know it: a script
  that also runs there should use `InventoryWindow`.

Names match in any letter case, as in MacroQuest.

Any other name asks the client's stock windows (their own open state, kept whether or not anything is drawn), and
is FALSE for a window the client does not have.

`Window[name].Child[child]` is one of the window's children, by its ScreenID (MQ's item names that E3 sends are taken
too: `MW_ItemList`, `cd_textoutput`, and `TRDW_OtherName`, a later client's name for `TRDW_HisName`). Its members
come from the window's own state, the same answers it draws with, so they hold with no UI drawn:

| Member | Type | |
|---|---|---|
| `Text` | string | the child's text; `""` when the window gives it none (whether the XML has such a child is not checked) |
| `Enabled` | bool | TRUE unless the window disables it (a child the window leaves alone reads as enabled) |
| `Value` | float | a gauge's value, 0..1000; NULL for anything else |
| `List[row(,column)]` | string | that cell's text; NULL past the rows or columns |
| `List[text(,column)]` | int | the first row (from 1) whose cell holds the text, any case; `=text` the whole text. NULL for none |
| `Open` | bool | its window is open and the window does not hide it |
| `Name` | string | the child's name |

The column is from 1, 1 by default. A list's rows are the window's own, in its order: the merchant's as `/notify ...
listselect` counts them (the merchant's order, hidden rows left out).

MacroQuest's window methods act as they are read, as MQ's do; `/invoke ${...}` reads its line and does nothing else:

- `DoOpen`, `DoClose`: the window opens or closes (its open state above: a closed merchant or trade window ends it);
- `LeftMouseUp`, `RightMouseUp` on a child: the click `/notify` sends (`${Window[BigBankWnd].Child[BIGB_AutoButton].LeftMouseUp}`).

They need the server's `actions` permission, as `/notify` does, and give TRUE when something took them. A click on
ConfirmationDialogBox's `Yes_Button` while it asks a destroy's or a guild disband's question gives FALSE and does
nothing: only the player answers that.

### Pure types

Every number, string and boolean has these members, as in MQ.

| Type | Members |
|---|---|
| `int` | `Float`, `Double`, `Hex` (`0x1f`), `Reverse` (byte order of the low 32 bits), `LowPart`, `HighPart` (the 16-bit halves; the 32-bit halves for a value past 32 bits), `Prettify[n]` (thousands grouped, n decimals) |
| `float` | `Int` (cut toward zero; NULL for NaN, infinity or beyond 64 bits), `Deci`, `Centi`, `Milli` (1, 2 or 3 decimals, as text), `Precision[n]` (n decimals, 0..12), `Raw` (the 32-bit float's bits), `Prettify[n]` (thousands grouped, 2 decimals by default; MQ groups the value's bits instead) |
| `string` | `Length`, `Upper`, `Lower`, `Left[n]`, `Right[n]` (a negative n counts from the other end), `Mid[start,n]` (1-based), `Find[text]` (1-based, case-insensitive; NULL when absent), `Equal[text]`, `NotEqual[text]` (case-insensitive), `EqualCS[text]`, `NotEqualCS[text]`, `Compare[text]`, `CompareCS[text]` (-1, 0 or 1), `Arg[n,sep]` (the nth word, `sep` a space by default), `Token[n,sep]` (like `Arg`, but empty fields count), `Count[c]` (occurrences of character c), `Replace[search,replacement]` (case sensitive), `StripLinks` |
| `bool` | none |

## Buff searches

`FindBuff[...]` on `Me`, a spawn, `Target` and `Pet` takes MacroQuest's buff search (src/mq/buff_search.h):

- terms: `spa N|NAME` (the effect; for HP, mana, movement, haste and damage shields an increase), `detspa N|NAME` (a
  decrease), `cat N|NAME`, `subcat N|NAME`, `class N|NAME` (a class that can cast it), `id N`, `name [=]TEXT`,
  `caster [=]NAME|SPAWNID`. SPA names are MQ's (`HP`, `MANA`, `ULTRAVISION`, `MOVEMENT_RATE`, ...), category names its
  words (`Armor Class`); any case. `=` asks for the whole name.
- `and`, `or` (left to right, no precedence), `not` before a term, `( )` groups; quotes keep words together.
- Text that does not parse matches nothing (MQ prints the parse error; Hailstone does not).
- `Pet.FindBuff` looks, as MQ's does, at the player's own buffs with the casters the pet window shows.

## Spawn searches

`Spawn[...]`, `SpawnCount[...]`, `NearestSpawn[...]`, `/target`, `/face` and `/nav` take MQ's search words. The
matches are sorted nearest first. Any word that is not a keyword is part of the name.

| Kind | Matches |
|---|---|
| `pc`, `npc`, `pet`, `merc` / `mercenary` | that kind (pets and mercenaries are NPCs too) |
| `corpse`, `npccorpse`, `pccorpse` | corpses |
| `any` | everything (the default) |

| Filter | Matches |
|---|---|
| `id N`, `notid N` | that spawn id, or not it (`notid` can be repeated) |
| `radius R` | within R of the player (or of `loc`), ignoring height |
| `zradius R` | within R in height |
| `range MIN MAX`, `level N` | level between MIN and MAX, or exactly N |
| `class X`, `race X` | by name (`class wizard`, `class WIZ`) |
| `loc X Y [Z]` | measures `radius` and the sort from that point instead of the player (MQ's coordinates, X first) |
| `named` | `Spawn.Named` |
| `targetable` | the game's own test: the Targetable flag and a body type other than 11 |
| `group` | members of the player's group |
| `nopet` | not a pet |
| `gm`, `trader`, `buyer`, `afk`, `lfg`, `linkdead` | spawns with that flag |
| a name, `=Name` or `exact` | a part of the name (not case sensitive); `=` or `exact` asks for the whole name |

`next` and `prev` direct `/target` to the match after or before the current target, nearest first; `los` uses the
client's line of sight. MQ's alert list words (`alert N`, `noalert N`, ...) are skipped, because there are no alert
lists.

## Inventory slots

`Me.Inventory[...]` and the `hailstone` module take a slot's name or its number. These are RoF2's slot numbers,
which `/useitem` uses too.

| # | Name | # | Name | # | Name |
|---|---|---|---|---|---|
| 0 | `charm` | 12 | `hands` | 23..32 | `pack1` .. `pack10` |
| 1 | `leftear` | 13 | `mainhand` | 33 | `cursor` |
| 2 | `head` | 14 | `offhand` | | |
| 3 | `face` | 15 | `leftfinger` | | |
| 4 | `rightear` | 16 | `rightfinger` | | |
| 5 | `neck` | 17 | `chest` | | |
| 6 | `shoulder` | 18 | `legs` | | |
| 7 | `arms` | 19 | `feet` | | |
| 8 | `back` | 20 | `waist` | | |
| 9 | `leftwrist` | 21 | `powersource` | | |
| 10 | `rightwrist` | 22 | `ammo` | | |
| 11 | `range` | | | | |

## Commands for scripts

All of the game's commands work from a script (`mq.cmd`) or plugin (`DoCommand`), as long as its capabilities allow
them. These commands come from MacroQuest rather than the game:

| Command | What |
|---|---|
| `/echo text` | a line in the chat window |
| `/target id N` \| `clear` \| `mycorpse` \| `myself` \| a search | targets (nothing, or `myself`: you) |
| `/face` [target] \| `id N` \| `heading H` \| `loc y,x` \| a search [`fast`] | turns to face (a heading is taken modulo 360; a heading or loc that is not a finite number turns nothing) |
| `/look <angle>` | looks up (to 128) or down (to -128), 0 level; past 128 either way refused with a chat line |
| `/keypress <command> [hold\|release]` | presses a key command by the game's name: `forward`, `jump`, `hot1_1`, ... |
| `/squelch <cmd>` | runs the command without its chat output |
| `/docommand <cmd>` | runs the command (useful after `${...}` builds it) |
| `/noparse <cmd>` | runs the command without expanding `${...}` |
| `/timed <deciseconds> <cmd>` | runs the command that many tenths of a second later, `${...}` expanded then, with the sender's permissions |
| `/lua run <name> [args]` \| `stop [name]` \| `pause [name]` \| `list` | scripts |
| `/plugin list` \| `/plugin <name> [load\|unload]` | compiled plugins |
| `/nav`, `/moveto`, `/stick` | navigation (docs/navigation.md "Commands") |

`/squelch`, `/docommand` and `/noparse` nest at most 16 deep in one line; past that the rest of the line is dropped.

`${...}` is expanded in every command line, whether typed or sent by a script, except `/noparse` lines and the lines
the client's own windows send for a button.

## The `mq` module

The global `mq` (also `require('mq')`) in every script, Lua social and Lua plugin.

| Function | Needs | What |
|---|---|---|
| `mq.TLO.<Name>...` | `read` | the TLOs above |
| `mq.cmd(...)` | per command | runs a command line; its arguments are joined with spaces and `${...}` is expanded. A line of 2048 bytes or more is an error |
| `mq.cmd.<name>(args...)` | per command | `mq.cmd.target('id', 5)` runs `/target id 5` |
| `mq.cmdf(fmt, ...)` | per command | `mq.cmd(string.format(fmt, ...))` |
| `mq.delay(ms \| '2s' \| '500ms' \| '1m' [, cond])` | | waits until the time has passed or `cond()` is true (checked each frame). A wait beyond 9e15 ms (`math.huge`) is cut to that; NaN is an error |
| `mq.parse(text)` | `read` | `${...}` expanded |
| `mq.gettime()` | | milliseconds since an arbitrary start, for timing |
| `mq.exit()` | | ends the script |
| `mq.event(name, pattern, fn [, {keepLinks = true}])` | `events` | queues a matching line for `fn(line, arg1, ...)`. By default item links are replaced with their visible text |
| `mq.unevent(name)` | | removes the registration and any queued matches for that name |
| `mq.doevents([name])` | | runs the handlers of the lines that matched since the last call |
| `mq.flushevents([name])` | | drops lines that matched but have not been handled |
| `mq.bind('/cmd', fn)` | `commands` | a command of the script's; `fn` gets the words and may `mq.delay` |
| `mq.unbind('/cmd')` | | removes the script's command |
| `mq.getAllSpawns()` | `read` | every spawn in the zone as `spawn` values, in an array sorted by id |
| `mq.getFilteredSpawns(fn)` | `read` | those for which `fn(spawn)` is true |
| `mq.imgui.init(name, fn)` | `ui` | `fn` is called every frame to draw with `ImGui` |
| `mq.imgui.destroy(name)`, `mq.imgui.exists(name)` | | removes a registered window or returns whether it is registered, respectively |
| `mq.pickle(path, table)` | | saves under `mq.configDir`, or raises when it can tell at once that it cannot. The disk is written behind it; a failure there is a chat line ([Settings files](plugins.md#settings-files)). Read back immediately with `dofile` / `loadfile`. At most 8 MiB per file, 1000 files and 64 MiB per directory |
| `mq.addon(name)` | | version of the running add-on, `""` for one installed by hand, or nil |
| `mq.CreateTexture(file)` | | `{fileName, size = {x, y}, GetTextureID}` or nil. Call `tex:GetTextureID()` again when drawing because the cached ID can change |
| `mq.FindTextureAnimation(name)` | | Stock UI animation handle (`SetTextureCell`, `GetCurCell`, `GetName`, `GetSize`, `GetSizeX`, `GetSizeY`, `GetTextureID`) for `ImGui.DrawTextureAnimation(anim [, w [, h]])`, or nil |
| `mq.ExtractLinks(text)` | | up to 11 links in order as `{type, link, text}` records |
| `mq.StripTextLinks(text)` | | the visible line without link markup |
| `mq.ParseItemLink(link)` | | item fields for an item link or its body, or nil. See [Chat links](plugins.md#chat-links) |
| `mq.LinkTypes` | | `Item` 0, `Player` 1, `Spam` 2, `Achievement` 3, `Dialog` 4, `Command` 5, `Spell` 6, `Faction` 7 and `Invalid` -1 |
| `mq.web.*` | `web` | the script's own browser tabs (below) |
| `mq.luaDir` | | the script folder the script was found in |
| `mq.configDir` | | the folder `mq.pickle` writes to: the script's own `scripts/config/<script>/`, made as it starts |
| `print(...)`, `printf(fmt, ...)` | | a line in the chat window; MacroQuest's colour codes (`\ag`, `\ax` ...) colour it (docs/plugins.md "Colour codes") |
| `require(name)` | | `mq`, `ImGui`, `hailstone`, or a module file next to the script or in the script folders |

**Saving settings.** Use `mq.pickle` for explicit saves, outside per-frame drawing. It accepts string, boolean
and finite numeric keys and values, plus nested tables up to 64 levels including the outer table. Cycles and
unsupported data raise before writing. Shared tables reload as separate copies. See [Settings files](plugins.md#settings-files).

**Scheduling.** Even `mq.delay(0)` waits for a later pulse, including inside a nested bind or chat handler.
ImGui callbacks, actor handlers and press-only socials cannot wait. Pausing a script suspends its running
threads and windows and ignores new bind calls. Chat matches can queue until resume. Stopping discards pending work.

**Event patterns.** Match the entire line, ignoring ASCII case. `#*#`, `#1#` and other `#name#` wildcards take
text up to the first occurrence of the next literal, or the remaining text at the end. They can cross line breaks.
For example, `#*# says #1#` on `A says B says C` captures `B says C`. Only numbered captures 1..255 supply
arguments, in number order. Gaps give empty strings. Use `##` and `||` for literal delimiters. A `|text|` expands
embedded `${...}` at match time when the script has `read`.

A script can have 256 events, names of 256 bytes and patterns of 1024 bytes each, up to 32 KiB combined.
Empty lines and lines of 2048 bytes or more are skipped. New matches drop while 1000 are pending.
`mq.doevents` normally waits for each handler, including through its delays. A line from code that limits
the handler's capabilities or TLO access starts a separate thread so those limits survive each resume.
See [Chat events](plugins.md#chat-events).

```lua
mq.event('tell', '#1# tells you, \'#2#\'', function(line, who, what)
    printf('%s said %s', who, what)
end)
while true do
    mq.doevents()
    mq.delay(100)
end
```

**`mq.bind`** cannot take one of the client's own commands (the game's, with their abbreviations, `/lua`, `/plugin`,
MQ's) or a name another script or plugin already has. A bind runs with the script's capabilities and those of
whoever ran the command, both together.

**`mq.web`**: `open(url [, w, h])` gives a tab id. The tab functions are `navigate(tab, url)`, `nav(tab, 'back' |
'forward' | 'reload' | 'stop')`, `close(tab)`, `eval(tab, js)`, `post(tab, text)` (calls the page's
`window.hailstone.onmessage`), `messages(tab)` (an array of what the page sent with `window.hailstone.post`),
`text(tab, text)` (typed at the page's cursor) and `view(tab, w, h)` (draws the page inside an `mq.imgui` window).
`state(tab)` gives `{url, title, loading, canBack, canForward, closed, why}`, `tabs()` lists the tab ids and
`available()` says whether the browser helper is installed. docs/plugins.md "Web pages" has the rules and limits.

**Not available:** `load`, `loadstring`, `string.dump`, `io`, and every `os` function except `os.clock`, `os.time`,
`os.date`, `os.difftime` and a narrow `os.execute`. Tables cannot have a `__gc` finalizer.

**`os.execute(command)`** runs no command. Its one use in MQ's scripts, opening a link the player clicked
(`os.execute('start "" "<url>"')`, also `explorer <url>`, `xdg-open <url>`, `open <url>`), opens the page as the
player's: in the in-game browser window, else the system's browser. Only when the script has `web`, the address is
http(s) and not on this computer or its network, and the call comes from the script's `mq.imgui` window in a frame where
the player clicked in that window, once a click; it then returns `true, "exit", 0`. Anything else returns `nil` and
why. `os.execute()` returns `false` (no shell).

**Limits:** each script has its own Lua 5.5 state. It is paused after 3 ms without yielding and stopped if it cannot
pause for 5 s; a long string match (a pattern that backtracks) cannot pause, and is stopped at that limit too. Once
stopped, `pcall`, `xpcall` and `coroutine.resume` pass the stop on rather than catch it. Its
memory is capped at 256 MB.

## The `hailstone` module (Lua plugins)

The global `hailstone` (also `require('hailstone')`) lets a script do what a compiled plugin does, without native
code. A script that registers any of these stays loaded after its main chunk returns, until it is stopped.

### Versioned services

In 0.8, `hailstone.supports(name, version)` reports whether the client knows an exact service name
and integer version. `hailstone.service(name, version)` returns a fresh method table or one `nil`
for an unsupported pair. Use dot calls. Discovery grants no permissions.

- [`events`, version 1](#filtered-events), offers `subscribe`, `poll` and `unsubscribe`.
- [`services`, version 1](#services-between-add-ons), offers `publish`, `withdraw`, `provider` and `call`.
- [`settings`, version 1](ui-api.md#declarative-add-on-settings), offers `declare`, `get`, `set` and `reset`.
- `ucs`, version 1, offers `status`, `send`, `subscribe` and `channel`. They use the script's existing
  `ucs_*` functions, permissions, channel selection and subscriptions.
- `spawns`, version 1, requires `read` for both calls. `get(id)` is `hailstone.spawn(id)`.
  `page([generation=0 [, after_id=0 [, limit=128]]])` returns `generation, rows, total`.
  Rows are sorted by ID and contain `id, incarnation, x, y, z, heading, npc, corpse`.
  The units are the same as for `spawn`. A limit outside 1–1024 raises an argument error.

Start with zeroes. Pass the generation and last ID to continue. A short or empty page ends the walk.
The generation belongs to this script and tracks membership and actor identity. Positions are live
at each read. On `nil, "stale"`, discard the walk and restart on a later pulse.
On `nil, "unavailable"`, wait for a connection.

```lua
local hs = require('hailstone')
local actors = hs.service and hs.service('spawns', 1)
if actors then
    local generation, rows, total = actors.page(0, 0, 32)
    if generation and #rows > 0 then
        print(rows[1].id, rows[1].x, rows[1].y, total)
    end
end
```

### Filtered events

Get `hailstone.service("events", 1)`. The service requires both `events` and `read`, as does
`services` below. A script or native plugin owns its registrations. Socials cannot use them.
Losing either permission or unloading removes subscriptions and published services. Register again
after permission returns. Pausing a script discards queued events, stops collection and hides its
services until it resumes.

| Topic | Numeric value | Text |
|---|---|---|
| `spawn.add`, `spawn.remove` | Spawn ID | Empty |
| `zone` | 0 begin, 1 end, 2 zoned | Empty |
| `state` | Game state, e.g. 5 in game | Empty |
| `chat` | Incoming chat kind | Line before filtering, excluding lines from add-ons |

- `subscribe(topic [, value])` returns a token or nil. The optional number filters for an exact
  match. Omit it for all values. Each owner gets up to 16 subscriptions.
- `poll(token)` returns the oldest matching `value, text, dropped` or one nil when empty or unknown.
  Each queue keeps the newest 64 records. The next successful poll reports how many records were
  displaced or skipped since the last successful poll. Text over 4096 bytes or containing NUL is skipped.
- `unsubscribe(token)` returns true if removed. Stop polling when a script ends. Use a loop or
  another registered callback to keep a listener running.

```lua
local mq = require('mq')
local events = require('hailstone').service('events', 1)
local zoned = assert(events.subscribe('zone', 2))
while true do
    if events.poll(zoned) then print('Zone ready') end
    mq.delay(100)
end
```

Spawn events use the client's normal ID changes between updates. For a complete view after overflow
or to detect ID reuse between updates, start a new [spawn page](#versioned-services) walk.

### Services between add-ons

Get `hailstone.service("services", 1)` for local requests between compiled plugins and Lua scripts.
This registry is separate from host service discovery. Use a distinctive name such as `guild.calendar`.
Names are case sensitive and accept 1–64 ASCII letters, digits, dots, underscores or hyphens. Versions
are integers from 1 to 4294967295. Each name and version pair has one owner.

- `publish(name, version, fn)` accepts a synchronous function taking one string and returning one
  string. Returns false for an invalid name, a duplicate or a full registry (16 entries per owner).
  Successful publication keeps the script loaded. Only the owner can `withdraw(name, version)`.
- `provider(name, version)` returns the registered owner label (e.g. `lua:calendar`) or nil.
  A label is for diagnostics. Treat responses as data supplied by another add-on.
- `call(name, version, request)` looks up the current provider and returns its reply or nil.
  Requests and replies can be empty, up to 4096 bytes, without NUL. Missing, paused or busy providers,
  insufficient permissions, excessive nesting (more than eight service calls), errors and invalid
  replies return nil. No retries. Keep callbacks short and do not yield.
- A provider may publish only from a context with its full current permissions. For a call to run,
  the caller must have all the provider's current capabilities. Ask only for what you use.

In a provider script, publish each supported version separately.

```lua
local services = require('hailstone').service('services', 1)
assert(services.publish('example.label', 1, function(id)
    return 'Item ' .. id
end))
```

A separate consumer can run before or after the provider loads.

```lua
local services = require('hailstone').service('services', 1)
print(services.call('example.label', 1, '42') or '42')
```

### Reading the game (`read`)

Starting in 0.8, a missing `spawn`, `spell`, `item`, `buff`, `xtarget` or `eqstr` returns one `nil`.
The same applies to `player()` and `raid()` without a connection. Earlier builds returned no values
in these cases. Assignment works the same, but `select('#', hailstone.spawn(id))` now returns 1
even when the spawn is missing. List calls such as `spawns()` still return an empty table when
there are no entries. Missing the required permission still raises an error.

| Function | Gives |
|---|---|
| `player()` | `{spawn_id, name, level, race, class, visible_class, class_mask, cur_hp, max_hp, cur_mana, max_mana, cur_endurance, max_endurance, target_id, zone_id, game_state, in_group, in_raid, spell_book_open, buff_slots, xtarget_slots, casting_spell_id, scribing_spell_id, stand_state, pet_id, filter_pc_spells, in_zone, aa_points, aa_spent}`; `cur_hp` / `max_hp` include the items' HP |
| `spawn(id)` | `{id, incarnation, name, level, class, race, owner, guild, npc, corpse, x, y, z, heading, hp_percent, rider, mercenary, gm, body_type}`, or nil. Compare both `id` and `incarnation` to detect ID reuse. x, y, z are the zone's coordinates and `heading` is 0..512 |
| `spawns()` | every spawn in the zone as such tables, in an array sorted by id |
| `spell(id)` | `{id, name, class_level (16 entries, 255 cannot use), timer_id, cast_time, recovery_time, recast_time (ms), mana, target_type, skill, is_skill, gem_icon, range, ae_range, push_back, duration_formula, duration_cap (ticks), spell_type, resist, resist_adj, spell_icon, category, subcategory, cast_on_you, cast_on_other, wear_off, effects}`. `effects` has 12 1-based `{effect, base, base2, max, formula}` entries; all raw record values |
| `item(slot [, sub])` or `item{type, slot, sub, aug}` | `{id, name, type, item_class, classes, races, icon, stack, max_stack, charges, weight, magic, size, no_drop, no_rent, lore, attuneable, tradeskills, value, tribute, equip_slots, aug_type, aug_slots (6 {type, type_name, visible}), ac, hp, mana, endurance, str..cha, sv_*, heroic_*, attack, damage, delay, range, haste, avoidance, accuracy, stun_resist, strike_through, dot_shield, damage_shield, ds_mitigation, spell_shield, shielding, combat_effects, clairvoyance, heal_amt, spell_dmg, regen, mana_regen, end_regen, purity, req_level, rec_level, bag_slots, click_spell, click_spell_name, scroll_spell, proc_spell, proc_spell_name, focus_spell, focus_spell_name, worn_spell, worn_spell_name}`. An item with a click effect adds `click_type, click_level, click_cast_time (ms), click_recast (s), click_recast_type, click_max_charges (-1 unlimited), click_ready_in (s, 0 ready)`. `sub` is the place in a bag, from 0; `aug >= 0` returns the augment inserted in that socket (0-based) or nil when empty |
| `buff(i)` | `{spell_id, tics, level, caster_id}` for buff slot i (1-based), or nil when the slot is empty; `tics` is as the server last sent it, negative for a permanent buff; `caster_id` 0 means the caster is not known |
| `xtarget(i)` | `{type, status, spawn_id, name}` for extended target slot i (1-based) |
| `raid()` | the raid roster as columnar tables: `active, locked, loot_type, count, leader, target, spawn_id[], name[], group[], flags[], level[], class[], pct_hp[], pct_mana[], pct_endurance[], pet_spawn_id[], pet_pct_hp[], x[], y[], z[], distance[]` (1-based; `leader`/`target` 0 for none; `-1` an unknown percentage). `flags` are the `HS_BULK_RAID_*` bits, also `hailstone.RAID_LEADER`, `RAID_GROUP_LEADER`, `RAID_MAIN_ASSIST`, `RAID_MARKER`, `RAID_WAYPOINTER`, `RAID_LOOTER`, `RAID_PRESENT` and `RAID_ME` |
| `eqstr(id, ...)` | a game string (eqstr_us.txt) with `%1`, `%2`, ... filled; nil when there is none |
| `zone_name(id)` | a zone's short name |
| `server()` | `{name, host, port, world, world_host}`, the server this login is on; nil before the world login |
| `autoskill_list()` | the Ability Book's autoskill list in order: `{key, name, endurance, mana, target_hp_below, target_hp_above, self_hp_below, when, keep_buff}` |
| `alt_abilities()` | the AA window's abilities: `{id, group, name, tab, category, rank, max_rank, cost, level, maxed, can_train, activated, prereqs = {{group, rank, met}}}` |
| `server_rule(section, key)` | a setting from a section of the server's `hailstone.cfg` that the client does not use itself (`[autocombat] hunter`), as text; nil when it is not set |
| `server_dir()`, `character_dir()` | the script's folders for this server and this character (`plugin-config/<name>/`), made when first asked for |
| `max_camera_distance()` | the camera's zoom limit |

### Acting (`actions`)

| Function | What |
|---|---|
| `use_ability(kind, name)` | uses a skill (`"skill"`), combat ability (`"disc"`) or activated AA (`"aa"`) as its hot button does; false when the player has no such ability |
| `train_aa(group)` | buys the next rank of an AA as `/alternateadv buy` does, if the AA window's own check allows it; false (and nothing sent) otherwise |
| `hold_autoskill(on)` | stops the Ability Book's autoskill from using anything while held. The hold ends when the script stops |
| `right_click_item(slot [, class])` | the client's own right click on an item; `class` makes the casting check see that class |
| `close_spell_book()`, `clear_spell_recovery()` | |
| `set_window_pet(id)` | shows another of the player's pets in the pet window (only on this client; the server is not told) |
| `inspect_item(id [, augments])` | opens an item's display as a click on its link would |
| `set_max_camera_distance(d)` | |

### Chat, packets and windows

| Function | Needs | What |
|---|---|---|
| `chat(text [, color])` | | a chat line in one of the game's chat colours (15 yellow, 2 green, 6 grey, ...) |
| `chat_group(title, lines)` | | posts a local, initially collapsed group of plain text rows. Returns a boolean |
| `on_packet(stream, direction, opcode, fn)` | `packets` | `fn(opcode, data)` for each matching packet; `stream` is `'world'` or `'zone'`, `direction` `'in'` or `'out'`, and opcode 0 matches every packet. Return `true` to drop the packet, or a string to replace its data. Use `string.pack` / `string.unpack` for the layout |
| `send_packet(stream, opcode, data)` | `packets` | sends a packet to the server |
| `server_message(addon, payload)` | `net` | sends `payload` (at most 8192 bytes, any bytes) to the zone's server add-on named `addon` (OP_HailstoneAddonMessage, docs/protocol/rof2-packets.md "Hailstone add-on messages"); true when it went out. A stock EQEmu zone drops it |
| `on_server_message(addon, fn)` | `net` | `fn(payload, addon)` for each message the zone's add-on `addon` sends this client; it counts as a packet hook and lasts until the script ends |
| `ucs_channel(name [, joined_only])` | `events` | Select one ordinary UCS channel for the script. Use `''` for the client's `HSAddons` default. Subscribing requests a join unless `joined_only` is true. Accepts no password. Returns true on selection or false and a reason |
| `ucs_status()` | — | `disabled` (Off or a command ban), `idle`, `offline`, `not joined`, `joining`, `full`, `unavailable` or `ready` for the [selected UCS channel](plugins.md#ucs-messages-between-players) |
| `ucs_subscribe(topic, fn)` | `events` | `fn(sender, payload, topic)` runs on a script pulse for the given topic. Up to 16 topics per script. Pass nil to unsubscribe. Returns true or false and a reason |
| `ucs_send(topic, payload)` | `chat` | send 1–180 printable ASCII bytes on the selected channel. Returns true on submission or false and a reason. Scripts only, as for `ucs_channel` and `ucs_subscribe` |
| `ui_function(name, fn [, opts])` | `ui` | a function the script's windows call as `hs.Plugin("<script>").<name>(...)`. `opts.keep` (seconds, 0.05 to 5): the answer may be shown that long before the window asks again; a window with a click on it draws live. Without it a window calls on every refresh. Not from a Lua social, nor `option` or `menu` |
| `option{name, label, section, min, max, get, set}` | `ui` | an option in **Options > Addons**. Optional `section` groups options within the add-on. Omit it or use an empty string for General. A 0–1 range makes a switch. |
| `menu(label, command)` | `ui` | an entry in the EQ menu's Plugins submenu that runs `command` |
| `ui_contribution(record)` | `ui`, `extend` | adds or replaces a notice or disabled setting at a supported location. Returns a boolean. See [Adding to a pack's window](plugins.md#adding-to-a-packs-window) |
| `remove_ui_contribution(id)` | `ui`, `extend` | returns whether the caller's contribution was removed |
| `nameplates.Register([name,] fn [, options])` | `read`, `ui`, `extend` | registers a [world caption](ui-api.md#optional-world-nameplate-presentations) and returns a handle, or nil and a reason |
| `nameplates.Unregister(handle)` | `read`, `ui`, `extend` | returns whether the caller's registration was removed |
| `nameplates.MeasureText(text [, size=16 [, font=0]])` | `read`, `ui`, `extend` | width, height and ink bounds in a table, or nil |
| `nameplates.SpellIcon(id)` | `read`, `ui`, `extend` | texture, u0, v0, u1, v1, or nil |

### Server extensions (`extend`)

| Function | What |
|---|---|
| `hooks{name = fn, ...}` | answers the core's questions (below) |
| `set_active(on)` | the hooks, switches and vitals apply only while active (the default). Deactivation removes UI contributions and nameplate registrations. Register them again on reactivation. The script can keep running to detect its server |
| `set_addon_ucs_per_minute(value)` | Request the [shared add-on UCS default](plugins.md#add-on-channels) while active. Pass an integer 1–1000, or 0 to withdraw. Returns true if recorded, otherwise false and a reason. A fixed player limit, Off or the override lock takes priority. |
| `set_flag(name [, on])` | a rule switch: `wide_item_links`, `items_any_class`, `hide_any_class`, `aa_any_level`, `aa_train_all`, `augment_classes`, `research_classes`, `focus_classes`, `backstab_either_hand`, `solo_adventure`, `block_fast_camp` (as [`HAILSTONE_FLAG_*`](#constants); `block_fast_camp` is `BLOCK_CLIENT_FAST_CAMP`) |
| `set_player_classes(mask)` | the player's classes, bit c-1 for class c (multiclass) |
| `set_character_classes(name, mask)` | a character's classes at character select; 0 removes them |
| `set_class_name(class_id, name [, short_name])` | the server's name for a player class (1-16) and its short name ("Vanguard", "VAN"), shown wherever the client names the class (display only); nil or `""` the stock one. At most 32 and 4 bytes, no control characters, else an error. Dropped when the script stops, loses `extend` or the session leaves the server; the latest caller wins ([plugins.md "Class names"](plugins.md#class-names)) |
| `register_class(class_id, name, short_name, like)` | a new player class (17-19) for a server with more than RoF2's 16: the client's rules treat it as stock class `like` (1-16) wherever the script's hooks do not answer, and it shows `name` and `short_name` (nil or `""`: the name). `like` 0 takes the script's class back. Bad input is an error. Dropped as `set_class_name`'s names are ([plugins.md "New classes"](plugins.md#new-classes)) |
| `set_pet_list{{spawn = id, class = c}, ...}` | the player's pets, when the server allows several |
| `set_vitals{max_hp, cur_hp, max_mana, cur_mana, max_endurance, cur_endurance}` | the server's vitals in place of the client's formulas (any subset); nil clears them |
| `map_policy(fn)`, `map_visible(fn)` | shorthands for those two hooks (below); nil removes one. They need `ui` as well as `extend` |

### Hooks

`hailstone.hooks{...}` takes functions with the names of the compiled plugins' `HailstoneHooks` (below). A Lua hook
gets the same arguments without the `out` pointer and returns its answer. `nil` keeps the stock answer. Hooks run on
the script's own Lua state and must finish within 50 ms. An error in a hook ends the script.

| Hook | Arguments → answer |
|---|---|
| `zone_entry_retry` | () → true runs the zone-in's last step again |
| `game_command` | (handler, args) → true when handled |
| `who_lines` | (`{entries = {{name, guild, zone_name, account, flags, class, level, race, zone_id}}, line, title_string, footer_string, footer_count}`) → an array of lines to print instead |
| `cast_class` | () → the class the client's checks see; 0 the profile's |
| `is_spellcaster` | () → bool |
| `spell_level_needed` | (spell_id, class) → level |
| `song_blocked` | (bard_level) → true: never a song |
| `own_begin_cast_line` | (spell_id) → true prints "You begin casting ..." |
| `can_use_gem` | (gem) → bool |
| `ability_timer_id` | (spell_id) → timer id |
| `discipline_reuse` | (timer_id) → ready time in Unix seconds |
| `before_use_skill` | (skill) → true allows it, false refuses it |
| `before_combat_ability` | (spell_id) → true allows it, false refuses it |
| `after_combat_ability` | (spell_id, used) |
| `combat_effect_label` | () → text |
| `guild_member_classes` | (class_value) → class mask |
| `vitals_classes` | (class_id) → class mask |
| `skill_gate` | (skill, class_mask, profile_skill) → bool |
| `skill_spoof_class` | (skill, class_mask) → class |
| `tracking_allowed` | (class_id, class_mask, skill) → bool |
| `item_level_line` | (spell_id) → text for the item display's Level Needed line |
| `label` | (id, text) → text |
| `hide_xtarget_slot` | (slot) → true leaves the slot out |
| `item_right_click` | (`{type, slot, sub, aug}`) → true when taken |
| `list_level` | (item table) → text for the merchant list's Lvl column |
| `reuse_focus_dropped` | (spell_id) → true: no reuse focus |
| `map_spawn` | (spawn table) → true shows it as the defaults say, a table `{color, layer, label}` changes them, falsy leaves it off |
| `nameplate` | (spawn table, text) → the text for its nameplate. Lua only. The spawn table is reused for every plate, so copy what you need |
| `map_policy` | () → `{custom_spawns, stock_npcs, npc_find, revision, name}` (booleans, a whole number of 0 or more, at most 63 bytes): the map's policy (docs/plugins.md, `map_policy`). Needs `ui` too |
| `map_visible` | (spawn table, `'map'` or `'find'`) → false leaves the spawn off the map or out of Find. Needs `ui` too |

`command_line` is for compiled plugins only.

## Windows: `ImGui`, `ui` and `hs`

Three Lua APIs draw windows:

- **`ImGui`** is MQ's ImGui table, for an MQ-style script drawing in an `mq.imgui.init` function.
- **`ui`** is the client's own ImGui layer, which `ImGui` is built on. The UI packs, plugin windows and scripts use it.
- **`hs`** is the game's state and the stock windows' logic, for a UI pack's windows and the windows a plugin or Lua
  plugin ships in its `ui/<pack>/` folder (docs/plugins.md "Plugin windows (ABI 2)"). Scripts do not have it.

### `ImGui` (MQ scripts)

`ImGui` inherits the script's drawing functions from `ui`. The window host functions below belong to UI packs
and their add-on windows. The following wrappers use MQ's argument and return order.

- `ImGui.Begin(name, open, flags)` returns `still_open, visible` when `open` is given, else `visible`.
- `ImGui.Text`, `TextWrapped`, `TextDisabled` and `BulletText` take `(fmt, ...)`.
- `ImGui.TextColored` takes `(r, g, b, a, fmt, ...)` or `(ImVec4, fmt, ...)`. All these text calls display
  a lone string such as `'100%'` literally. Supplying any further argument, including nil, invokes `string.format`.
- `ImGui.Button(label, w, h | ImVec2)`, `ImGui.SetNextWindowSize(w, h, cond | ImVec2, cond)`,
  `ImGui.SetNextWindowPos(x, y, cond | ImVec2, cond)` and
  `ImGui.SetNextWindowSizeConstraints(min_w, min_h, max_w, max_h | ImVec2 min, ImVec2 max)`.
- `ImGui.PushStyleColor(idx, r, g, b, a | ImVec4 | {r, g, b, a} | ImU32)`, `ImGui.Image(tex, ImVec2 [, uv0, uv1])`
  and `ImGui.ImageButton(id, tex, ImVec2 [, uv0, uv1])`, with MQ's vectors.
- `ImGui.TreeNode(label)` and `TreeNode(str_id, fmt, ...)`, `TreeNodeEx(label [, flags])` and
  `TreeNodeEx(str_id, flags, fmt, ...)`: with a format, the node's id is `str_id` and the text it shows is the
  formatted one, as MQ's.
- `ImGui.Selectable(label [, selected [, flags [, ImVec2 | w, h]]])` returns `selected, pressed` (the selection after
  the press). `ImGui.InputText(label, text [, flags])` and `InputTextWithHint(label, hint, text [, flags])` take MQ's
  flags and return `text, changed` (no callback). `ImGui.SetTooltip(fmt, ...)` formats.
- MQ's names over `ui`'s: `BeginPopupModal(name [, open [, flags]])`
  (always `visible, open`), `GetCursorPosX` / `GetCursorPosY` / `SetCursorPosX` / `SetCursorPosY`,
  `GetItemRectMin` / `GetItemRectMax` / `GetItemRectSize` (`x, y` each).
- `ImGui.TableGetSortSpecs()` returns MQ's object, not `ui`'s pair: `SpecsCount`, `specs:Specs(n)` (1-based:
  `ColumnUserID`, `ColumnIndex`, `SortOrder`, `SortDirection`) and `SpecsDirty`, which the script sets `false`
  once it sorted. nil outside a table.
- Globals: `ImVec2(x, y)` and `ImVec4(x, y, z, w)` (plain tables), plus `ImGuiWindowFlags`, `ImGuiCond`, `ImGuiCol`,
  `ImGuiStyleVar`, `ImGuiTableFlags`, `ImGuiTableColumnFlags`, `ImGuiInputTextFlags`, `ImGuiComboFlags`,
  `ImGuiSelectableFlags`, `ImGuiMouseButton` (= ui.Mouse), `ImGuiHoveredFlags`, `ImGuiTreeNodeFlags` and
  `ImGuiSortDirection`. There are no aliases for ButtonFlags, Key, TabItemFlags or TabBarFlags.
- `bit32` as MacroQuest's: `band`, `bor`, `bxor` (any number of values), `bnot`, `lshift`, `rshift`, `rol`,
  `ror`, `setflag(a, b, enable)`, with unsigned 32-bit results.
- Any MQ ImGui function that is not in `ui` is nil, so check before porting a script that uses a rarer one.

### `ui`

Colours are `r, g, b, a` in 0..1. A value ImGui would change through a pointer comes back as a return value:
`value, changed = ui.Checkbox('Show', value)`. `ui` needs no capability, since it only draws, except the clipboard
functions, which raise an error unless the caller may do everything. A plugin's code sees `ui` read-only. Textures
(`tex`) are the light userdata that functions such as `hs.ItemIcon` and `hs.SpellIcon` return, with their UV
rectangle (`u0, v0, u1, v1`).

#### Host functions (lua_host.cpp)

Available in the UI pack host. An MQ script uses `mq.imgui.init` to register its own windows. Managed frame
IDs are local to an add-on's UI folder. The pack can use the opaque key returned in each descriptor.
See [Unit Frame Manager](plugins.md#unit-frame-manager) for the descriptor format and presenter calls.

| Function | Args → returns | What |
|---|---|---|
| window | (name, drawFn) → — | Register or replace a window drawn by calling drawFn each frame. A plugin's window covers the pack's of the same name |
| base_window | () → bool | From a draw function: draw the window this one covers (false = none) |
| GetSetting | (key [, default [, previous]]) → string or default | Reads the caller's setting, returning the default (nil if omitted) when absent. An equal previous string can be reused |
| SetSetting | (key, value) → bool | Saves a setting. Keys cannot contain `=`. Keys and values cannot contain line breaks or NUL |
| FlushSettings | () → bool | The pack can request a confirmed save. Returns false for an add-on |
| managed_frame_register | (id, descriptor) → bool | Register an add-on frame |
| managed_frame_unregister | (id) → bool | Remove an active registration |
| managed_frames | () → array | List the caller's descriptors, or all frames for the pack |
| managed_frame_revision | ([id]) → registration, settings, layout | Without an ID the first result is the list revision. An unknown ID gives nil as the first result |
| managed_frame_settings | (id) → table or nil | Fresh settings table, empty for defaults, nil for an unknown frame |
| managed_frame_set_settings | (key, values) → bool | Pack only. Save the frame's settings |
| managed_frame_publish_rect | (id, x, y, width, height) → bool | Publish a drawn rectangle in screen pixels |
| managed_frame_rect | (key) → x, y, width, height or no results | Read a recent attachment rectangle |
| managed_frame_open | (id [, "Arrange"]) → bool | Request a frame in the manager |
| managed_frame_take_open | () → key, arrange or no results | The pack's Unit Frame Manager consumes a pending request once |
| managed_frame_hud | (id, operation, ...) → up to two results | Calls the pack's presenter during drawing for `scale`, `window`, `drag` or `menu`. The pack registers its presenter with `managed_frame_hud(fn)` |
| DisableWindow | (name) → — | Turn a script window off (saved) |
| Log | (text) → — | Write a line to the client log |

#### Windows

| Function | Args → returns | What |
|---|---|---|
| Begin | (title [, open [, flags [, collapseRight]]]) → visible, open | Begin a window. open nil = no close button |
| End | () → — | Ends the window the script's last `Begin` began; any other End does nothing |
| BeginChild | (id [, w, h [, border [, flags]]]) → bool | Call `EndChild` whatever it returns |
| EndChild | () → — | Ends the child the script's last `BeginChild` began; any other EndChild does nothing |
| SetNextWindowSize | (w, h [, cond=FirstUseEver]) → — | |
| SetNextWindowSizeConstraints | (minW, minH, maxW, maxH) → — | Bounds for the next window, including axes sized to their contents |
| SetNextWindowPos | (x, y [, cond=FirstUseEver]) → — | |
| SetNextWindowBgAlpha | (a) → — | |
| SetNextWindowCollapsed | (collapsed [, cond=Always]) → — | |
| SetNextWindowFocus | () → — | |
| IsWindowCollapsed | () → bool | |
| SetWindowFontScale | ([scale=1]) → — | |
| GetWindowPos | () → x, y | |
| GetWindowSize | () → w, h | |
| FindWindowRect | (name) → x, y, w, h \| nothing | Any window's place now (before Begin: after this frame's drag) |
| IsWindowFocused | ([flags]) → bool | |
| IsWindowHovered | ([flags]) → bool | |
| IsWindowAppearing | () → bool | false outside a window |
| GetWindowId | () → id | the current window's ImGui id; 0 outside a window |
| WindowUp | (name or id [, frames=1]) → bool | the window was up within the last `frames` frames, drawn or kept by a cached HUD: a liveness check between windows that holds while one is kept (docs/dev-ui.md "Kept windows") |
| SetWindowFocus | ([name]) → — | nil takes focus from every window |

#### Text

| Function | Args → returns | What |
|---|---|---|
| Text | (text) → — | Unformatted |
| TextColored | (r, g, b, a, text) → — | |
| TextDisabled | (text) → — | |
| TextWrapped | (text) → — | |
| SeparatorText | (text) → — | |
| LabelText | (label, text) → — | |
| BulletText | (text) → — | |
| CalcTextSize | (text) → w, h | |
| TextRows | (segments, width) → rows | the rows `stml.lua`'s wrap gives a parsed line at that width, in the font pushed now; draws nothing |
| PushTextWrapPos | ([x=0]) → — | 0 = window edge |
| PopTextWrapPos | () → — | |

#### Widgets

| Function | Args → returns | What |
|---|---|---|
| Button | (label [, w, h]) → bool | |
| SmallButton | (label) → bool | |
| InvisibleButton | (id [, w=1, h=1 [, flags]]) → bool | flags ui.ButtonFlags (EnableNav, MouseButtonLeft/Right) |
| EdgeButton | (id, x0, y0, x1, y1) → bool | Invisible button at a screen rect, reaching to the window edge (resize handles) |
| ImageButton | (id, tex, w, h [, u0, v0, u1, v1]) → bool | A plain Button if tex is invalid |
| Selectable | (label [, selected [, flags [, w, h]]]) → bool | |
| Checkbox | (label, value) → value, changed | |
| SliderFloat | (label, value [, min=0, max=1]) → value, changed | |
| SliderInt | (label, value [, min=0, max=100 [, text]]) → value, changed | text replaces the shown number |
| InputText | (label [, text [, cap=256 [, flags [, {history, tab, moveToEnd, colorSpans}]]]]) → text, changed | history(older)→text, tab(text, shift)→text, colorSpans(text)→{{first, last, {r, g, b, a}}, ...} (hidden-label single-line fields; [dev-ui.md](dev-ui.md)) |
| InputTextWithHint | (label, hint [, text [, cap [, flags]]]) → text, changed | |
| InputTextMultiline | (label [, text [, cap=4096 [, w, h [, flags]]]]) → text, changed | flags limited to ReadOnly and AutoSelectAll |
| CodeEditor | (id [, text [, w, h [, {error_line, read_only, complete}]]]) → text, changed, cursor, active | Lua editor with colours. complete(before) → start, {names} |
| SetClipboardText | (text) → — | Only for a script that may do everything |
| GetClipboardText | () → string | Same restriction |
| SetKeyboardFocusHere | ([offset=0]) → — | |
| SetNavCursorVisible | (bool) → — | |
| BeginCombo | (label, preview [, flags]) → bool | |
| EndCombo | () → — | |
| SetItemDefaultFocus | () → — | |
| ProgressBar | (fraction [, w=-1, h [, overlay]]) → — | |
| ColorButton | (label, r, g, b [, a [, flags [, w, h]]]) → bool | A colour swatch; flags from ui.ColorEditFlags |
| ColorPicker3 / ColorEdit3 | (label, r, g, b [, flags]) → r, g, b, changed | Two functions. No alpha; components 0..1 |
| CollapsingHeader | (label [, flags]) → bool | |
| TreeNode | (label [, flags]) → bool | flags: `ui.TreeNodeFlags` |
| TreePop | () → — | |
| Image | (tex, w, h [, u0, v0, u1, v1 [, r, g, b, a]]) → — | r, g, b, a tint it (white by default). Draws a Dummy if tex is invalid |

#### Layout and cursor

| Function | Args → returns | What |
|---|---|---|
| SameLine | ([offset [, spacing=-1]]) → — | |
| NewLine / Separator / Spacing | () → — | Three functions |
| Dummy | (w, h) → — | |
| Indent / Unindent | ([w]) → — | |
| BeginGroup / EndGroup | () → — | |
| PushID | (string\|number) → — | |
| PopID | () → — | |
| SetNextItemWidth | (w) → — | |
| PushItemWidth, PopItemWidth | (w) → —, () → — | The items between; an extra pop is ignored |
| GetContentRegionAvail | () → w, h | |
| GetCursorPos | () → x, y | Window-relative |
| SetCursorPos | (x, y) → — | |
| GetCursorScreenPos | () → x, y | |
| SetCursorScreenPos | (x, y) → — | |
| GetScrollY / GetScrollMaxY | () → number | |
| SetScrollY | (y) → — | |
| SetScrollHereY | ([ratio=0.5]) → — | |
| PushClipRect | (x0, y0, x1, y1 [, intersect]) → — | Screen pixels. Scripts can pop only their own pushes |
| PopClipRect | () → — | |
| BeginDisabled | ([disabled=true]) → — | |
| EndDisabled | () → — | |
| SetNextItemAllowOverlap | () → — | |

#### Tables

| Function | Args → returns | What |
|---|---|---|
| BeginTable | (id, columns(1..64) [, flags [, w, h]]) → bool | |
| EndTable | () → — | |
| TableNextRow | () → — | |
| TableNextColumn | () → bool | |
| TableSetColumnIndex | (column) → bool | 0-based, returns false without an active row or for an invalid column |
| TableSetupColumn | (label [, flags [, width [, user_id]]]) → — | `user_id` comes back in `TableSortSpecs` |
| TableSetupScrollFreeze | (cols, rows) → — | |
| TableHeadersRow | () → — | |
| TableHeadersRowClicked | () → column\|-1 | Draws the header row. Gives the column clicked this frame |
| TableGetHoveredColumn | () → column\|-1 | |
| TableGetSortSpecs | () → column, ascending \| nothing | Only when the sort changed this frame |
| TableSortSpecs | () → dirty, specs \| nothing | Each sorted column `{ColumnIndex, ColumnUserID, SortOrder, SortDirection}`; leaves the change flag as it is |
| TableSetSortSpecsDirty | (dirty) → — | Marks the sort handled (false) |

#### Tabs, tooltips, popups, menus

| Function | Args → returns | What |
|---|---|---|
| BeginTabBar | (id [, flags]) → bool | |
| EndTabBar | () → — | |
| BeginTabItem | (label [, flags]) → bool | |
| EndTabItem | () → — | |
| BeginTooltip | () → bool | |
| EndTooltip | () → — | |
| SetTooltip | (text) → — | |
| OpenPopup | (id) → — | |
| BeginPopup | (id) → bool | |
| BeginPopupModal | (name [, open [, flags]]) → visible [, open] | A modal popup, opened with `OpenPopup`; ends with `EndPopup` |
| BeginPopupContextItem | ([id]) → bool | |
| BeginPopupContextWindow | ([id]) → bool | Right click on the window off any item |
| EndPopup | () → — | |
| CloseCurrentPopup | () → — | |
| BeginMenu | (label [, enabled=true]) → bool | |
| EndMenu | () → — | |
| MenuItem | (label [, selected [, enabled=true [, shortcut]]]) → bool | |

#### Item and input state

| Function | Args → returns | What |
|---|---|---|
| IsItemHovered | ([flags]) → bool | |
| IsItemClicked | ([button=0]) → bool | |
| IsItemActive | () → bool | |
| IsItemDisabled | () → bool | The last item was drawn disabled |
| IsItemFocused | () → bool | Gamepad nav cursor is on it |
| IsItemDeactivatedAfterEdit | () → bool | |
| GetItemID | () → int | |
| GetItemRect | ([frame]) → x0, y0, x1, y1 | true: the control's own frame, without an outside label |
| IsMouseClicked / IsMouseDoubleClicked / IsMouseReleased / IsMouseDown / IsMouseDragging | ([button=0]) → bool | Five functions. Button 0..4 |
| IsMouseHoveringRect | (x0, y0, x1, y1) → bool | |
| GetMousePos | () → x, y | |
| IsKeyDown | (key) → bool | ui.Key value, or Ctrl/Shift/Alt/Super modifiers |
| IsKeyPressed | (key) → bool | Went down this frame (no repeat) |
| CaptureKeyboard | () → — | Keyboard goes to the UI next frame |
| GetIO | () → {width, height, fps, ctrl, shift, alt, wheel, mouseDX, mouseDY, uiScale, fontRevision, nav_active, nav_visible, typing} | Shared read-only table. Font revision can change within a frame |
| GetTime | () → seconds | On a cached HUD a window that reads it, `GetFrameCount` or `GetIO().fps` is drawn on every refresh (docs/dev-ui.md "Kept windows") |
| Clock | () → seconds | `GetTime`, but a cached HUD still keeps the window: say when what you drew from it changes with `RedrawIn` |
| RedrawIn | (seconds) → — | The window drawing is kept until then at most (`0`: drawn again on the next refresh). The earliest asked wins |
| Seconds | () → int | `GetTime` in whole seconds. A cached HUD still keeps a window that reads it, and draws it again at the next whole second: for a refresh or a timeout counted in seconds |
| GetFrameCount | () → int | the frame number: ImGui's count widened to 64 bits, so it only grows and never wraps |
| MemoFrame | () → int | frame number for a window's private cache. Use `FrameShared` to share read dependencies across windows |
| FrameShared | (key, build) → value | `build()` once a frame for every window asking for `key` (any value but nil; a local table keeps it the module's own), its value shared. A cached HUD keeps a window given the value only while what `build` read is unchanged, as if it had read it itself |
| StateRevision | ([withOwner]) → revision [, owner] | Cache key for setting and script changes. With `true` also returns the settings owner's folder tag, or nil for the pack |
| Invalidate | () → — | Lua state other windows read has changed: every window draws on the next refresh instead of being kept |

#### Drag and drop (string payloads)

| Function | Args → returns | What |
|---|---|---|
| BeginDragDropSource | ([flags]) → bool | |
| SetDragDropPayload | (type, data) → bool | |
| EndDragDropSource | () → — | Only after a BeginDragDropSource that returned true; otherwise nothing |
| BeginDragDropTarget | () → bool | |
| AcceptDragDropPayload | (type) → string\|nil | |
| EndDragDropTarget | () → — | |

#### Style and fonts

| Function | Args → returns | What |
|---|---|---|
| PushStyleColor | (idx, r, g, b, a) → — | idx from ui.Col |
| PopStyleColor | ([n=1]) → — | Pops no more than the window's code pushed |
| PushStyleColors | ({idx,r,g,b,a, …}) → n | Many at once |
| PushStyleVar | (idx, x [, y]) → — | idx from ui.StyleVar |
| PopStyleVar | ([n=1]) → — | Pops no more than the window's code pushed |
| PushStyleVars | ({idx,x,y\|false, …}) → n | |
| GetStyleAlpha | () → number | The style's opacity now, a disabled scope's included |
| GetStyleColor | (col) → r, g, b, a | A style colour (`ui.Col`) as it is now, pushes included |
| PushFont | ([fontIndex=3 [, px]]) → — | EQ UI font 1..6; px (Hailstone): its face at px pixels at UI scale 1, 4 to 64 |
| PushChatFont | ([index=2]) → — | Chat font 0..10. Pop with PopFont |
| PopFont | () → — | Pops no more than the window's code pushed |
| ChatFontSize | ([index=2]) → px | |
| ChatTabStrip | (slot, x, y, width, height, scale, text, muted, accent, shadow [, rolled]) → bool | The modern chat's tab strip (colours as {r,g,b,a}); true when it took a right click. A pack's own chat window `Chat <slot>` only |
| ChatTabMenu | (slot) → — | The chat context menu's rows inside an open popup. A pack's own chat window only |
| ScrollChatTab | (slot, tabSlot, page, pageHeight, follow) → — | Keeps each tab's scroll place in the output child. A pack's own chat window only |

#### Drawing (window draw list, or foreground)

| Function | Args → returns | What |
|---|---|---|
| Foreground | (on) → — | Draw* goes above every window this frame |
| DrawRect | (x0, y0, x1, y1, r, g, b, a [, rounding [, thickness=1]]) → — | |
| DrawRectFilled | (x0, y0, x1, y1, r, g, b, a [, rounding]) → — | |
| DrawRectGradient | (x0, y0, x1, y1, r, g, b, a, r2, g2, b2, a2) → — | Top colour to bottom colour |
| DrawLine | (x0, y0, x1, y1, r, g, b, a [, thickness=1]) → — | |
| DrawCircle | (x, y, radius, r, g, b, a [, thickness=1]) → — | |
| DrawCircleFilled | (x, y, radius, r, g, b, a) → — | |
| DrawTriangleFilled | (x1, y1, x2, y2, x3, y3, r, g, b, a) → — | |
| DrawText | (x, y, r, g, b, a, text [, size]) → — | |
| DrawImage | (tex, x0, y0, x1, y1 [, u0, v0, u1, v1 [, r, g, b, a [, radius]]]) → — | Screen coordinates. Optional corner radius in pixels, zero by default. |

#### Constant tables on `ui` (not functions)

`WindowFlags`, `Cond`, `TableFlags`, `Col`, `StyleVar`, `TableColumnFlags`, `InputTextFlags`, `ComboFlags`,
`ColorEditFlags`, `SelectableFlags`, `Mouse` (Left/Right/Middle), `ButtonFlags`, `Key` (Escape, Enter, arrows, Space, A..Z, "0".."9"),
`TabItemFlags`, `TabBarFlags`, `HoveredFlags`, `TreeNodeFlags`, `SortDirection`. Each holds a subset of ImGui's enum: see `register_ui_api` in `src/ui/lua/lua_imgui.cpp`.

### `hs`

The tables below include `hs.gamepad.*`. The **Cap** column is what a plugin's code needs to call it; `—` means
nothing beyond `ui`. A UI pack's own code may call everything. A refused call does nothing and gives `nil`, with one
line in the log. The list is the catalog in `src/app/lua_ui_api.inc` (applied by `src/app/lua_ui_caps.cpp`); a
function missing from it is taken to act and needs `actions`. `self` means the function checks the caller itself, as each group's note says.

Conventions: `[x]` is optional and `a | b` is one or the other. `name, child` is a stock window's name and a child's
XML name (`"InventoryWindow", "IW_Money0"`). `slot` is a [possessions slot](#inventory-slots) and `bagSlot` a place
in the bag at that slot, from 0. `hs.FirstWornSlot` (0), `LastWornSlot` (22), `FirstBagSlot` (23), `LastBagSlot` (32)
and `CursorSlot` (33) are fields, not functions.

The `hs.UI` services added since are documented in docs/ui-api.md only, with flat names of their own: `UiImage`
(assets), `ItemExpTransfer*` and `ItemDisplay*Transfer` (evolving), `Extension*` (extensions), `UiHook*` (hooks),
`Interface*` (interfaces), `MapPolicy` (map) and `Nameplate*` (nameplates). docs/ui-api-reference.md maps every
flat name to its `hs.UI` one. See [window lists and checked actions](ui-api.md#window-list-conventions)
for row tokens, revisions and which lists include subject identity.

The **item table** that `hs.Item`, `SlotItem`, `BagSlotItem`, `BankItem` and others return is `{name, id, icon,
count, charges, stackSize, stackable, bagSlots, weight, magic, lore, type, size, ac, hp, mana, category, sellable}`,
plus `cooldown` (0..1 of the recast left) on the slot readers while a recast runs.

#### Session and client state (lua_ui.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| InGame | () → bool | A character is loaded | — |
| UiReady | () → bool | In game, or at character select / creation | — |
| GameState | () → int\|nil | 1 char select, 2 char create, 5 in game; nil before | — |
| Name | () → string\|nil | Character name | — |
| SlotName | (slot) → string | Possessions slot name ("Primary", …) | — |
| ClassName | (id [, short]) → string | A class's name as the client shows it, or its short name: the server's where its plugin or script named the class (`set_class_name`) or registered a new one (`register_class`, 17-19), else the stock one | — |
| ClassNamesRevision | () → int | Changes whenever ClassName's answers may have | — |
| Money | () → pp, gp, sp, cp | Carried coin | — |
| Label | (eqType) → text [, r, g, b] | Text a game label with that EQType shows | — |
| AssistMismatch | ([source [, previousName]]) → name \| nil | Main assist target to show when off assist. Sources are auto, raid, raid1, raid2, raid3 and group. See [Assist mismatch](ui-api.md#assist-mismatch). | — |
| Gauge | (eqType) → fraction\|nil, text, value [, r, g, b] | EQType gauge: fraction 0..1, raw value (0..1000 or special negatives), tint for special values | — |
| AltCurrencies | ([showMissing]) → {{name, count, icon, maxStack}} | Alternate currencies in the InventoryWindow list's order | — |
| UiTexture | (file) → tex, w, h \| nil | Texture from uifiles/default | — |
| UiAnimation | (name) → tex, u0, v0, u1, v1, w, h \| nil | First frame of a named installed XML animation, with its authored dimensions | — |
| Option | (name) → int\|nil | Client option value (ui/<pack>/options.lua). `fast_camp_blocked` (read only) is 1 while the server's rules (`[camping] client_fast_camp = off`) or an add-on's `block_fast_camp` turn Fast Camp off; `fast_camp` then reads 0 and SetOption leaves the saved choice alone. Likewise `<option>_blocked` for the QoL tab's options (`qol_npc_level`, `qol_npc_class`, `show_extended_spell_data`, `qol_buff_slot_details`, `qol_map_npcs`, `qol_map_target_line`, `qol_map_click_target`, `qol_map_shift_nav`) is 1 while the server's `[qol]` turns that feature off. `qol_colors` (read only) is a fingerprint of the eight Spell Slot Details colours that changes when any of them does, for a window keeping coloured spell text | — |
| SetOption | (name, int) → — | Change, apply and save a client option | commands |
| OptionChoices | (name) → {string} | Choices the client lists for an option (e.g. "resolution") | — |
| SaveLightTweak | (name) → ok, reason | Keeps the light sliders as they are as a light tweak of the player's own (docs/ui-api.md "Light tweaks") | commands |
| RemoveLightTweak | (name) → ok | Removes one of the player's light tweaks; the sliders stay | commands |
| PlaySoundTest | (name) → bool | Plays one of the Individual Sounds options (`own_footsteps`, `pet_footsteps`, `other_footsteps`, `open_bag`, `open_bank`, `money`, `thunder`, `equip`, `creature_ambient`, `aa_gain`, `level_up`, `beep`: the chosen Beep sound) once at its volume; false for another name | — |
| UiIni | (section, key) → string\|nil | Character UI ini value (over defaults.ini) | — |
| SetUiIni | (section, key, value) → — | Write a UI ini value (saved with the window places, and on a quit or camp) | commands |
| CoolDownColor | () → r, g, b, a | Colour of cool-down rectangles (user colour 0x15f, alpha 0x40) | — |
| DebugScreens | () → {{name, shown, replaced}} | Every stock window model | — |
| DebugTree | () → {} | Stub: always an empty table | — |
| VoiceChat | () → false | Stub: no voice chat | — |

#### Window replacement and layout (lua_ui.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| ReplaceWindow | (name [, sizable]) → shown, x, y, w, h, sized, place | Call every frame from a replacing window. Marks the stock window replaced and gives its INI place. A plugin cannot replace "PluginConsent", "AddonPolicy" nor the dialogs that act when answered (ConfirmationDialogBox, TradeWnd, GiveWnd, QuantityWnd, BazaarConfirmationWnd, GroupInvite, RespawnWnd, LargeDialogWindow, TaskSelectWnd) | — |
| WindowShown | (name) → bool | ReplaceWindow's `shown` alone (also counts as replaced), with no place worked out | — |
| PeekWindowShown | (name) → bool | Read visibility without claiming the window | — |
| TargetIdentity | () → token, meterMatches, context, incarnation \| nil | Display identity of the current in-zone actor and whether its player aggro reading is available | — |
| WindowPlaced | (name, x, y, w, h [, sizable]) → — | Report where the window is this frame, stored in the UI ini | — |
| ShowWindow | (name, show) → — | Show or hide a game window | commands |
| WindowTitle | (name) → string | Title the game set ("" = the XML's) | — |
| WindowClient | (window [, frameW, frameH]) → w, h \| nil | Client size of a window that sizes itself in code | — |
| SizeWindow | (window, w, h [, frameW, frameH]) → — | The user resized such a window | — |
| WindowContextMenu | (name) → taken | Right click on a window: its context menu at the mouse | — |
| TakeWindowMenu | (name) → bool | A context menu's "Window" row asked for this window's menu (once) | — |
| TakeCloseTopWindow | () → bool | Escape (close top window) went down this frame (once) | — |
| ContextMenus | () → bool | Right click may open context menus | — |

#### Stock window children, lists and controls (lua_ui.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| WindowButton | (name, child [, message=1]) → ok | Run the window's handler for that child (3 = buff right-click removes) | actions |
| WindowText | (name, child) → text, set | Text the game set on a child; `set` = window set it | — |
| SetWindowText | (name, child, text) → ok | Type into an edit box | actions |
| WindowList | (name, child) → {{col texts}} | A list's rows as column texts | — |
| ChildShown | (name, child) → bool\|nil | Whether the game shows the child (nil = as XML) | — |
| ChildArt | (name, child, part) → tex,u0,v0,u1,v1 \| false \| animName \| nil | What the child shows now. part "background", "decal" or "spellicon" | — |
| ChildState | (name, child) → enabled, checked, value, count, action \| nil | Button/control state | — |
| ChildGauge | (name, child) → fraction\|nil, text [, r, g, b] | A gauge the window fills itself | — |
| ChildColor | (name, child [, "hover"\|"decal"]) → r, g, b [, a] \| nil | Colour the window set on the child | — |
| ChildTooltip | (name, child) → string | Tooltip the window set ("" none) | — |
| ChildUnder | (name, child) → bool | The window draws this child itself, under the others | — |
| ChildRect | (window, child) → x, y, w, h, relative [, right, bottom] \| nil | Where the window's code placed the child | — |
| ClickChild | (name, child [, button [, outside]]) → ok | Click: "left", "right", "rightdown", "rightheld", "rightup" or "rightupheld" | actions |
| ClickChildAt | (name, child, clientX, clientY [, button]) → ok | As ClickChild, at a client point | actions |
| StmlLink | (name, child, message, data) → ok | An STML `<a WndNotify>` link was clicked (-1 = href) | actions |
| TabPage | (name, child) → index\|nil | Tab box's page (0-based) | — |
| SetTabPage | (name, child, index) → — | Switch the tab page | actions |
| SetSlider | (window, child, value) → ok | Drag the slider to a value | actions |
| ComboInfo | (name, child) → {choices}, selected \| nil | Combo choices and the chosen one (0-based) | — |
| ComboSelect | (name, child, index) → ok | Pick a combo choice (0-based) | actions |
| ListInfo | (name, child) → rows, columns, selected, labels, widths [, multi] \| nil | The optional selection uses zero-based row keys | — |
| ListRange | (name, child, first, count [, known [, into]]) → revision, rows, total \| nil | Up to 256 rows from zero-based first. An unchanged revision returns nil for rows | — |
| ListActivate | (name, child, row, token [, button [, column [, mods]]]) → ok | Check the ListRange token and dispatch a current enabled row | actions |
| ListRow | (name, child, row) → texts, r, g, b [, tex,u0,v0,u1,v1] | Row (0-based). texts.altRight / .comboColumn / .iconColumn / .colors / .disabled (a line the window left disabled) | — |
| ListClick | (name, child, row [, "left"\|"right"\|"double" [, column [, mods]]]) → ok | Click a list row. mods: 1 shift, 2 ctrl | actions |
| ListHeaderClick | (name, child, column) → ok | Click a column header (0-based) | actions |

#### Active tasks and quest journal (lua_ui_progress.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| Tasks | () → tasks | all authoritative active tasks, independent of journal visibility or selection | — |
| TasksRevision | () → revision, selectedId | what `Tasks` would change by, without building it (cheap); both 0 out of game | — |
| OpenTask | (taskId) → bool | selects and opens an existing active task in the journal; false for an unknown ID | `commands` |

`Tasks` returns an array in native task/shared/quest and slot order, plus `selectedId` (0 if none), `revision`
and `requestTimerLeft` (seconds). Each task has `id`, `type` (0 task, 1 shared, 2 quest), `sequence`, `title`,
`duration`, `left` (seconds; 0 when untimed), `description`, `rewards`, `details` (the combined native STML),
`hasRewards`, `rewardSet`, `done`, `total` and `objectives`. It is empty outside the world.

Objectives preserve native group/slot order. A separator is `{separator=true, group}`. A normal entry has
`activityId`, `group`, `separator=false`, `hidden`, `optional`, `done`, `currentZone`, `text`, `status`, `zone`,
`count` and `goal`. Hidden entries have no `count` or `goal`; their undisclosed names and locations are not
available. `currentZone` is false for hidden objectives and those that count anywhere. `group` is the server's
list-group value, not a parent-objective ID or an invented numbered stage. Reading tasks does not select one or
send a request. `OpenTask` changes the journal selection and visibility, not task or tracking state.

#### Spell gems, buffs, cool-downs (lua_ui.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| GemTint | (name, child) → r, g, b, a | Spell gem tint by category | — |
| GemOverlay | (name, child, y0, y1) → top, r, g, b, a \| nil | Gem cool-down rectangle | — |
| GemInfo | (name, child [, into [, y0, y1]]) → t | All gem looks in one call: {shown, tooltip, tex,u0,v0,u1,v1, tintR..tintA, overlay, coolR..coolA, top, left}. `left` gives the recast overlay's remaining milliseconds, or 0 while idle. `reagentsReady` and `reagentText` give [reagent availability](mechanics.md#reagents-on-gems) and carried/required counts, both nil without a check. `into` is filled only when it has no metatable (else a new table) | — |
| ButtonCoolDown | (name, child, y0, y1) → top, r, g, b, a, remainingMs, reuseMs | A button's cool-down rectangle (nil when idle); combat ability buttons add remaining and focus-adjusted reuse ms (0 when idle or unknown). A shared timer's remaining time can exceed this ability's reuse | — |
| BuffSlot | (name, child [, overlays [, removalDetails]]) → spellId, msLeft, name, beneficial, fade [, counter,cr,cg,cb, limit,lr,lg,lb] [, petId, slot] \| nil | Buff on a buff button. msLeft < 0 = permanent. `removalDetails` appends the entity ID and server slot of a removable pet buff, or two nils. | — |
| BuffOverlay | (name, child, "timer"\|"counter"\|"limit") → text, r, g, b \| nil | Overlay text on a buff button | — |
| SpellGemClick | (child [, "left"\|"right"]) → ok | Cast, or forget (right) | actions |

#### Hot buttons and the cursor (lua_ui.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| HotButton | (name, child) → kind, label [, tex,u0,v0,u1,v1] | kind "spell", "item", "button" or "empty" | — |
| HotButtonFace | (name, child) → {color={r,g,b}, lua, running, enabled, cooldown, overlay, tooltip} \| nil | A social's face extras | — |
| HotButtonChecked | (name, child) → bool | Drawn pressed (a pet command that is on) | — |
| HotButtonState | (name, child [, y0, y1]) → {checked, left, cooldown, top, color, tint} \| nil | Check and cool-down state | — |
| HotButtonInfo | (name, child [, into [, y0, y1]]) → t | HotButton + Face + State in one table (kind, label, tex…, social, color, lua, running, enabled, socialSlot, faceCooldown, overlay, tooltip, state, checked, left, cooldown, top, tint, iconAlpha). `unavailable` is true for a Slam binding the current form cannot use. `stackCount` is the carried total for a stackable item link, the current stack for an inventory-slot shortcut, or nil. `into` as GemInfo's | — |
| ClickHotButton | (name, child [, "left"\|"right"\|"rightheld" [, x, y]]) → ok | Use the button, or open its menu (at x, y) | actions |
| PickUp | (window, child [, row]) → ok | Drag from a child: its hotbutton goes on the cursor | actions |
| PressButtonFrom | (window, child [, row]) → ok | Run the hotbutton a drag would make (a pad's "use"). Not for hot bars | actions |
| HoldingButton | () → bool | A hotbutton is on the cursor | — |
| ClearCursorButton | () → — | Drop the cursor's hotbutton | actions |
| CursorAttachment | () → {icon, iconRect, rect, quantity, font, spell, coin, …} \| nil | What the mouse carries. Images are {texture,u0,v0,u1,v1}, rects are {x,y,w,h}. Money on the cursor has `coin` (0 pp .. 3 cp) and its count in `quantity`, and no `icon` | — |

#### Items, bags, item jobs, item preview (lua_ui.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| Item | (slot [, bagSlot]) → item\|nil | Item table for a possessions slot | — |
| ItemIcon | (icon) → tex,u0,v0,u1,v1 \| nil | Item icon cell | — |
| ClickSlot | (slot, bagSlot\|nil, "left"\|"leftheld"\|"right"\|phase [, outside]) → ok | Game slot logic: pick up, drop, swap, split, use | actions |
| HasSlot | (slot, bagSlot\|nil) → bool | ClickSlot can act there now: in game, a possessions slot 0..33, and with bagSlot a place inside the bag that general slot holds (empty places count) | — |
| SlotItem | (name, child) → item\|nil | Item in a window's item slot (loot, bank, trade…; `MerchantWnd` `ItemList:<row>` a merchant's row, `ItemDisplayWindow` `Hailstone_Item` the shown item) | — |
| LookupTraderItem | (slot) → ok | Opens Bazaar Search and submits a name query for an occupied 0-based Trader slot. Returns false when Trader is closed, the item is unavailable, or a search is already running. | actions |
| BagInfo | (bagWindow) → name, slots, combine, where, slot \| nil | "Pack1".."Pack10" (general slots 23..32), "BankPack1".."BankPack24", "SharedBankPack1".."SharedBankPack2" or "WorldContainer". where: "inventory", "bank" or "other" | — |
| BagSlotItem | (bagWindow, index) → item\|nil | Item in a bag slot (0-based) | — |
| BagSlotClick | (bagWindow, index [, button [, outside]]) → ok | Slot logic on a bag slot | actions |
| PlaceClick | (place, "left"\|"open") → ok | Slot logic at a place string "i:29:3" / "b:0:2" | actions |
| FindItems | (where, text) → count, slots, {{item, place, bag}} | Search "inventory", "bank" or "all" by name | — |
| InventorySpace | () → free, total | Empty places in general slots and bags | — |
| SortItems | (where, mode [, {locked, filters}]) → err\|nil | "sort", "stack" or "tidy" an inventory, bank or bag | actions |
| SellJunk | ({itemId…}) → err\|nil | Sell those ids to the open merchant | actions |
| ItemJob | () → done, total, mode, where \| nil | The running item job | — |
| StopItemJob | () → — | Stop it | actions |
| ItemPreview | () → {open, show, name, onPlayer, serial} \| nil | Object preview window state | — |
| ItemPreviewImage | (w, h [, view]) → tex\|nil | The preview's 3D view for this frame. Use `"marketplace"` or `"armor_dye"` for those windows. | — |
| ItemPreviewControl | (what [, x [, y [, view]]]) → — | "rotate", "pan", "zoom" or "reset" the preview camera | — |

#### Parcels (lua_ui.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| Parcels | () → parcels, claiming, busy, sending, picked, money \| nil | Parcels at the open parcel merchant: {{slot, item, from, note, sent}}. money {coin, amount, serial} | — |
| RetrieveParcel | (slot) → — | Take one parcel | actions |
| ClaimAllParcels | () → — | Take them all in turn | actions |
| SendParcel | (to, note, count [, place]) → err\|nil | Send the picked item (or the item at `place`) | actions |
| SendParcelMoney | (to, note, pp, gp, sp, cp) → err\|nil | Send money | actions |

#### Menus (lua_ui.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| CascadeMenus | () → {{x,y,w,h, items={{kind,text,rect,icon,decalW,decalH,textX,enabled,arrow,arrowRect,background}}}} | Open EQ-button menu and submenus | — |
| CascadeClick | (menu, item) → — | Click an item (1-based) | actions |
| CascadeHover | (menu, item) → — | Hover an item | — |
| CascadeClose | () → — | Close the cascade | — |
| GameMenus | ([scale [, width [, row_height [, separator_height]]]]) → {{x,y,w,h, rows={{text,r,g,b,check,enabled,separator,submenu}}}} | Open context menus. Optional pixel dimensions override the scaled text width and row sizes for fixed-size packs. | — |
| GameMenuClick | (menu, row) → — | Menu 1-based, row 0-based | actions |
| GameMenuHover | (menu, row) → — | Hover a row | — |
| GameMenuClose | () → — | Close the menus | — |

#### Compass (lua_ui_misc.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| CompassStrips | () → left1, left2, w, degrees \| nil | Compass strip offsets and the shown heading | — |
| CompassMarkers | () → {x…} | Window x of the client's compass points | — |

#### Bank and trade (lua_ui_exchange.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| BankItem | (slot [, bagSlot [, shared]]) → item\|nil | Bank (or shared bank) slot item | — |
| BankSlotClick | (slot, bagSlot\|nil, button [, shared]) → ok | Slot logic in the open bank ("left", "rightup", "rightheld") | actions |
| CursorCoin | () → button, amount \| nil | Coin on the cursor (0 pp .. 3 cp) | — |
| TradeState | () → {npc, partner, requested, open, myReady, theirReady} \| nil | Open trade or give window | — |

#### Inventory manager (lua_ui_inventory_manager.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| AllItems | () → {{item, place, where, slot, sub, bag, kept, stale}} | Everything worn, carried, banked and shared. item has extra fields (value, noTrade, temporary, attuned, reqLevel, recLevel, equipSlots, tradeskill, augment, usable, tribute, noDestroy, stats). stale: a banked row from the bank as last seen (hs.BankSeen), not in reach | — |
| ItemsRevision | () → inv, keep, sell | Change counters (sell since UI API 1.23) | — |
| BankSeen | () → live, age | live: the bank's rows are the bank as the server has it now; else they are the copy as last seen at a bank, age seconds ago (nil: never seen) | — |
| ItemKept | (id) → bool | Item is marked Keep | — |
| SetItemKept | (id, name, on) → — | Mark or unmark every copy as Keep | actions |
| SetItemsKept | ({{id, name}…}, on) → — | SetItemKept for many items at once, with one write (up to 4096) | actions |
| ItemSellMarked | (id) → bool | Item is marked Sell (UI API 1.23) | — |
| SellMarkedItems | () → {id…} | Every item id marked Sell, in id order | — |
| SetItemSellMarked | (id, name, on) → stored | Mark or unmark every copy as Sell; a kept item is not marked. stored: kept for the character (false before one is in the world) | actions |
| SetItemsSellMarked | ({{id, name}…}, on) → stored | SetItemSellMarked for many items at once, with one write (up to 4096; name optional) | actions |
| ItemStats | () → {{key, label}} (array pairs) | Stats the window filters and sorts by | — |
| BulkItems | (mode, {place…} [, dry [, details]]) → count, err\|nil [, asked\|plan] | Bulk "sell", "destroy", "tribute" or "withdraw" (bank to your packs, never equipped). Keep excludes items except for withdrawal. With dry and details both true, the third result lists eligible places in job order. A destroy asks the client's confirmation first (count, nil, true) unless Fast Item Destroy is on, in a window of the client's own that no script can answer | actions |
| TakeItemSearch | () → text\|nil | /finditem's search, once | — |
| AugmentRevision | () → revision, request | Owned augment snapshot and window request counters | — |
| AugmentItems | () → snapshot | Owned [sockets and augments](ui-api.md#augment-finder-and-optimizer) and the selected socket or search | — |
| AugmentMatches | (revision, socket [, filter, sort, query]) → matches, counts | Ranked fits, or all locations for socket zero | — |
| AugmentPlan | (revision, goal, bank, removals, pins) → plan | Poll a read-only plan for worn gear, no result while pending | — |
| InspectAugment | (revision, index) → ok | Show the augment's item display | actions |
| OpenAugments | ([query]) → ok | Open All augments | commands |

#### Abilities (lua_ui_abilities.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| Disciplines | () → {{index, spell, name, icon, level, endurance, mana, reuse, remaining, timer}} | Combat abilities list | — |
| UsableSkills | () → {{id, name, combat, remaining}} | Skills the Actions window takes | — |
| UseSkill | (id) → ok | Use a skill as its hot button does | actions |

#### Ability book (lua_ui_abilitybook.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| AbilityBook | () → {{key, kind, id, name, icon, spell, classes, level, rank, maxRank, endurance, mana, timerKind, timer, reuse, remaining, ready, description, combat, autoable, beneficial, buff, buffOn, favorite}} | Every usable ability (AA, disc, skill) | — |
| AbilityBookState | () → {classes={{id,name}}, autoskill={on, allowed, held, list={{key, endurance, mana, targetHp, targetHpAbove, selfHp, when, keepBuff}}}} | Book and autoskill state | — |
| AbilityBookUse | (key) → ok | Use the ability | actions |
| AbilityBookFavorite | (key, on) → — | Toggle favourite | commands |
| AbilityBookAutoskill | (key, on) → — | Add to or remove from the autoskill list | commands, actions |
| AbilityBookAutoskillMove | (key, delta) → — | Move in the list (-1 / +1) | commands |
| AbilityBookAutoskillRule | (key, endurance, mana, targetHp, targetHpAbove, selfHp, when, keepBuff) → — | Set an entry's rule | commands, actions |
| AbilityBookAutoskillEnable | (on) → — | Autoskill master switch | actions |

#### Achievements and rewards (lua_ui_achievements.cpp, lua_ui_rewards.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| Achievements | ([catalogToken, stateRevision]) → table\|nil | Received catalog, own state, totals and comparison status; matching tokens omit unchanged tables | — |
| Achievement | () → table\|nil | Current own or linked detail, including its revision | — |
| AchievementOpen | (catalogToken, definitionIndex) → accepted, reason | Select one of your achievements by its received zero-based index | commands |
| AchievementRefresh | () → accepted, reason | Explicitly request a fresh catalog and state | actions |
| AchievementCompare | () → accepted, reason | Compare the nearby targeted player | actions |
| AchievementClearCompare | () → accepted, reason | Clear the comparison; retire a reply still in flight | commands |
| AchievementReward | (catalogToken, definitionIndex) → accepted, reason | Open the selected achievement's server-provided rewards | actions |
| AchievementLink | (catalogToken, definitionIndex) → accepted, reason | Insert the selected achievement link into chat composition | chat |
| RewardSelection | ([pendingRevision, previewRevision]) → table\|nil | Separate pending and preview lanes; matching revisions omit unchanged tabs | — |
| RewardSelectionClaim | (revision, tabToken, wireOption) → accepted, reason | Confirm a received pending choice; previews cannot claim | actions |
| RewardSelectionInspect | (lane, revision, tabToken, wireOption, entryId, itemId) → accepted, reason | Explicitly request a received reward item's details | actions |
| RestorePendingRewards | () → accepted, reason | Request pending rewards without retrying a claim | actions |
| RewardSelectionClose | (lane) → accepted, reason | Close the pending or preview lane | commands |

Catalog, state, detail, lane-revision and tab tokens are opaque decimal strings: pass them back unchanged, never
through `tonumber`. Definition indices and wire ids are unsigned 32-bit integers. `lane` is `"pending"` or
`"preview"`. Getters and drawing are passive; an accepted action means it was admitted to transport, not that the
server granted a reward. The full table shapes and cache rules are in [docs/dev-ui.md](dev-ui.md), under the
achievement and reward-selection APIs.

#### Spell book and spell sets (lua_ui_spellbook.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| SpellBook | () → {{slot, id, name, icon, level, mana, endurance, castTime, recastTime, recoveryTime, range, aeRange, duration, beneficial, targetType, skill, skillName, category, categoryName, subcategory, subcategoryName, resist, deletable, gem}} | Every scribed spell | — |
| SpellBookState | () → {open, sitting, sittingOrMounted, gems, usableGems, memorizing={gem,spell}, settingSet, scribing, cursorSpell, holdingScroll, swapSlot} | Book state. `sittingOrMounted` reports whether the posture permits memorizing or scribing. | — |
| SpellIcon | (icon) → tex,u0,v0,u1,v1 \| nil | Spell icon cell | — |
| SpellBookClick | (slot) → ok | Stock book click: scribe, or spell to cursor | actions |
| SpellBookSwap | (slot) → — | Quick right click: pick up or swap book slots; nothing is sent while a swap or delete is unanswered (the pick stays) | actions |
| SpellBookDelete | (slot, spellId) → ok | Ask the server to delete that spell from the book slot; false when nothing was sent (refused, including while a swap or delete is unanswered, or not sent) | actions |
| SpellBookMemorize | (slot, gem) → — | Memorize into an empty gem (0-based) | actions |
| ShowSpell | (id [, temporary]) → — | Open the spell display window | commands |
| SpellDetails | (id) → title, stml \| nil | Spell display text | — |
| DisplaySpellId | (n) → spellId\|nil | Spell id of the nth open spell display (1-based) | — |
| DisplayItemData | (n) → {id, icon, name, lore, value, stackCount, damage, delay, itemType, favor, scrollSpell, focusSpell, procSpell, procRate, procLevel, wornSpell, clickSpell} \| nil | nth open item display's data (`stack_count` and `item_type` are kept too); the spell fields are its effects' spell IDs, 0 for none; `procRate` is the proc's rate modifier and `procLevel` the level it needs to proc, both 0 without a proc | — |
| SpellSets | () → {{name, inUse, spells={id\|-1 ×12}} ×10} | Spell sets | — |
| SaveSpellSet | (name [, spells]) → n\|nil | Save the gems (or the given spells) as a set | commands |
| EditSpellSet | (n, name, spells) → n\|nil | Rename a set and replace its spells | commands |
| MemorizeSpellSet | (n) → ok | Memorize set n (1-based) | actions |
| DeleteSpellSet | (n) → — | Delete set n | commands |

#### Character stats and /who (lua_ui_stats.cpp, lua_ui_social.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| CharacterStats | () → {hpRegen, manaRegen, enduranceRegen, hpRegenBase, manaRegenBase, enduranceRegenBase, maxHp, maxMana, maxEndurance, maxHpBase, maxManaBase, maxEnduranceBase, ac, defense, weight, maxAir, maxLevel} \| nil | Computed stats that no label shows | — |
| WhoResults | () → count, {{name, level, class, race, raceName, guild, zone, anonymous, roleplay, afk, linkdead, trader, buyer, offline, line}} | Last /who reply | — |

#### Chat windows (lua_ui_chat.cpp)

`slot` is a chat window, 1..32.

| Function | Args → returns | What | Cap |
|---|---|---|---|
| ChatWindows | ([into]) → {{slot, title, windowTitle, main, tells, tab, select, tellsIn, lastMessage, tabs={{slot, title, unread, tell, scrollbar, flash, flashColor, highlighted}}}} | Shown chat windows. `lastMessage` gives the latest live message sequence across the window's tabs (initially 0). `into` is refilled in place (its records are reused at the next call) | — |
| ChatText | (slot [, version [, names [, stamps [, incremental]]]]) → version [, lines [, reset, count]] | STML lines of the tab that is up. The incremental form gives only the new lines | — |
| ChatInfo | (slot) → font, active, default, scrollbar, here | Tab font, active, default channel, scrollbar, Always Chat Here | — |
| ChatSubmit | (slot, text) → — | Send a typed line (goes through the command filter, so the caller's caps apply). Plugin code's line stays out of the input history and does not activate the window | — |
| ChatTakeFocus | (slot [, typed]) → text, replace \| nil | Text for the input when a chat key fires (Link All too). Nil to plugin code | — |
| ChatHistory | (slot, older) → text\|nil | Step through lines sent before. Nil to plugin code | — |
| ChatCycleReply | (text, back) → text\|nil | Tab / Shift+Tab reply cycling | — |
| ChatReplyNames | () → {names} | The players to reply to, newest first (the Reply to... menu's); the reply index stays | — |
| ChatPage | (slot) → -1\|1\|nil | PageUp / PageDown for this window, once. Nil to plugin code | — |
| ChatLink | (slot, message, data) → — | A link clicked in the output (27 item, 1001 name, 1002 achievement). An item link's data in ChatText's STML is `x` and the tag as hex, so the sender's text cannot add markup; a raw tag is taken too | commands |
| ChatLinkColors | () → item, achievement | The two chat link colors as `0xRRGGBB`. Say links use the item color. | — |
| ChatActivate | (slot) → — | Make it the active window | commands |
| ChatMenu | (slot[, modern]) → — | Opens the window's full menu at the mouse. With true, uses the Modern menu for a logical tab slot. | — |
| ChatSetAlwaysHere | (slot, on) → — | Always Chat Here | commands |
| ChatNewWindow | ([title]) → slot\|nil | New chat window | commands |
| ChatCloseWindow | (slot) → — | Close a window and its tabs (not the one holding Main Chat) | commands |
| ChatNewTab | (slot [, title]) → tab\|nil | New tab in this window | commands |
| ChatCloseTab | (slot, tab) → — | Close one tab; its channels go back to Main Chat (Main Chat itself stays) | commands |
| ChatSplitTab | (slot, tab) → slot\|nil | Give a tab a window of its own | commands |
| ChatJoinTab | (slot, tab, targetSlot) → bool | Move a tab to another window | commands |
| ChatReorderTab | (slot, tab, delta) → bool | Move a tab left (negative) or right | commands |
| ChatCombineTabs | (targetSlot) → count | Move every other window's tabs into this one | commands |
| ChatSetWindowTitle | (slot, title) → bool | Rename the window (apart from its tabs) | commands |
| ChatSetTabFlash | (slot, tab, on) → bool | A background tab flashes for new lines | commands |
| ChatSetTabFlashColor | (slot, tab [, rgb]) → bool | Its colour, 0xRRGGBB; nil for red | commands |
| ChatSetTabScrollbar | (slot, tab, on) → bool | The tab's output scrollbar | commands |
| ChatSelectTab | (slot, tab) → — | Bring a tab up | commands |
| ChatSetTitle | (slot, title [, tab]) → — | Rename the tab that is up, or the given one | commands |
| ChatFilters | (slot) → {{id, group, name, on, menu, parent}} | Route rows for the tab; menu and parent are stable group IDs | — |
| ChatFilterGroups | () → {{id, parent, name}} | Filter menu hierarchy; parent 0 is the root | — |
| ChatSetFilter | (slot, id\|groupName, on) → — | Route a channel here or back to main | commands |
| ChatSetFont | (slot, font) → — | Tab font index | commands |
| ChatTimestamps | (slot) → format | The timestamp format of the tab that is up (`off`, `12h-seconds`, `24h-minutes`, `24h-seconds`), for ChatText's `stamps`. A tab with none of its own follows the pack's old shared `chat.timestamps` | — |
| ChatSetTimestamps | (slot, format) → — | The tab's own timestamp format (`true` and `"1"` are `24h-seconds`, anything else off), kept in the UI ini | commands |
| ChatFontFace | (slot) → face | The font face of the tab that is up, a family of the UI font list; `""` for the UI's own | — |
| ChatSetFontFace | (slot, face) → — | The tab's own font face (`""` or nil: the UI's), kept in the UI ini | commands |
| ChatDefaultChannels | () → {names} | Channel menu items (0-based order) | — |
| ChatSetDefault | (slot, index) → — | Default channel for the tab | commands |
| ChatClear | (slot [, tab]) → — | Empty the tab that is up, or the given one | commands |
| ChatTellWindows | () → bool | Tells open a window per player | — |
| ChatSetTellWindows | (on) → — | Set that | commands |
| ChatHitModes | () → {{id, name, mode, modes={names}}} | 1..6 melee, 7 ALL, 8 direct spell damage, 9 DoT damage, 10 healing, 11 HoT healing; ALL mode is -1 when mixed | — |
| ChatSetHitMode | (index, mode) → — | Indices above; 0 Normal, 1 Abbreviated, 2 Number Only (Miss Only for melee misses); 7 sets all categories | commands |

#### Hot bars and icon selection (lua_ui_hotbar.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| IconSelectionIcons | () → first, last, selected | Icon selection window's page | — |
| IconSelectionIcon | (n) → tex,u0,v0,u1,v1 \| nothing | Icon n of the window's type | — |
| HotBarSetting | (bar, name) → value | Bar 1..10: "PercentSize", "ShowKeyMap" or "ShowSpinner" | commands |
| HotBarMenu | (bar [, x, y]) → ok | The bar's window menu | — |

#### Social editor (lua_ui_socialedit.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| OpenSocialEditor | (index) → — | Open the social editor on social 0..119 | commands |
| SocialEditorSocial | () → n\|nil | Social the editor is open on | — |
| SocialLine | (text) → {pause, timers, command, kind, name} | How a press runs a line | — |
| SlashCommands | (prefix) → {"/cmd"…} | Game commands that start with the prefix | — |
| PressSocial | (n) → ok | Press social n | actions |
| CurrentSocial | () → n\|nil | Social a press is running | — |
| StopSocial | () → — | /stopsocial | actions |

#### Lua socials (lua_ui_luasocial.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| LuaSocialRules | () → {mode, caps, press_commands, faces} | Server's rules for Lua socials | — |
| LuaSocial | (n) → {name, color, lines, lua, press, face, running, hash, rules} \| nil | A social | — |
| SetLuaSocial | (n, {name, color, press, face [, lines]}) → ok | Save a social | commands+actions |
| LuaSocialFace | (n) → {label, color, cooldown, overlay, enabled, tooltip, error} \| nil | Face of a Lua social | — |
| LuaSocialDryRun | (n [, t [, mods]]) → {ok, lines, error, mode} | Commands a press would send | commands+actions |
| PressLuaSocial | (n) → ok | Press it | actions |
| StopLuaSocial | (n) → ok | Stop it | commands |
| LuaSocialExport | (n [, t]) → text | Share text | — |
| LuaSocialImport | (text) → t \| nil, why | Parse share text | — |
| LuaComplete | (before) → start, {names} | Editor completion | — |
| LuaSocialEditRequest | () → n\|nil | A social the editor was asked to open (taken once). Nil to plugin code | — |
| OpenLuaSocialEditor | (n) → — | Open the Lua social editor | commands |
| FreeSocial | () → n\|nil | First empty social | — |
| SocialToCursor | (n) → ok | Social as a hot button on the cursor | actions |
| SocialColors | () → {{r,g,b} ×20} | Social colours | — |

#### Map, atlas and zones (lua_ui_map.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| DrawMap | (x0, y0, x1, y1 [, hovered [, scale]]) → — | Draw the stock map into a rectangle | — |
| MapZoom | (steps) → — | Mouse wheel zoom | — |
| MapMouseDown | () → — | Left button down on the map (pan, edit, lasso) | — |
| MapMouseUp | () → — | Left button up | — |
| MapPanReset | () → — | Re-centre | — |
| MapRightClick | (x, y) → — | Right click: find path to that point | commands |
| DrawMinimap | (cx, cy, radius, range [, rotate]) → ndx, ndy [, px, py, scale] | Circular minimap | — |
| DrawZoneMap | (x0, y0, x1, y1, zoom [, cx, cy [, labels]]) → scale, cx, cy [, px, py] | North-up zone map | — |
| DrawAtlas | (x0, y0, x1, y1 [, scale]) → — | Atlas page with links | — |
| FindMapLocation | (x, y) → — | Find path to a map point | commands |
| FindPathShown | () → bool | A find path is shown | — |
| EndFind | () → — | End the find path | commands |
| ZoneName | ([with_entry]) → long, short [, entry] | Current zone. Pass `true` for the zone entry counter, which is nil outside the world. | — |
| GameTime | () → hour, minute \| nothing | Game clock; nothing in Luclin's zones and the Plane of Time, where the time cannot be told | — |
| MapAutoZ | ([on [, above [, below]]]) → on, above, below | Auto Z setting (get or set) | commands |
| MapAutoZHide | ([hide]) → hide | Hide what Auto Z would fade (get or set, default false) | commands |
| MapBreadcrumbTrail | ([on]) → on | Show a fading trail of recent movement on the zone map and minimap (get or set, default false) | commands |
| AtlasIndex | () → {pages={{file,title,parent}}, zones={{zone,name,page,x0,y0,x1,y1,id,expansion,allowed}}} | Atlas index | — |
| AtlasPageData | (file) → {width, height, background, bgw, bgh, images, labels, links, errors} \| nil | One atlas page | — |
| AtlasTexture | (file) → tex, w, h \| nil | Atlas picture | — |
| ZoneLinks | () → server, zones, limit [, expansion] | Zone connectivity known (asks the server once) | — |
| ZoneRoute | (to [, from]) → {{id, zone, name, expansion}…, assumed} \| nil | Fewest-zone route | — |
| ZoneExits | () → {{id, zone, name, expansion, x, y, x0, y0, x1, y1}} | Current zone's zone lines | — |
| ZoneExitWalk | (zone) → x, y \| nil | /nav walk through the nearest line to `zone` | move |
| ShowZoneMap | ([zone]) → — | Map window shows another zone (or own) | — |
| MapZoneShown | () → long, short, own | Zone the map shows | — |

#### Item comparison (lua_ui_compare.cpp)

The item against what the player wears (docs/item-compare.md). `c` = {usable, whyNot, notes, slots = {{slot, slotName, current, verdict, score, changes = {{key, name, before, after, delta, weight}}, weaponBefore, weaponAfter, gained, lost}}}, the best swap first; nil for no comparison.

| Function | Args → returns | What | Cap |
|---|---|---|---|
| CompareItem | (slot [, bagSlot]) → c\|nil | An item carried (nil for a worn one) | — |
| CompareSlotItem | (window, child) → c\|nil | The item in a window's item slot (as SlotItem) | — |
| CompareBagSlotItem | (bagWindow, index) → c\|nil | The item in a bag window's slot | — |

An item display's stat rows name the stat each shows: `hs.Text("ItemDisplayWindow", "IDW_Row<r>Col<c>Key")` (Hailstone's child; the stock window has none) is the row's `key` in `changes` (`"ac"`, `"str"`, `"svFire"`, ...), `""` for a row with no such stat (size, weight, damage). The packs draw each change beside its row's value with it.

#### Find window (lua_ui_find.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| FindNpcs | ([search]) → {{id, name, subtitle, category, label, x, y, z, distance, quests}} | Useful NPCs, nearest first | — |
| FindCategories | () → {{key, label}} | Categories in order | — |
| FindNpcTarget | (id) → ok | Target the NPC | target |
| FindNpcPath | (id) → ok | Guide path to it | commands |
| FindNpcWalk | (id) → ok, why | Walk there (/nav) | move |
| FindOpen | ([open]) → bool | Find window state (get or set) | commands |

#### Gamepad: `hs.gamepad.*` (lua_ui_gamepad.cpp)

| Function | Args → returns | What | Cap |
|---|---|---|---|
| gamepad.connected | () → bool, name | Pad connected | — |
| gamepad.type | () → "xbox"\|"playstation"\|"nintendo"\|"generic" | Pad family | — |
| gamepad.down | (button) → bool | Held | — |
| gamepad.pressed | (button) → bool | Went down this frame | — |
| gamepad.released | (button) → bool | Went up this frame | — |
| gamepad.axis | (name) → number | Stick -1..1, trigger 0..1 | — |
| gamepad.mode | () → "game"\|"menu"\|"cursor" | Current mode | — |
| gamepad.set_mode | (mode) → mode | Set the mode | commands |
| gamepad.cross_set | () → 0..3 | None, LT, RT, LT+RT | — |
| gamepad.cross_slot | (set, slot) → bar, button \| nil | Cross slot binding | — |
| gamepad.set_cross_slot | (set, slot, bar, button) → ok | Rebind a cross slot | commands |
| gamepad.glyph | (button) → string | Pad's label for a button | — |
| gamepad.binding | (input) → action\|""\|nil | Action bound to an input | — |
| gamepad.set_binding | (input [, action]) → ok | Bind (nil or "" = default) | commands |
| gamepad.setting | (name) → number\|nil | gamepad.* setting | — |
| gamepad.set_setting | (name, value) → ok | Set and save to hailstone.ini | commands |
| gamepad.rumble | (low, high, ms) → ok | Rumble | — |
| gamepad.request_focus | (window) → — | Menu mode, ImGui focus on that window | commands |
| gamepad.drop_cursor | () → ok | True when prompting or sending a drop request | actions |
| gamepad.request_drop_cursor | () → status | `empty`, `refused`, `confirm` or `sent`. A local result before any server reply | actions |
| gamepad.takes_b | () → — | A window closes itself on B this frame | — |

#### Plugins (lua_ui_plugins.cpp)

`self`: from a plugin's code these reach only that plugin's own entries. PluginConsent, AnswerPluginConsent,
AddonPolicy and AddonPolicyAction are refused to plugin code (nil / false).

| Function | Args → returns | What | Cap |
|---|---|---|---|
| Plugin | (name) → p\|nil | Plugin object: p.name, p.owner, p.f() calls, p.call('f') | self |
| PluginOptions | () → {{plugin, owner, name, label, min, max, value, section}} | Add-on options. `section` is always a string and is empty when omitted. | self |
| SetPluginOption | (plugin, name, value) → — | Set a plugin option | self |
| PluginHasFunction | (plugin, name) → bool | Check for a callable export without invoking it | self |
| PluginMenu | () → {{plugin, owner, label, command, token}} | Plugin menu entries (a plugin's own alone) | self |
| PluginMenuActivate | (token) → ok | Dispatch the observed entry while its registration is current | self |
| PluginMenuClick | (i) → — | Run entry i of PluginMenu's list as its owner | self |
| PluginConsent | () → {server, serial, warning, plugins={{name, file, size, sha256, short}}} \| nil | Pending consent question for the server's compiled plugins | self |
| AnswerPluginConsent | (true\|false\|nil, serial) → ok | Answer the question with that serial (nil = ask later); false when it is not the one pending, or the caller is not the shipped interface's own code | self |
| AddonPolicy | () → {serial, message, can_retry} \| nil | A server's required add-on that failed in the world; the same table until the failure changes. nil to plugin code and to an interface Hailstone does not ship | self |
| AddonPolicyAction | ("retry", serial) → ok | The player's Retry: the failed required add-ons are tried again once. False when stale or not retriable; the client's own interface's file only | pack |

#### Scripts (lua_ui_scripts.cpp)

`self`: Run, Stop, Pause and Autorun are refused to plugin code. Scripts gives plugin code only the row of a script
named as its tag, and no folders.

| Function | Args → returns | What | Cap |
|---|---|---|---|
| Scripts | ([rescan]) → {{name, status, error, found, allowed, why, server, kept, autorun, caps}}, {folders, autorun} | Scripts window list | self |
| ScriptRun | (name [, args]) → ok [, why] | Run a script | self |
| ScriptStop | (name) → ok | Stop | self |
| ScriptPause | (name) → ok | Pause | self |
| SetScriptAutorun | (name, on) → ok | Character autorun | self |

#### In-game browser (lua_ui_web.cpp)

`self`: plugin code needs the 'web' permission and reaches its own tabs only. WebOpenExternal works only from the
player's own windows.

| Function | Args → returns | What | Cap |
|---|---|---|---|
| WebAvailable | () → bool | Browser helper is usable | self |
| WebOpen | (url [, w, h]) → tab \| nil, why | New tab | self |
| WebTabs | () → {tab} | Caller's tabs | self |
| WebState | (tab) → {url, title, loading, canBack, canForward, closed, why} \| nil | Tab state | self |
| WebNavigate | (tab, url) → true \| false, why | Navigate | self |
| WebNav | (tab, "back"\|"forward"\|"reload"\|"stop") → — | Navigation | self |
| WebClose | (tab) → — | Close | self |
| WebView | (tab, w, h) → hovered | Draw the page, give it the input | self |
| WebText | (tab, text) → — | Type text into the page | self |
| WebEval | (tab, script) → ok | Run JS | self |
| WebPost | (tab, message) → ok | Call window.hailstone.onmessage | self |
| WebMessages | (tab) → {strings} | Page posts since the last call (plugin tabs only) | self |
| WebOpenExternal | (url) → ok | Open in the system browser (http(s)) | self |

#### Pre-game: login, server and character select, creation (lua_ui_pregame.cpp)

`self`: these give nil / false to plugin windows (`plugin_window()`). The views take a `[revision]` argument and
return `true` while nothing changed. Reading a view draws that screen in the client's place.

| Function | Args → returns | What | Cap |
|---|---|---|---|
| LoginScreen | ([revision]) → view\|true\|nil | Login view: revision, busy, status, sessionTicketAvailable (no token value), servers, accounts, characters, gameFolders, addons{…} and more (the comment in src/app/lua_ui_pregame.cpp lists them) | self |
| LoginSet | (field, value) → —; ("sceneArea" [, x0, y0, x1, y1, middleX, minDistance, pitch, emitterGap]) → — | Edit a login field ("name", "host", "port", "username", "password", "ui", "remember", …); "sceneArea" is the area free of cards and air for the character scene, in 0..1 of the window (without numbers: none), with optional middleX (0..1, within the area), minDistance (1..4, default 1.3), pitch (-30..10 degrees, default -4) and emitterGap (0..10 units, default 2) | self |
| LoginCrest | () → texture, w, h\|nil | The Hailstone crest (`icons/hailstone-crest.png`); nil when missing or off the login screen | self |
| LoginDo | (action [, arg [, value]]) → ok | Login buttons: "login", "resume_token" (consume a returned token for this endpoint), "quit", "play", "select", "save", "delete", update* and addon* actions, … | self |
| ServerSelect | ([revision]) → {revision, busy, status, server, servers={{name, status, canJoin, favorite}}, selected, last, addonHint}\|true\|nil | Server select view | self |
| ServerSelectDo | (action [, i]) → ok | "select", "play", "favorite" or "back" | self |
| CharacterSelect | ([revision]) → {revision, busy, status, world, server, scene, selected, characters={{name, level, race, raceName, classes, className, classShort, zone, canGoHome, homeQuestion}}}\|true\|nil | Character select view | self |
| CharacterSelectDo | (action [, arg]) → ok | "select", "enter", "create", "delete", "home", "back" or "logout". "delete" from code other than a shipped pack's asks the client's confirmation first, in a window of the client's own that no script can answer | self |
| CharacterCreate | () → view\|nil | Creation view: name, gender, race/class/deity/city (+Name, +Index, lists), stats, pointsLeft, ready… | self |
| CharacterCreateHelp | (kind, id) → text, title | Description of a race, class, deity, city or stat | self |
| CharacterCreateDo | (action [, value]) → ok | "name", "randomName", "race", "class", "gender", "deity", "city", "statUp/Down/Max", "resetStats", "appearance", "create" or "cancel" | self |

## Compiled plugins: the C SDK

A plugin is a `.dll`, `.so` or `.dylib` built against `sdk/hailstone_plugin.h` (plain C, MIT licensed). docs/plugins.md
"Compiled plugins" has a full example and the build commands, and `plugins/example/MQ2Example.c` uses every part.
`sdk/hailstone_byte_io.h` (C++20, header only) gives the `ByteReader` and `ByteWriter` the client uses for packets.
`sdk/hailstone_plugin.hpp` (C++20, header only) takes capturing lambdas as commands and TLOs and fills the readers'
sizes (docs/plugins.md "C++ plugins: the wrapper").

```c
#include "hailstone_plugin.h"
HAILSTONE_PLUGIN   /* the two required exports and the `host` global */

static void hello(void* user, const char* args) { WriteChatf("Hello, %s!", *args ? args : "world"); }
HAILSTONE_API void InitializePlugin(void) { AddCommand("/hello", hello, 0); }
HAILSTONE_API void ShutdownPlugin(void) { RemoveCommand("/hello"); }
```

### Exports

All are optional except the two `HAILSTONE_PLUGIN` defines. Declare each with `HAILSTONE_API` so a C++ plugin
exports its C name.

| Export | Needs | When |
|---|---|---|
| `uint32_t hailstone_plugin_abi(void)` | | returns `HAILSTONE_PLUGIN_ABI` (3) |
| `void hailstone_plugin_set_host(const PluginHostApi*)` | | first, with the host table |
| `void InitializePlugin(void)`, `void ShutdownPlugin(void)` | | at load and unload |
| `void OnPulse(void)` | | every frame |
| `void SetGameState(int state)` | | the game state changed (`GAMESTATE_*`) |
| `void OnBeginZone(void)`, `void OnEndZone(void)`, `void OnZoned(void)` | | zoning |
| `void OnAddSpawn(uint32_t id)`, `void OnRemoveSpawn(uint32_t id)` | `read` | |
| `int OnIncomingChat(const char* line, uint32_t color)` | `events` | a chat line from the server or the client (not one a script or plugin wrote); the result is ignored |
| `int OnFilterChat(const char* line, uint32_t color)` | `events` | nonzero hides the line |
| `void OnUpdateImGui(void)` | `ui` | draw with Dear ImGui |
| `int OnPacket(int stream, int direction, HailstonePacket* p)` | `packets` | each packet in either direction; change it in place, nonzero drops it |
| `const HailstoneHooks* hailstone_plugin_hooks(void)` | `extend` | read once after `InitializePlugin` |

### Helpers

Defined in the header over the global `host`, with MacroQuest's names:

| Helper | What |
|---|---|
| `WriteChatf(fmt, ...)` | a chat line |
| `DoCommand(line)`, `DoCommandf(fmt, ...)` | runs a command line, held to the plugin's capabilities |
| `AddCommand(name, fn, user)`, `RemoveCommand(name)` | a command of the plugin's (`commands`); 0 when the name is one of the client's own |
| `ParseMacroData(text, out, size)` | `${...}` expanded; returns the full length, -1 without `read` |
| `AddTopLevelObject(name, fn, user)`, `RemoveTopLevelObject(name)` | a TLO of the plugin's; 0 when the name is already a TLO |

Use `ParseMacroData("${Hailstone.NativeNameplateManager}", out, size)` to check for the built-in Nameplate Manager.
An expansion of `TRUE` indicates support even before login or when custom nameplates are disabled. It uses the
usual `read` permission and server TLO policy.

A plugin TLO's function is `int fn(void* user, const char* index, const char* member, const char* member_index,
HailstoneValue* out)`. It is called with `member` NULL for the TLO's own value (`${Name[index]}`) and with the member
for `${Name[index].Member[member_index]}`. It returns nonzero when it set `out`. Members of the returned value are
the [pure types'](#pure-types) members, so a plugin TLO is one level deep.

### The host table

Every function takes `host->host` first: `host->get_player(host->host, &p)`. Calls the plugin may not make return 0
or -1 and say so in the chat window. Only call these on the client's thread, from inside a callback.

| Function | Needs | What |
|---|---|---|
| `caps()`, `name()` | | the plugin's capabilities and name |
| `log(level, text)` | | the client's log, level 0 debug to 3 error |
| `write_chat(text, rgb)` | | a chat line in an RGB colour (0 the default) |
| `write_chat_color(text, color)` | | a chat line in one of the game's chat colours |
| `do_command(line)` | per command | |
| `add_command`, `remove_command` | `commands` | |
| `command_exists(name)` | | whether `/name` is a command already: `HAILSTONE_COMMAND_ADDED` (1) when a plugin, a script or the client added one of exactly that name, else `HAILSTONE_COMMAND_GAME` (2) for the game's own (any prefix of its names; GM commands only for a GM), else 0. The start of an added command's name is 0: a typed line runs that command by it, but the name is free to add. The `/` is optional; a name with a space is 0. Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, command_exists)` |
| `parse(text, out, size)` | `read` | |
| `add_tlo`, `remove_tlo` | | |
| `send_packet(stream, opcode, data, size)` | `packets` | to the server, through the other plugins' outgoing hooks |
| `resize_packet(p, size)` | `packets` | `OnPacket`'s packet at a new size (new bytes are zero) |
| `config_dir(out, size)` | | the plugin's own folder (for every server) |
| `server_config_dir`, `character_config_dir` | | `servers/<profile>/plugin-config/<name>/` and the character's; 0 before there is one |
| `imgui_context()` | `ui` | for `ImGui::SetCurrentContext` (build with the client's Dear ImGui version) |
| `set_active`, `set_flag`, `set_player_classes`, `set_character_classes`, `set_pet_list`, `set_vitals` | `extend` | as in the `hailstone` module |
| `set_addon_ucs_per_minute(value)` | `extend` | As in the `hailstone` module. Returns 1 if recorded or 0 if refused. Added in ABI 4. Test `HAILSTONE_HOST_HAS(host, set_addon_ucs_per_minute)` first. |
| `set_class_name(class_id, name, short_name)` | `extend` | as in the `hailstone` module; NULL or `""` the stock name; refused input changes nothing and logs a line (once). Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, set_class_name)` |
| `register_class(class_id, name, short_name, like_class)` | `extend` | as in the `hailstone` module; returns 1, or 0 when refused (nothing changes; a line in the log, once). Added later in ABI 4: test `HAILSTONE_HOST_HAS(host, register_class)` |
| `get_service(name, version)` | — | Borrow a [versioned service table](plugins.md#versioned-host-services) until unload. Unsupported pairs return NULL. Check `HAILSTONE_HOST_HAS(host, get_service)` first. |
| `get_spawn_page(generation, after_id, rows, stride, capacity, count, total)` | `read` | [Page through spawn positions](plugins.md#get_spawn_page). Returns zero on a stale generation or failure. Check `HAILSTONE_HOST_HAS(host, get_spawn_page)` first. |
| `get_player`, `get_spawn(id)`, `next_spawn(after_id)`, `get_spell(id)`, `get_item(slot)`, `get_buff(i)`, `get_xtarget(i)` | `read` | fill the [structs](#structs); `next_spawn` from 0 walks every spawn by id. Indexes are 0-based |
| `eqstr(id, args, count, out, size)` | `read` | a game string with `%1`.. filled; -1 when there is none |
| `zone_name(id, out, size)` | `read` | a zone's short name |
| `server_info(out)` | `read` | the server this login is on |
| `combat_ability(index)` | `read` | the spell id of the player's combat ability at 0..299, 0 none |
| `skill(skill)` | `read` | the profile's skill value, without bonuses |
| `aa_value(group)` | `read` | an owned AA's slot value |
| `hot_button(bar, page, button, out, size)` | `read` | a hot button as the character ini's string; bars, pages and buttons are 0-based (10 × 10 × 12) |
| `set_hot_button`, `hot_bar_page`, `set_hot_bar_page` | `actions` (`hot_bar_page` `read`) | |
| `right_click_item(slot, class_id)` | `actions` | the client's own right click on a slot |
| `close_spell_book`, `clear_spell_recovery`, `set_window_pet(id)`, `inspect_item(id, augments)` | `actions` | |
| `max_camera_distance`, `set_max_camera_distance(d)` | `actions` | |
| `open_bank(banker)` | `actions` | the bank window at a spawn (0 the player), without a banker's checks. Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, open_bank)` first |
| `get_buff_data_bulk(out, size)`, `get_pet_buff_data_bulk(out, size)`, `get_target_buff_data_bulk(out, size)`, `get_spawns_data_bulk(out, size)` | `read` | every buff slot of the player (`size` must hold every buff and song slot, RoF2's 1798 bytes, or 0 comes back; one record more, 1827, brings the discipline slot, the last), the pet window's buffs, the current target's buffs (an 8-byte `HS_Bulk_ListHeader`, i32 `count` of records written then i32 `total` the client holds, then as many records as fit, each followed by its caster's name; the header alone, 0 and 0, with no target or before the server sent the target's buffs; 0 bytes below 8), or every spawn in the zone (`size` at least 4096, or 0 comes back; 4112 for any record), as packed records in the machine's byte order (layout in docs/plugins.md "Buff, spawn, extended target, ability and raid records"); returns the bytes written. Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, <field>)` first |
| `get_buff_name_data_bulk(out, size)` | `read` | every buff slot of the player as `get_buff_data_bulk` gives them, with each caster's name in place of its spawn id: each 29-byte record followed by the name (`size` must hold every buff and song slot with their names, or 0 comes back; the discipline slot comes when its record and name fit too; layout in docs/plugins.md "Buff, spawn, extended target, ability and raid records"); returns the bytes written. Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, get_buff_name_data_bulk)` first |
| `get_avail_aa_data_bulk(out, size)`, `get_avail_disc_data_bulk(out, size)` | `read` | the owned alternate abilities by ability (group) id, or the combat abilities by spell id, each with its name: an 8-byte `HS_Bulk_ListHeader` (i32 `count` of records written, i32 `total` the client holds), then `count` records (i32 id, i32 name size, the name's bytes), as many whole records as fit, so `count < total` means the buffer was too small (layout in docs/plugins.md "Buff, spawn, extended target, ability and raid records"); returns the bytes written, 0 below 8. Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, <field>)` first |
| `get_xtarget_data_bulk(out, size)` | `read` | every extended target slot: type, spawn id, aggro meter percent and HP percent, 16 bytes a slot, as many whole records as fit (layout in docs/plugins.md "Buff, spawn, extended target, ability and raid records"); returns the bytes written. Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, get_xtarget_data_bulk)` first |
| `get_raid_data_bulk(out, size)` | `read` | the raid roster: a 40-byte `HS_Bulk_RaidHeader`, then one `HS_Bulk_RaidData` per member, as many whole records as fit; the header says `active` 0 and `count` 0 outside a raid. Step records by the header's `recordSize` for `count` of them; `total` is the roster's member count, so `count < total` means the buffer was too small. Returns the bytes written. Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, get_raid_data_bulk)` first |
| `get_spells_data_bulk(ids, id_count, out, size)` | `read` | spells by id: an i32 count, then per id, in order, an `HS_Bulk_SpellFixedRecord` (265 bytes; `found` 0 for an id the client has no spell for) followed by `slotCount` `HS_Bulk_SpellSlot` effect slots (12 on RoF2, `slotSize` bytes apart), `classCount` class levels (a byte each, 16 on RoF2), `stringCount` texts (fourteen today; the ninth its description, filled in for the player for their own spells: book, disciplines, owned AAs; the last five the names of its target type, resist type, category, subcategory and second subcategory) and its effect lines in MacroQuest's `ParseSpellEffect` wording, each a u16 length and the bytes; step by `recordSize`, as many whole records as fit (layout in docs/plugins.md). Returns the bytes written. Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, get_spells_data_bulk)` first |
| `get_spells_by_name_data_bulk(name, out, size)` | `read` | every spell named `name` (case-insensitive, lowest id first), as `get_spells_data_bulk` gives them for those ids: the count, then as many whole records as fit; the count alone (0) for a name no spell has. Returns the bytes written. Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, get_spells_by_name_data_bulk)` first |
| `acquire_bulk_buffer(size)`, `release_bulk_buffer()` | | the plugin's own bulk buffer, `HS_BULK_BUFFER_SIZE` (2 MiB) bytes, for the `*_data_bulk` reads' `out`, so it need not allocate its own: acquire returns it and sets `*size`, or NULL and 0 outside the plugin's own callbacks. It is the plugin's until it releases it, the callback it acquired it in returns, or it unloads; a release in a nested callback of the plugin's leaves the outer one's hold; never zeroed (zero it yourself if you need to). More in docs/plugins.md "The bulk buffer". Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, acquire_bulk_buffer)` first |
| `cursor_origin()` | `read` | how the item on the cursor got there: `HAILSTONE_CURSOR_ORIGIN_UNKNOWN` (0, also empty), `_INVENTORY` (1, the player's pickup) or `_SERVER` (2, the server put it on the empty cursor); docs/plugins.md "The cursor item's origin". Added later in ABI 3: test `HAILSTONE_HOST_HAS(host, cursor_origin)` first |
| `add_ui_function(name, fn, user)`, `remove_ui_function` | `ui` | a function the plugin's windows call as `hs.Plugin("<name>").<name>(...)` |
| `arg_count`, `arg(i, out)`, `arg_field(i, key, out)` | | a UI function's arguments |
| `out_value`, `out_begin_array`, `out_begin_table`, `out_key`, `out_end` | | a UI function's result |
| `add_option(name, label, min, max, get, set, user)` | `ui` | an option under General for the add-on in **Options > Addons** |
| `add_option_in_section(section, name, label, min, max, get, set, user)` | `ui` | an option in an add-on's authored section. Omit the section with `NULL` or use an empty string for General. Appended to ABI 4. Check `HAILSTONE_HOST_HAS` first. |
| `add_menu(label, command)` | `ui` | an entry in the EQ menu's Plugins submenu |
| `tcp_open(address, port)`, `tcp_state`, `tcp_send`, `tcp_recv`, `tcp_error`, `tcp_close` | `net` | the plugin's own TCP connections (docs/plugins.md "Connections (ABI 2)") |
| `ws_open(url)`, `ws_state`, `ws_send`, `ws_recv`, `ws_error`, `ws_close` | `net` | the plugin's own WebSocket connections, `ws://` and `wss://`, binary messages (docs/plugins.md "WebSocket connections"; on Windows through WinHTTP, not yet run on Windows itself). Added later in ABI 4: test `HAILSTONE_HOST_HAS(host, ws_open)` first |
| `web_open(url, w, h)`, `web_navigate`, `web_nav`, `web_close`, `web_eval`, `web_post`, `web_text`, `web_message`, `web_state`, `web_view` | `web` | browser tabs (docs/plugins.md "Web pages") |
| `use_ability(kind, name)`, `ability_state(kind, name, remaining_ms, reuse_ms)`, `get_ability_data_bulk(out, size)` | `actions` (the other two `read`) | use an Ability Book entry (as its row or hot button), its readiness, every entry at once. Added later in ABI 3: test `HAILSTONE_HOST_HAS` first |
| `select_raid_member(spawn_id, incarnation)`, `raid_action(name, action, group)` | `read` and `target` / `actions` | targets a raid member; asks the server to move one, as the raid leader does. Added later in ABI 3 |
| `decode_item_packet`, `inspect_item_packet`, `manual_follow`, `get_follow_status`, `get_memorized_spell`, `monotonic_ms`, `measure_binary`, `get_map_policy` | per function | docs/plugins.md "Server add-on services". Added later in ABI 3 |
| `world_capabilities`, `world_floor_below`, `world_anchor`, `world_submit`, `world_surface_patch` | per function | docs/plugins.md "Transient world geometry". Added later in ABI 3 |
| `nameplate_register`, `nameplate_unregister`, `nameplate_submit`, `nameplate_measure_text`, `nameplate_spell_icon` | `read`, `ui` and `extend` | a nameplate canvas provider (docs/plugins.md "Native world nameplate canvases"). Added later in ABI 3 |

Bulk reads (layout in docs/plugins.md "Buff, spawn, extended target, ability and raid records"): each returns the bytes
written. Each was added later in ABI 3: test `HAILSTONE_HOST_HAS(host, <field>)` first (for example
`HAILSTONE_HOST_HAS(host, get_buff_name_data_bulk)`, `HAILSTONE_HOST_HAS(host, get_xtarget_data_bulk)`,
`HAILSTONE_HOST_HAS(host, get_raid_data_bulk)`).

1. The records are packed, in the machine's byte order.
   - Player buffs: `size` must hold every buff and song slot, RoF2's 1798 bytes, or 0 comes back. One record more,
     1827, brings the discipline slot, the last.
   - Target buffs: an 8-byte `HS_Bulk_ListHeader` (i32 `count` of records written, then i32 `total` the client
     holds), then as many records as fit, each followed by its caster's name. The header alone, 0 and 0, comes with
     no target or before the server sent the target's buffs; 0 bytes below 8.
   - Spawns: `size` at least 4096, or 0 comes back; 4112 for any record.
2. The records are as `get_buff_data_bulk` gives them, each 29-byte record followed by the name. `size` must hold every buff and song slot with their names, or 0
   comes back. The discipline slot comes when its record and name fit too.
3. An 8-byte `HS_Bulk_ListHeader` (i32 `count` of records written, i32 `total` the client holds), then `count`
   records (i32 id, i32 name size, the name's bytes), as many whole records as fit. `count < total` means the buffer
   was too small. 0 bytes below 8.
4. As many whole records as fit. The header says `active` 0 and `count` 0 outside a raid. Step records by the
   header's `recordSize` for `count` of them. `total` is the roster's member count, so `count < total` means the
   buffer was too small.

### Hook table

`hailstone_plugin_hooks` returns a `HailstoneHooks` with `size` set to `sizeof(HailstoneHooks)`. Each entry may be
NULL. "Answered" hooks return nonzero when they set `*out`, and zero for the stock answer. The names in brackets are
the original client's functions that a hook stands in for.

| Hook | What |
|---|---|
| `int zone_entry_retry(void)` | each frame in the zone: nonzero runs the zone-in's last step again |
| `int game_command(const char* handler, const char* args)` | one of the game's commands by its handler name (`loot`, `alt`, ...); nonzero = handled |
| `int who_lines(const HailstoneWho*, HailstoneLineFn add, void* ctx)` | a `/who` reply: call `add` for each line and return nonzero. Read entries with `HAILSTONE_WHO_ENTRY(who, i)` |
| `uint8_t cast_class(void)` | the class the client's checks see while nonzero |
| `int is_spellcaster(int* out)` | [EQ_Character::IsSpellcaster] |
| `int spell_level_needed(uint32_t spell, uint32_t cls, uint8_t* out)` | [EQ_Spell::GetSpellLevelNeeded] |
| `int song_blocked(uint8_t bard_level)` | [CharacterZoneClient::BardCastBard]: nonzero = never a song |
| `int own_begin_cast_line(uint32_t spell)` | nonzero prints "You begin casting %1." for the player's own cast |
| `int can_use_gem(int gem, int* out)` | [CharacterZoneClient::CanUseMemorizedSpellSlot] |
| `int ability_timer_id(uint32_t spell, int32_t* out)` | a combat ability's timer id |
| `int discipline_reuse(int32_t timer, uint32_t* out)` | [GetDisciplineReuseTimer]: the ready time in Unix seconds |
| `int before_combat_ability(uint32_t spell, int* allowed)`, `void after_combat_ability(uint32_t spell, int used)` | around [PcZoneClient::doCombatAbility] |
| `const char* combat_effect_label(void)` | the combat abilities window's effect label |
| `uint32_t guild_member_classes(uint32_t class_value)` | a guild member's classes as a mask |
| `uint32_t vitals_classes(uint8_t class_id)` | the classes whose vitals formulas the server takes the best of |
| `int skill_gate(int32_t skill, uint32_t mask, int32_t profile_skill, int* has)` | [CharacterZoneClient::HasSkill]; asked only with a class mask set |
| `uint32_t skill_spoof_class(int32_t skill, uint32_t mask)` | the class a skill value is read with |
| `int tracking_allowed(uint8_t cls, uint32_t mask, uint32_t skill, int* out)` | the tracking check |
| `const char* item_level_line(uint32_t spell)` | the item display's Level Needed line for a scroll |
| `const char* label(int id, const char* text)` | [__GetLabelFromEQ] |
| `int hide_xtarget_slot(int slot)` | leaves an extended target slot out of the window |
| `int item_right_click(const HailstoneItemSlot*)` | [CInvSlot::HandleRButtonUp] before the client's own; nonzero = taken |
| `const char* list_level(const HailstoneItem*)` | the merchant and bazaar lists' Lvl column |
| `int reuse_focus_dropped(uint32_t spell)` | [CharacterZoneClient::GetFocusReuseMod]: nonzero = no reuse focus |
| `int before_use_skill(uint32_t skill, int* allowed)` | before [CharacterZoneClient::UseSkill] |
| `const char* command_line(const char* line)` | a typed or scripted line after `${...}` parsing, an added command's short form written whole: a replacement line (an added command by its whole name), or NULL to keep it |
| `int map_spawn(const HailstoneSpawn*, HailstoneMapSpawn* out)` | the game's maps show only the group by themselves: nonzero shows this spawn as `*out` says |

Hooks added later in ABI 3 are described in docs/plugins.md: `map_policy`, `map_visible`, `merchant_right_click`,
`item_flags`, `item_description_append`, `item_presentation_revision`, `loot_confirmation` and `zone_display_name`
("Server add-on services"), and `world_frame` and `world_frame_result` ("Transient world geometry").

When several plugins extend the client, it asks them in load order and the first answer wins
(`src/game/server_ext_chain.h`).

### Structs

Set `size` to `sizeof` the struct before passing it. The client fills the fields that both it and the plugin know,
so a plugin built against an older SDK keeps working. Names are copied in, cut to fit and NUL-terminated.

| Struct | Fields |
|---|---|
| `HailstonePlayer` | `spawn_id, name[64], level, race, class_id, visible_class, class_mask, cur_hp, max_hp (int64), cur_mana, max_mana, cur_endurance, max_endurance, target_id, zone_id, game_state, in_group, in_raid, spell_book_open, buff_slots, xtarget_slots, casting_spell_id, scribing_spell_id, stand_state, pet_id, filter_pc_spells, in_zone, zone_instance, observation_flags` |
| `HailstoneSpawn` | `id, name[64], level, class_id, race, owner_id, guild_id, is_npc, is_corpse, x, y, z, heading (0..512), hp_percent, rider_id, is_mercenary, is_gm, in_group, con_color, body_types[4], body_type_count`; ABI 3 appends `incarnation, observation_flags, mana_percent, endurance_percent, social_flags, anon, last_name[64], guild_name[64], display_name[64]` (check `size`) |
| `HailstoneSpell` | `id, name[64], class_level[16] (255 cannot use), timer_id, cast_time_ms, recovery_time_ms, recast_time_ms, mana, target_type, skill, is_skill, gem_icon` |
| `HailstoneItem` | `id, name[64], item_type, item_class, classes, races, icon, stack_count, charges, click_spell, scroll_spell, serial[17], instance_id, augment_ids[6], configuration_complete` |
| `HailstoneItemSlot` | `type` (0 the player's possessions), `slot`, `sub` (-1 the slot itself), `aug` (-1 none); no `size` |
| `HailstoneBuff` | `spell_id` (0 empty), `tics` (unsigned: a permanent buff's negative count as its bits, 0xffffffff for -1), `level, caster_id` |
| `HailstoneXTarget` | `type, status, spawn_id, name[64]` |
| `HS_Bulk_ListHeader` | `count, total` (8 bytes, before the records of `get_target_buff_data_bulk`, `get_avail_aa_data_bulk` and `get_avail_disc_data_bulk`; `count < total`: the buffer was too small) |
| `HS_Bulk_RaidHeader` | `size, version, count, recordSize, leaderIndex, targetIndex, active, locked, lootType, total` (`total` is the roster's member count; step records by `recordSize`) |
| `HS_Bulk_RaidData` | `slot, spawnID, group, flags, level, classID, pctHPs, pctMana, pctEndurance, petSpawnID, petPctHPs, x, y, z, distance, name[64]` |
| `HailstoneServer` | `name[128], host[128], port, world[128], world_host[128]` |
| `HailstoneMapSpawn` | `color` (0xRRGGBB), `layer` (0..3), `label[64]` |
| `HailstoneWho`, `HailstoneWhoEntry` | a `/who` reply (see the header) |
| `HailstoneVitals` | `has` (`HAILSTONE_VITAL_*` bits), `max_hp, cur_hp, max_mana, cur_mana, max_endurance, cur_endurance`; no `size` |
| `HailstonePet` | `spawn_id, class_id`; no `size` |
| `HailstoneWebState` | `size` (a `size_t`), `url[1024], title[256], loading, can_back, can_forward, closed` |
| `HailstoneValue` | `kind` (`HAILSTONE_NIL`, `_BOOL`, `_INT`, `_FLOAT`, `_STRING`, `_TABLE`), `i`, `f`, `s` |
| `HailstonePacket` | `opcode, data, size` |

### Constants

| Constant | Values |
|---|---|
| `HAILSTONE_PLUGIN_ABI` | 3 |
| `HAILSTONE_CAP_*` | `READ` 0x001, `COMMANDS` 0x002, `TARGET` 0x004, `ACTIONS` 0x008, `MOVE` 0x010, `CHAT` 0x020, `EVENTS` 0x040, `UI` 0x080, `PACKETS` 0x100, `EXTEND` 0x200, `LOGIN` 0x400, `NET` 0x800, `WEB` 0x1000 |
| `GAMESTATE_*` | `PRECHARSELECT` -1, `CHARSELECT` 1, `CHARCREATE` 2, `INGAME` 5, `LOGGINGIN` 253, `UNLOADING` 255 |
| `HAILSTONE_STREAM_*`, `HAILSTONE_IN` / `_OUT` | `WORLD` 0, `ZONE` 1; `IN` 0 (from the server), `OUT` 1 |
| `HAILSTONE_FLAG_*` | `WIDE_ITEM_LINKS` 0x01, `ITEMS_ANY_CLASS` 0x02, `HIDE_ANY_CLASS` 0x04, `AA_ANY_LEVEL` 0x08, `AA_TRAIN_ALL` 0x10, `AUGMENT_CLASSES` 0x20, `RESEARCH_CLASSES` 0x40, `FOCUS_CLASSES` 0x80, `BACKSTAB_EITHER_HAND` 0x100, `SOLO_ADVENTURE` 0x200, `BLOCK_CLIENT_FAST_CAMP` 0x400 |
| `HAILSTONE_VITAL_*` | `MAX_HP` 0x01, `CUR_HP` 0x02, `MAX_MANA` 0x04, `CUR_MANA` 0x08, `MAX_ENDURANCE` 0x10, `CUR_ENDURANCE` 0x20 |
| `HAILSTONE_SLOT_CURSOR` | 33 |
| `HAILSTONE_TCP_MAX` | 8 |
| `HAILSTONE_WS_MAX`, `HAILSTONE_WS_SEND_MAX` | 4; 16777216 (16 MiB) |
| `HS_BULK_RAID_*` | `LEADER` 0x001, `GROUP_LEADER` 0x002, `MAIN_ASSIST` 0x004, `MARKER` 0x008 (the member holds the raid Marker role), `WAYPOINTER` 0x010, `LOOTER` 0x020, `PRESENT` 0x080, `ME` 0x100; 0x040 is reserved (no offline flag is kept) |

docs/plugins.md "Server extensions (ABI 2)" explains what each flag does. For plugins with retired
entry points, follow the [0.8 migration guide](plugins.md#migrating-plugins-from-06-and-earlier).
