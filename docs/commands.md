# Commands and shortcuts

Every slash command, key binding and mouse or window shortcut Hailstone has, in one place. The game's own commands
follow the RoF2 client; the ones Hailstone adds are marked as Hailstone's. For the gamepad, see docs/gamepad.md.

## How a typed line is read

- **Any start of a command name works.** `/wh` runs `/who` and `/g` runs `/gsay`. When two commands start the same
  way, the one listed first in the original client's table wins, so a short form may not be the command you expect.
  Upper and lower case do not matter.
- **Added commands** (Hailstone's own, MacroQuest's, a plugin's or a script's) take a short form too: `/makemevis`
  runs `/makemevisible`. An added command's whole name comes first, then the game's commands and their short forms,
  then the first added command by the alphabet that starts with what you typed, as in MacroQuest. So `/mak` is still
  the game's `/makeleader`. `/destroy`, `/destroycursor` and the `/debug_` commands need their whole name.
- **A line without a slash** goes to the chat window's channel (say, unless the window has another one).
- **`'` and `:`** at the start of a line are `/say` and `/emote`.
- **`;` and `[`** send the line to the chat server (`;` sends the text after it, `[` the whole line), as the
  original did.
- **`#` commands** (`#help`, `#zone` and the rest) are EQEmu's server commands. Hailstone sends them on as said text,
  and the server answers. What a character may use depends on its status on the server, not on the client.
- **While dead**, only the chat commands (say, tell, group, guild, raid, channels and the like), `/consent`, `/deny`,
  `/ignore`, `/friends`, `/petition`, `/help`, `/location`, `/marketplace`, `/achievements` and the mercenary commands
  work. Anything else answers
  "You may not use that command while dead."
- **Locked interface.** With the interface locked (`/safelock`), only `/safelock` gets through.
- **Plugins and scripts** can add commands of their own; their whole names come before the game's commands (see
  [Add-on and script commands](#add-on-and-script-commands)).
- A command the original has but Hailstone does not run answers "/name is not supported by this client yet." A word
  that is no command at all answers "That is not a valid command. Please use /help."
- `/help` alone says how to use it; `/help normal`, `/help emote`, `/help guild` and `/help chat` list one class of
  commands.

## Chat and communication

| Command | What it does |
|---|---|
| `/say <text>`, `'<text>` | Say to everyone nearby. |
| `/tell <name> <text>`, `/msg`, `/send` | Tell one player. |
| `/ttell <text>` | Tell your target. |
| `/reply <text>` | Reply to the last tell you got. |
| `/rtarget [name]` | Target the named player, or the last player who sent you a tell. |
| `/gsay <text>` | Group chat. |
| `/rsay <text>` | Raid chat. |
| `/guildsay <text>` | Guild chat. |
| `/fsay <text>` | Fellowship chat. |
| `/shout <text>` | Shout to the zone. |
| `/ooc <text>` | Out-of-character chat to the zone. |
| `/auction <text>` | Auction chat to the zone. |
| `/emote <text>`, `/me`, `:<text>` | A free-text emote. |
| `/yell` | Call for help. |
| `/channel <channel> [name]` | Set the chat window's channel. |
| `/chat <text>` | Send a command to the chat server. |
| `/join <channel>[:password][,channel...]` | Join chat server channels. |
| `/leave [channel]`, `/leaveall` | Leave one chat channel, or all of them. |
| `/list [channel]` | List your channels, or the players in one. |
| `/1 <text>` .. `/10 <text>` | Talk in your chat server channel 1 to 10. |
| `/announce [on\|off]` | Channel join and leave announcements. |
| `/autojoin <channels>` | Channels to join every time you enter the world. |
| `/language [number]` | List the languages you know, or speak one. |
| `/afk [message]` | Away from keyboard, with an optional auto-reply. |
| `/anonymous`, `/roleplay` | Hide your details in `/who`; flag yourself as role-playing. |
| `/ignore [name]`, `/friends [name]` | The ignore and friends lists. |
| `/consent <name>`, `/deny <name>` | Let a player drag your corpse, or take that back. |
| `/usercolor` | Chat colours: no argument shows the help page. |
| `/chatfontsize <0..10>` | The active chat window's font size. |
| `/clearchat`, `/clearallchat` | Empty the active chat window, or all of them. |
| `/log [on\|off] [name]` | Log chat to a file in the character's folder: `eqlog_<character>_<server>.txt`, or `<name>_<character>_<server>.txt`, as the original names it (docs/layout.md). Hailstone: the on / off message shows the file's full path, not the bare name. |
| `/secondslog [on\|off]` | Kept as a setting; nothing reads it, as in the original. |

## Information

| Command | What it does |
|---|---|
| `/who [filters]`, `/whotarget` | Who is online or in the zone; who your target is. |
| `/consider` | Consider your target. |
| `/location`, `/loc` | Your coordinates. |
| `/time` | The game time (not in Luclin's zones or the Plane of Time, where it cannot be told) and the local time when available. |
| `/played` | Time played on this character. The birth date is omitted if the system cannot convert it to local time. |
| `/random [low] [high]` | Roll a random number. |
| `/charinfo` | Your bind points. |
| `/motd` | The guild message of the day. |
| `/uptime` | How long the world and the zone have been up. |
| `/netstats` | Connection statistics. |
| `/groupleader` | Who leads your group. |
| `/grouproles` | Your group's roles. |
| `/findpc <name>` | Look for a player. |
| `/inspectbuffs` | Use the Inspect Buffs ability. |
| `/keys` | Your key ring. |
| `/achievements` | The achievements window (the server sends what it holds). |
| `/outputfile <guild \| guildbank \| guildhall \| raid \| spellbook \| inventory \| realestate> [file]` | Write a list to a file in the character's folder. |
| `/help [class]` | The command list. |

## Targeting and combat

| Command | What it does |
|---|---|
| `/target <name \| id <#> \| clear \| mycorpse \| myself \| spawn search>` | Target by name or MacroQuest's spawn search (Hailstone's script layer answers `/target`). With nothing, or `myself`, targets you. A plain name picks as RoF2's own `/target` does, not MacroQuest's nearest match: a spawn whose whole name it is wins (a rider over the mount named after them, ``Name`s_Mount00``); otherwise the nearest player it matches, unless something else it matches is 50 or more units nearer. It skips you when something else matches, unless it is your whole name. Typed searches (`/target npc orc`, `/target mount Name`, `/target id 12`) keep MacroQuest's nearest match; `next` and `prev` walk their matches from the current target, nearest first. |
| `/assist [name]` | Target what your target, or the named player, is fighting. |
| `/attack [on\|off]` | Auto attack. |
| `/autofire` | Auto fire (ranged). |
| `/cast <1..12>` | Cast the spell in a gem. |
| `/cast "<spell name>"`, `/cast "=<spell name>"` | Cast the first memorized spell whose name starts with the text, in any case; with `=`, the one with that whole name. As MacroQuest's `/cast`: the name is the first word, so quote a name with spaces. "You do not seem to have that spell memorized." when no gem matches. MacroQuest's `/cast item <name>` and `/cast list` are not supported: `/useitem` uses an item. |
| `/stopcast` | Stop casting. |
| `/melody <gems>`, `/stopsong` | Twist songs; stop singing. |
| `/discipline <name>`, `/stopdisc` | Use a discipline; end the active one. |
| `/doability <n \| name>` | Use an ability or skill: button 1-10 of the Actions window, as RoF2, or (Hailstone's) a skill, discipline or activated AA by name (below). |
| `/pet <command>` | Pet commands (attack, back off, follow, guard, sit and the rest). `/pet attack <name>` attacks the nearest spawn of that name; `/pet attack <spawn id>` attacks that spawn (Hailstone's extension, as scripts send it). |
| `/shield`, `/shieldgroup` | Shield your target. |
| `/targetgroupbuff [on\|off]`, `/tgb` | Group spells land on the target's group. |
| `/xtarget [n \| show \| target \| set \| add \| remove \| auto]` | The extended target window: `/xtarget` alone prints the usage. |
| `/aggrometer`, `/aggrolock` | The aggro meter and its lock. |
| `/marknpc <1..3>`, `/gmarknpc`, `/rmarknpc`, `/clearmarks` | Group and raid NPC marks. |
| `/indicator [on\|off]` | The target indicator, for this session. |
| `/blockspell <display\|add\|remove\|clear> <me\|pet> [spell ids]` | Blocked buffs, kept in the character ini and sent at each zone-in; a newly blocked spell comes off the player (or pet) with its spell group's effects. |
| `/sheathe` | Sheathe or draw your weapons. |
| `/duel`, `/decline` | Challenge your target to a duel; decline one. |

`/doability <name>` uses the player's skill, discipline or activated AA of that name, in any case, as its Ability
Book row uses it. A name more than one kind has is the skill's first, then the discipline's, then the AA's. A
discipline's name may leave out its rank. The name may be in double quotes (`/doability "Bash"`); quoted, even a
number is a name.

## Movement and position

| Command | What it does |
|---|---|
| `/sit [off]`, `/stand` | Sit or stand. |
| `/follow` | Follow your target. |
| `/dismount` | Get off your mount. |
| `/rewind` | Ask the server to move you back to your last good position when stuck. |
| `/camp [desktop \| server]` | Camp to character select, the desktop or the server list. |
| `/quit`, `/exit` | Quit the game. |
| `/offlinemode` | Offline trader or buyer mode. |
| `/corpse`, `/corpsedrag`, `/corpsedrop` | Pull your targeted corpse to you, drag a corpse, drop it. |
| `/decaycorpse` | Let your targeted corpse decay, after a question. |
| `/hidecorpses [none \| all \| allbutgroup \| looted \| npc \| always]` | Choose which corpses to hide. The choice is saved per character and restored when logging in or zoning. `always` includes your own corpse. `none` shows corpses again. |
| `/setstartcity <name>` | Set your start city (the server decides). |
| `/servertransfer` | Ask the server for its transfer list. |

## Items, loot and trade

| Command | What it does |
|---|---|
| `/loot` | Loot your target. |
| `/lootnodrop [always \| usable \| never]` | Ask before looting No Drop items. |
| `/autoinventory` | Put the item on your cursor into your inventory. |
| `/useitem <slot> [bag index]` | Use an item by slot number. |
| `/useitem <item name>`, `/useitem "<item name>"`, `/useitem <item id>` | Use the first carried item (worn, then the general slots and their bags) whose name holds the text, in any case; in quotes, with that whole name. As MacroQuest's `/useitem`; when no item matches, a quoted name says nothing (as MacroQuest) and an unquoted one shows RoF2's usage text (as any word but a number did before). The slot number may be in single or double quotes (`/useitem '12'`), as RoF2 reads it. A single number past the slots (0..32) is an item id when you carry that item (Hailstone's; otherwise it stays an invalid slot, as in RoF2). An augment's name or id uses the item it is in, worn or in a bag, as MacroQuest does: the server casts the augment's click. |
| `/split <pp> <gp> <sp> <cp>`, `/autosplit` | Split coin with the group; split it always. |
| `/bandolier <add \| delete \| activate> <name or number>` | Weapon sets. |
| `/potionbelt` | The potion belt. |
| `/fastdrop [on \| off \| never]` | Drop items without asking. |
| `/bazaar`, `/trader`, `/barter`, `/buyer` | The bazaar search, trader, barter search and buyer windows. |
| `/marketplace` | The marketplace window. |
| `/acompare`, `/aclearcompare` | Compare achievements with your target (a player within 20 units); clear the comparison. |
| `/inspect`, `/open` | Inspect and open an adventure chest. |
| `/reveal` | Ask the server to reveal your target, within 75 units. Stock EQEmu does not answer it. |
| `/toggleinspect [on\|off]` | Set automatic inspection when right-clicking another player without opening the player menu. The choice is saved per character. With no argument, show the current setting. |
| `/invwinlabels [on\|off]` | Labels in the inventory window. |

## Spells, abilities and progression

| Command | What it does |
|---|---|
| `/book [close]` | The spell book. |
| `/memspellset <name>` | Memorize a saved spell set. Spell it out: `/memspell` is now MacroQuest's command (below), where RoF2 took it for this one. |
| `/spellscribe` | Scribe the spell scrolls you carry. |
| `/alternateadv on <percent> \| off \| list \| buy <id> \| activate <id>` | AA experience split, and listing, buying or using abilities. |
| `/resetaas` | Ask the server to reset your AAs (the server decides). |
| `/stoptracking`, `/trackplayers`, `/trackpets`, `/trackmercs`, `/tracksort`, `/trackfilter` | Tracking options. |
| `/surname <name>` | Set your surname. |
| `/changename`, `/changepetname`, `/changemercname` | Rename, where the server allows it. |
| `/racechange` | Choose and confirm a race change when the server offers choices for your character. |
| `/claim`, `/veteranReward` | The claim window; claim a veteran reward. |

## Group, raid, guild and tasks

| Command | What it does |
|---|---|
| `/invite [name]`, `/disband`, `/makeleader [name]` | Group invite, leave, hand over leadership. |
| `/lfgroup [on\|off]` | Looking for a group; no argument opens the group finder. |
| `/raidinvite [name]`, `/raidaccept`, `/raiddecline`, `/raiddisband` | Raid invitations; leave the raid. |
| `/raidwindow`, `/makeraidleader [name]` | The raid window; hand over the raid. |
| `/setloottype <1..4>`, `/addraidlooter`, `/removeraidlooter` | Raid loot rules (the raid leader). |
| `/guildinvite`, `/guildremove`, `/guilddelete`, `/guildstatus`, `/guildleader`, `/guildwar`, `/guildpeace`, `/guildcreate`, `/guildpromote`, `/guilddemote` | Guild management. |
| `/guildmotd <text>`, `/getguildmotd` | Set or show the guild message of the day. |
| `/lfguild` | The looking-for-guild window. |
| `/taskaddplayer`, `/taskremoveplayer`, `/taskplayerlist`, `/taskmakeleader`, `/tasktimers`, `/taskquit`, `/taskhelp` | Shared tasks. |
| `/dzaddplayer`, `/dzremoveplayer`, `/dzswapplayer`, `/dzmakeleader`, `/dzplayerlist`, `/dzlisttimers`, `/dzquit`, `/dzhelp` | Expeditions (dynamic zones). |
| `/kickplayers exp`, `/kickplayers task` | An expedition leader can remove everyone from their expedition, and a shared-task leader can end their task for everyone. Both actions require confirmation and include the leader. |
| `/comparetaskraid`, `/compareexpedraid` | Who is in the task or expedition but not the raid, and the other way round. |
| `/mercwindows`, `/stance <name>`, `/mercassist [on\|off]`, `/mercswitch <n>`, `/merclog` | Mercenaries. |

## Windows, display and sound

| Command | What it does |
|---|---|
| `/map` | The map. |
| `/note [text]` | The notes window, or add a dated line to your notes. |
| `/filter` | Chat filters. |
| `/filter name [on\|off\|add <text>\|remove <text>\|remove all]` | MacroQuest's text filters: a game chat line that starts with a text (case ignored), or contains one that starts with `*` (the rest, case kept: `*beams a smile at`), is hidden from the chat windows. A `*` alone is refused, since it would hide every line (MacroQuest takes it). With nothing after `name`, the list. Plugins, scripts and the chat log still get the line, and lines plugins and scripts write are never hidden. The texts are shared by every character (`chatfilter.*` in hailstone.ini) and are also under **Chat Window Manager → Chat-wide settings** in Modern. Gamepad presents the list under **Options → Interface**. MacroQuest's other `/filter` words (`skills`, `target`, `money` ...) are not here. |
| `/hotbutton <name> [colour] <text>` | Make a hot button from a line and put it on the cursor. |
| `/keydiagnostics` | Show or hide [Keybinding Diagnostics](#keys) for this character. |
| `/clickcast` | Show or hide [Click Casting](mechanics.md#click-casting) for this character, also available under **EQ → Character**. |
| `/loadskin <name> [keep]` | Load a UI skin. |
| `/copylayout` | Open Copy Layout. Select another character's layout and choose any additional settings to copy, including keyboard bindings and saved nameplates. |
| `/copylayout <mode> [source]` | Copy the window layout for a mode such as `Windowed` or `1920x1080`. Use a character name or a bare file name beside the current layout file. |
| `/copylayout <mode> <character> nameplates` | Copy the selected character's window layout and saved custom nameplates, including their named nameplate profiles. If the name matches more than one character, use the Copy Layout window to select the source's world. |
| `/layoutprofiles` | Open Layout Profiles to save a named setup, preview its saved window size and contents, apply it to the active character, or undo the last apply. |
| `/settingsprofiles` | Open [Settings Profiles](layout.md#settings-profiles) to compare, save, copy, share or import selected character settings and manage local triggers. |
| `/import` | Import a character's INI settings and legacy client preferences from the configured game data folder. Choose **Import all** or **Preview import** to exclude individual settings. Replacements require explicit confirmation. |
| `/fontface <name>` | The UI font: a family of the system's font folders or of Hailstone's own `fonts/` (Roboto). |
| `/viewport reset`, `/viewport <x> <y> <w> <h> [scale]` | The 3D view's area on screen. |
| `/fullscreen [on \| off \| toggle]` | Full screen or windowed. |
| `/shownames [1..6 \| off]` | Name plates above heads. |
| `/showgrass [on\|off]`, `/shadows [on\|off]`, `/dynamiclights [on\|off]` | Grass, shadows, dynamic lights. |
| `/particledensity <0..3 \| off \| low \| med \| high>`, `/showspelleffects [on\|off]` | Spell effects. |
| `/bodytint` | The body tint window. |
| `/facepick` | Change your face (player customization). |
| `/clickthrough` | Click through windows. Spell it out: `/click` is now MacroQuest's command (below), where RoF2 took it for this one. |
| `/mousespeed <n>` | The pointer speed, 0..10 (a number past either end is held to it: the original kept it as typed). |
| `/combatmusic [on\|off]`, `/mixahead <1..100>`, `/reversesound <normal\|reverse>` | Sound settings. |
| `/feedback`, `/bugreport`, `/report <name>`, `/petition <text>`, `/guidehelp <text>`, `/survey` | Feedback, bug report, reporting a player, petitions. |
| `/url <address>`, `/www <address>` | Open a web address in your system's browser (`/www` adds `http://`). |
| `/realestate <items \| manage \| plot \| overview \| trophies>`, `/leaverealestate` | Housing windows and help. |
| `/safelock [password]` | Lock or unlock the interface. |
| `/alarm` | The alarm window. |
| `/stopsocial` | Stop a running social. |
| `/reverb`, `/resetwindows`, `/paperdoll`, `/popmail`, `/vreport` | Accepted and do nothing, as in the original. |

## Emotes

Each plays an animation and a line to the people around you, with or without a target:

`/agree` `/amaze` `/apologize` `/applaud` `/bird` `/bite` `/bleed` `/blink` `/blush` `/boggle` `/bonk` `/bored`
`/bounce` `/bow` `/brb` `/burp` `/bye` `/cackle` `/calm` `/cheer` `/chuckle` `/clap` `/comfort` `/congratulate`
`/cough` `/cringe` `/cry` `/curious` `/dance` `/drool` `/duck` `/eye` `/fidget` `/finger` `/flex` `/flipoff`
`/frown` `/gasp` `/gesture` `/giggle` `/glare` `/grin` `/groan` `/grovel` `/hail` `/happy` `/hug` `/hungry`
`/introduce` `/jk` `/kiss` `/kneel` `/laugh` `/lost` `/massage` `/moan` `/mourn` `/nod` `/nudge` `/panic` `/pat`
`/peer` `/plead` `/point` `/poke` `/ponder` `/purr` `/puzzle` `/raise` `/ready` `/roar` `/rofl` `/rude` `/salute`
`/shiver` `/shrug` `/sigh` `/smack` `/smile` `/smirk` `/snarl` `/snicker` `/stare` `/tap` `/tease` `/thank`
`/thirsty` `/veto` `/wave` `/welcome` `/whine` `/whistle` `/yawn`

`/hail` also hails your target, which is how you start talking to an NPC.

## Hailstone's own commands

These are not in the original client.

| Command | What it does |
|---|---|
| `/abilitybook [auto [on\|off]]` | The Ability Book; `auto` turns autoskill on or off. |
| `/finditem [text]`, `/advi [text]` | The Advanced Inventory, searching everything you have for the text. |
| `/augments [text]` | Toggle the [Augment Manager](mechanics.md#socketed-augments), or search loose and installed augments across inventory and both banks by name. |
| `/destroy` | Destroy the item on your cursor (the inventory's Destroy button). |
| `/destroycursor <id>` | Destroy the item on your cursor without asking, only if its item id is `<id>`; never coin, a bag or a real-estate item. For plugins (docs/plugins.md). |
| `/stowcursor <id>` | Put the item on your cursor into your packs (never a worn slot), only if its item id is `<id>`. For plugins (docs/plugins.md). |
| `/exchange "<item name\|id>" <slot>` | Put an item from your packs in a worn slot; what the slot held goes where the item was, or into your packs if it does not fit there (MQ2Exchange's command, which E3 uses). The name is exact, any case; the slots are MacroQuest's names (`/exchange help list`). |
| `/unequip <slot>` | Take the item off a worn slot into the first free general slot or bag slot. |
| `/exchange help`, `/exchange help list` (or `/exchange list`) | The commands, and the slot names and numbers. |
| `/web [address]` | The in-game browser (docs/browser.md); with an address, it opens on a new tab. |
| `/camera [iso \| first \| behind \| toggle]` | Switch to the isometric camera or back (docs/isometric.md); `/camera` alone shows the settings, `/camera pitch\|fov\|distance\|reveal <value>` and `/camera wasd camera\|classic` change them. |
| `/luasocial [1..120 \| new]` | The Lua social editor. |
| `/lighting [modern \| smooth \| classic]` | Switch the lighting (docs/graphics.md); without a mode, between modern and classic. |
| `/hssetting [name] [value]` | Show or set one of Hailstone's settings ([below](#settings-by-command)): `/hssetting light_tweak "true dark"`. With no value it shows the one now and what it takes; alone, it lists the settings. |
| `/screenshot` | Take a screenshot. |
| `/perf` | The performance window. |
| `/servermanagement` | Open the policy editor in the built-in Modern interface when the server enables it and your account meets the GM status threshold. |
| `/debug_animinfo` | For finding animation faults: your target's (or your own) model and where its clips come from, what its upper and lower body play (time, cross-fade, `(lent)` for a clip borrowed from another model, `?` for one the model does not hold), the bones the pose leaves at their rest frame (points left out), the neck and head bones head tracking turns (or that it turns none), whom it looks at (and, for your target, what the server said of its own target), and how far its head is turned. With any renderer. |
| `/debug_light_carriedlight [above [0-100] \| even \| old]` | For comparing how a carried light (yours, or any character's torch or lightstone) lights the one carrying it, in modern lighting: `above` (the default) puts it just over the head and lights by which way each part faces it, but the given percentage (15 by default) of the way to even near the carrier, so the face is not left in shadow; `even` keeps it inside the body and lights the carrier evenly; `old` keeps it inside the body and lights by facing, as before, when hair flickered as a character ran. With no word it says which is on. Invalid arguments leave both settings unchanged. Nothing is saved. |
| `/debug_animtrace [seconds \| off]` | For finding a jerk in how a character moves, which one look with `/debug_animinfo` cannot catch (with any renderer): logs your target's (or your own) animation every frame for 5 seconds, or as many as given (1 to 30): what each half of the body plays, its time and cross-fade, the character's position and heading, and the time since the line before. The lines are in the client's log, marked `[debug_animtrace]`; `off` stops it early, and so does leaving the zone. |
| `/debug_anipack [enable \| disable \| reload]` | For comparing an animation pack's clips with the game's own: `disable` switches the packs set in `display.animation_packs` off, so every model plays its own clips again, and `enable` switches them back on; with no word, the other way. Nothing is saved: each animation changes as it next starts, and the client starts with the packs on. `reload` reads every pack's `.glb` and `.ini` files again for the models already built, in the background, so an edited manifest or a new export shows without a restart; a clip code a pack gave a model that has none of its own, and no longer gives, stays until the client restarts. The pack list itself (`display.animation_packs`) is not read again. |
| `/debug_anipack_list [filter]` | The animations your model's files in the animation packs hold (its own, then its donor's), each file's names several to a line, for `/debug_anipack_play`. A filter keeps the names that contain it, in any case (`/debug_anipack_list 2h`). Read in the background. |
| `/debug_anipack_play <animation> \| off` | For seeing an animation on your own model before a manifest names it: `/debug_anipack_play C03_RPG_2H_Base_CCombo12` reads that animation from your model's file in the packs (or its donor's) and plays it on your whole body, looping, with its `[clip]` speed if the manifest gives one. The name may be in any case and may leave off the slot code in front (`RPG_2H_Base_CCombo12`) when only one animation ends with it; when none matches, the names that contain it are listed. A clip code (`C05`) or an animation the manifest already names plays what your model holds under it. Actions (attacks, emotes) do not start over it. `/debug_anipack_play off` ends it; so do a zone change and a change of model (`/debug_model`). Your own screen only. |
| `/debug_model <code> \| off [target]` | For trying an animation pack on another race without making a character of it: `/debug_model DAF` draws you as that model code (any of the race table's: `HIM`, `BAM`, `OGF`, an NPC's), as an illusion would, on your own screen only; the server and other players see no change. Your held items go with it, and you take the new race's own height (an Ogre is an Ogre's size). With `target` (`/debug_model AHM target`) your target is drawn as it instead, as many in turn as you like; since the server still places it for its own model, its look (model, name, ring) is raised by the new model's AvatarHeight less the old one's, so its feet stay on the ground, while its position stays the server's. `/debug_model off` (or the command alone) puts back the race, gender, size and look of every spawn it changed, yours and your targets'; `/debug_model off target` your target's alone. A zone change ends it, and the server's illusion or resize of a changed spawn ends that one's. |
| `/debug_snowgrass [on \| off]` | For looking at **Snow Buries Grass** (Options, Environment - Grass) in any weather: draws Hailstone's grass as it is once snow has settled, short and evenly thin near and far. The ground stays as the weather has it, so judge how much white shows in real snow. With no word, the other way. Not saved. |
| `/debug_perf_gather [quick\|stop]` | For finding what costs the GPU's power: steps through a list of settings (Character Lamp Light, Depth Pre-pass, ambient occlusion, sun and lamp shadows, Coarse Lamp Light and its pass forced on and off, classic lighting, the quality choices that need Apply, with Direct3D 12 each pass left out in turn, and with Metal each part of `/debug_tile_memory` off in turn, half the render scale, SMAA or nothing in place of MSAA, and FSR 3.1 and MetalFX at a smaller render scale), lets each settle, then measures the frame rate, the GPU passes and the graphics card's power, clock and load (AMD cards: ADLX on Windows, hwmon on Linux). It begins and ends with your own settings, to show what changed by itself meanwhile. With Metal, vertical sync, the frame cap and frame generation are off while it runs. About six and a half minutes with Metal, five with Direct3D 12 and under three with Vulkan; `quick` about half that. Your settings are put back at the end, and also when you stop it, leave the world or close the game. The results go to the log and to `<data>/debug/perf-gather-<renderer>-<time>.txt`, each step's as soon as it is measured. Keep the camera still. |
| `/debug_gpu_skip [pass ...\|off]` | Temporary, for finding what costs the GPU's power: with the Direct3D 12 renderer, switches each named pass off (or on again): `actors`, `actor_shadows`, `actor_mirror`, `sky`, `clouds`, `zone`, `objects`, `flora`, `particles`, `shadows`, `reflection`. `off` draws them all again; no argument lists what is left out. The picture is wrong while a pass is left out. |
| `/debug_zone_light [on\|off\|auto]` | Temporary, for finding what costs the GPU's power: forces Coarse Lamp Light's pass on or off wherever it can run (the option on, MSAA off, the depth pre-pass and modern lighting), with either renderer, instead of leaving it to the lamp light in view (`auto`, as players have it). No argument says which. |
| `/debug_tile_memory [part ...\|off\|on]` | Temporary, for comparing frame times with the Metal renderer: switches each named part of its drawing for Apple's GPUs off (or on again): `early_resolve`, `solid_shaders`, `cutout_prepass`, `layered_cubes`, `merged_passes`, `plain_surfaces`, `near_cutouts`, `clouds`. `off` switches all of them off, `on` puts them back, as players have them. Always lists what is off. |
| `/debug_gpulost` | For testing recovery from a graphics driver reset: the GPU device is treated as lost at the next frame, and the client rebuilds its graphics and loads the zone again as it would after a real reset (docs/research/device-loss.md). Not for scripts or plugins. |
| `/debug_hide` | For finding which server-placed object causes a problem in a zone: `/debug_hide door 58` or `/debug_hide ground 58` takes the doors (by open type) or ground objects (by object type) of that type out of the world, not drawn, solid or clickable; the same command again puts them back, and `on` / `off` after the type says which. `/debug_hide door` (or `ground`) lists the zone's types with their counts, the hidden ones marked; `/debug_hide clear` puts everything back. Nothing is saved or sent to the server. Not for scripts or plugins. |
| `/debug_m2_creature_grip` | For finding how EQ's items should sit in an M2 creature's hands before writing it in its race's block in `m2/eq_race_model_overrides.txt` (docs/m2-models.md "Grips"): `/debug_m2_creature_grip right 0 90 0` turns your target's (yourself without one) right-hand point by a turn, a tilt and a roll in degrees (`left`, `shield`, or `all` for the three; three more numbers after the roll move it), drawing it so at once; `/debug_m2_creature_grip none` takes every grip off; `/debug_m2_creature_grip` alone prints its grips as the block's `grip_right`, `grip_left` and `grip_shield` lines. Only for a spawn drawn as an M2 creature. The change lasts until the zone changes; nothing is saved or sent to the server. |
| `/debug_m2_item_change` | For trying an M2 look on an item model before writing it in `m2/eq_item_model_overrides.txt` (docs/m2-models.md "Item models"): `/debug_m2_item_change 12345 19019` draws every spawn holding `IT12345` as holding Item.dbc row 19019's look; an M2's name in place of the row draws that M2; `primary` or `secondary` in place of the number takes what your target (yourself without one) holds in that hand. More `key=value` words after the look are a `[model n]` block's keys (`scale=1.2 turn=90 offset=0 0 1 kind=shield`). It prints the block to paste. `/debug_m2_item_change 12345 off` puts one back; `/debug_m2_item_change off` puts every one back. In the hands only (not the item preview or the ground). The change lasts until the zone changes; nothing is saved or sent to the server. Needs the M2 extension and a texture pack whose `m2/assets.txt` names the archive folder for itemdbc rows and archive models. |
| `/debug_m2_spell_change` | For trying an M2 look on an EQ spell before writing it in `m2/eqspell_overrides.txt` (docs/m2-models.md "Trying a look in game"): `/debug_m2_spell_change 5345 spell_visual=1007 cast_attach0_pitch=90` gives spell 5345 that `[spell 5345]` block in place of the file's, for its casts and anyone else's (`effect 13 ...` for an `[effect 13]` block), and prints the block to paste; any key of the file's blocks works (`landing_offset=0 0 1`). `/debug_m2_spell_change 5345` says what each stage of the spell plays now and why: which block gives it, its look, the models and sounds of the look's kits, and what does not read. `/debug_m2_spell_change 5345 off` puts the file's block back; `/debug_m2_spell_change off` every one; `/debug_m2_spell_change` alone lists the spells last cast near you, with their ids and effect numbers. The change lasts until the zone changes; nothing is saved or sent to the server. Needs the M2 extension. |
| `/debug_m2_spell_play` | For seeing an EQ spell's M2 look without casting it: `/debug_m2_spell_play 5345` plays its cast stage on you, then its landing on your target (yourself without one) when its cast time is up, with their particles and sounds, as the server's packets would; `casting` or `landing` after the id plays that one alone. Nothing is sent to the server, and no cast, buff or hit happens. Spell effects off (`/showspelleffects`) leave only the sounds. |
| `/debug_m2_creature_change` | For trying an M2 creature on a spawn before writing it in `m2/eq_race_model_overrides.txt` (docs/m2-models.md "Creature models"): `/debug_m2_creature_change 16880 1` draws your target (yourself without one) as `CreatureDisplayInfo` row 16880 at scale 1 (the scale is optional, 1 when not given), with the race block's animation choices if it has one; `/debug_m2_creature_change off` draws it as its own model again; `/debug_m2_creature_change` alone prints the `[race n]` block that draws it as it is drawn now (its `creaturedisplay`, `scale`, `held_scale` and any grips tried), to paste into the file. `skin1=<file>` to `skin3=<file>` after the scale replace the row's skins, and `held=<factor>` draws the items it holds that many times the size its scale gives them (a block's `held_scale`). `/debug_m2_creature_change sounds` lists the creature sounds of your target's row by EQ sound kind, and `/debug_m2_creature_change sound death` plays one kind on it now as the game would (`sound death eq`: EQ's own, to compare). The change lasts until the zone changes; nothing is saved or sent to the server. Needs the M2 extension and a texture pack whose `m2/assets.txt` names the archive folder or a CASC install. |
| `/debug_weather_show <kind> [1-10] \| off` | For checking the weather effects without waiting for the server's: shows a weather in the current zone on your own screen, played as if the server had sent it, with its fades, sounds, messages, fog and lightning. The kinds are what the client draws: `rain` and `snow` (intensity 5), `storm` and `blizzard` (rain and snow at 10, the full storm sky; rain strikes lightning at any intensity, as in the original), and `none` (no weather). A number from 1 to 10 after the kind sets the intensity in the server's scale (`/debug_weather_show snow 2`). The server's weather changes are held back meanwhile; `off` or `clear` shows the server's latest weather again, and a zone change ends it. Nothing is sent to the server. In an indoor zone the weather has no fades, sounds or lightning, as the server's has none there. |
| `/debug_hudstats [skip on\|off]` | For checking the HUD's redraw savings (docs/dev-ui.md "Kept windows"). `skip on` or `skip off` first switches `ui.skip_unchanged_refreshes` (saved), whether unchanged routine refreshes are skipped, to compare the two. Then, over the last 5 seconds, how often the HUD was drawn, how many routine refreshes were skipped and what painted the rest, the Lua windows and the other windows (the client's, plugins' such as HSMono's, scripts') drawn and kept per paint, then the Lua windows drawn every refresh with the call that makes them (these keep a refresh from being skipped), those never kept only because they keep a frame-stamped protocol (no bar to a skip), the other windows drawn or kept on the last paint, and every other window by name with the paints it was drawn and kept on over the same seconds (a window that comes and goes between paints shows there). Last, what woke the routine refreshes that painted for a Lua window (the first window found and the input that changed: a game area, motion, a timed redraw), and the zone packets that bumped every game area (the receive loop's catch-all), by opcode: the frequent ones are the ones to narrow to the areas their handlers change. In chat and the log; draws nothing itself. |
| `/chatmanager` | Open Modern's Chat Window Manager to edit windows, tabs, routing, formatting, and shared text filters. |
| `/chattabs [help]` | List Hailstone's chat tab commands. |
| `/chattabs status` | List chat windows by ID and bracket the selected tab in each window. |
| `/chattabs next`, `/chattabs prev` | Cycle through tabs in the current chat window. |
| `/chattabs new [title]`, `/chattabs close`, `/chattabs clear` | Add a tab to the current window, close the current tab, or clear its text. |
| `/chattabs rename [title]`, `/chattabs renamewindow [title]` | Change the tab name or the window title. Omit the title to open the rename dialog. |
| `/chattabs left`, `/chattabs right` | Move the current tab one place in its window. |
| `/chattabs detach`, `/chattabs move <window ID>`, `/chattabs combine` | Give the current tab its own window, move it to another window, or bring all tabs into the current window. |

### Settings by command

`/hssetting <name> [value]` sets a setting as Options does, at once and saved, from chat, a social, a hot button or a
script. The names are the ones UI packs use (`hs.Option`); case and underscores do not matter, and hailstone.ini's
`display.` may stand before them. The values are the words and numbers Options shows, with or without quotes.

| Name | Values |
|---|---|
| `light_tweak` | `Default`, `True Dark`, or one you added under Options > Graphics & Display > Lighting > Lighting - Tweaks |
| `lighting` | `classic`, `smooth`, `modern` (as `/lighting`) |
| `shadows` | `off`, `low`, `medium`, `high` |
| `view_distance` | 1 to 6, times the original's distance; steps of 0.25 |
| `grass_tweaks` | `Default`, `Old` |
| `render_scale` | 33 to 100 percent; it does nothing while the upscaler is off |
| `max_camera_distance` | 10 to 250 units |

Only these can be set: a script's line can run the command too, so options the player alone may change stay out. A new
one is a row of `kHsSettings` (`src/app/hs_settings.cpp`).

## Broadcast commands

All participating clients must use the same local messaging protocol and share a private cache under the same
OS account. Update them together. A restricted broadcast runs with the permissions both ends allow. The receiver
requires command permission and also chat permission for plain text. Remote add-ons cannot queue a local timer.

Hailstone's own: run a command on your other clients on this computer, whether they have a window or run as headless
boxes. They are E3's `/e3bc` commands under another name, and need neither E3 nor any script. They reach Hailstone
clients on this computer only, playing on the same server; E3 on MacroQuest does not hear them.

| Your other clients | This one too | Which characters |
|---|---|---|
| `/hsbc <line>`, `/hsbca <line>` | `/hsbcaa <line>` | All |
| `/hsbcz <line>` | `/hsbcza <line>` | Those in your zone |
| `/hsbcg <line>` | `/hsbcga <line>` | Your group |
| `/hsbcgz <line>` | `/hsbcgza <line>` | Your group, in your zone |
| `/hsbcr <line>` | `/hsbcra <line>` | Your raid, including extended rosters of up to 1,024 members |
| `/hsbcrz <line>` | `/hsbcraz <line>` | Your raid, in your zone |

| Command | What it does |
|---|---|
| `/hsbct <character> <line>` | Run the line on the client that plays that character. It says so when none does. |
| `/hsbcchannel <channel> <line>` | Run the line on the characters that joined the channel, yours too if it did. |
| `/hsbcjoin <channel>`, `/hsbcjoin`, `/hsbcleave <channel>` | Join a channel, list those joined, leave one. Kept for each character. |

**The line.** A line that starts with `/` is a command; anything else is shown as a chat line on those clients and
yours. Quotes are kept: `/hsbcaa /cast "Complete Heal"`.

**Filters** pick characters out of those a command reaches. Put them anywhere in the line, in quotes when they hold
more than one word: `/hsbcga /stand "/only|toon01 war clr"`.

| Filter | Who runs the line |
|---|---|
| `/only\|<who>` | Nobody but these. |
| `/not\|<who>` | Everybody but these. |
| `/include\|<who>` | These too, though `/only` or `/not` leaves them out. |
| `/exclude\|<who>` | Not these, though the others let them in. |

`<who>` is names, class short names (`WAR`, `CLR`), `me` (the sender) and the groups `Healers`, `Tanks`, `Melee`,
`Casters`, `Ranged`, `Plate`, `Chain`, `Leather` and `Silk`, in any case. A filter that gives the character's name counts
over one that gives its class or group.

**`${...}`** is read by the client that sends the line, so everyone runs it with the sender's values. To have each client
that runs it read its own, put `/noparse` in front, as with E3: `/noparse /hsbcaa /gsay ${Me.AltCurrency[2]}`. Or mix
the two in one line, writing `$\{...}` for what each reads itself: `/hsbca /tell ${Me.Name} I have $\{Me.PctMana} mana`.

**When it runs.** On the next frame, casting or not; a command of E3's then waits for E3, as `/e3bc` does. There is no
age limit: what comes while a character zones runs once it is in, and the zone commands then ask whether it is in the
sender's zone. Commands still waiting when a character camps out or loses its connection are dropped.

**Rules.** The server's command rules hold on both ends: for the broadcast command where it is sent (the
`broadcast_commands` group, docs/plugins.md "Command policy") and for the line where it runs. A line a script or
plugin sends runs with that add-on's permissions.

**Differences from E3:** quotes survive; `/include` and `/exclude` work beside a class name, and `/exclude` on its own; a
group or raid is the sender's as it stands when the line is sent; text without a `/` is a chat line in every command.
`/e3GlobalBroadcast` has no counterpart: use `/hsbcaa`.

`hailstone.ini` `broadcast.network = off` turns them off for a client, at its next start.

### From a Lua script

A script sends them as it runs any other command, with `mq.cmd` (docs/plugins.md "MacroQuest Lua scripts"):

```lua
local mq = require('mq')

mq.cmd('/hsbcga /stand "/only|toon01 war clr"')
mq.cmd.hsbcga('/stand') -- the same as mq.cmd('/hsbcga /stand')

local target = mq.TLO.Target.ID()
if target then mq.cmdf('/hsbct %s /target id %d', 'toon01', target) end
```

`${...}` works as in a typed line. In a quoted Lua string the backslash of `$\{...}` is doubled:

```lua
mq.cmd('/hsbcaa /gsay ${Me.PctMana}')                          -- everyone says the sender's
mq.cmd('/noparse /hsbcaa /gsay ${Me.AltCurrency[2]}')          -- each says its own
mq.cmd('/hsbca /tell ${Me.Name} I have $\\{Me.PctMana} mana')  -- both in one line
```

To run a function of yours on the other clients, make it a command with `mq.bind` in a script that runs on each of them,
and send that command:

```lua
local mq = require('mq')

mq.bind('/mybuffs', function(who)
    print('buffing ' .. (who or 'nobody'))
end)

while true do mq.delay(100) end
```

`/hsbcga /mybuffs toon01`, typed or sent with `mq.cmd`, then runs it on the whole group.

- The script needs the `commands` permission. The line runs on the other clients with the script's permissions, so a
  command the script may not use itself does not run there either.
- The function gets the command's words without the filters, which have done their work by then.
- `mq.cmd` does not wait for the other clients, and nothing comes back. For an answer, or to send data, use the actors
  (docs/plugins.md "Actors").

## Add-on and script commands

The client's MacroQuest-style layer adds these (docs/plugins.md, docs/navigation.md). When a script or plugin runs
one, the server's add-on rules decide whether it may.

| Command | What it does |
|---|---|
| `/lua run <script> [args...]`, `/lua stop [script]`, `/lua pause [script]`, `/lua list` | Lua scripts. |
| `/plugin list`, `/plugin <name> [load\|unload]` | Compiled plugins. |
| `/gems`, `/gemfall` | Toggle the optional Gemfall puzzle. The plugin registers both names while loaded with `/plugin gems load`. |
| `/nav ...` | Walk along the navigation mesh: `/nav target`, `/nav id <#>`, `/nav loc <y> <x> <z>`, `/nav door <name> [click]`, `/nav item [id <#> \| <name>] [click]`, `/nav stop`, `/nav status`, `/nav option ...`, `/nav help`. |
| `/afollow [on] [<distance>] [door\|nodoor] [spawn <id>]`, `/afollow off \| pause \| unpause \| help`, `/afollow debug [on\|off]` | Follow the target (or a spawn) along the way it walks, holding within the distance (10 at first); your movement keys stop it. `debug` writes a trace of the follow (and of your own place) to the log (docs/navigation.md). |
| `/moveto loc <y> <x> [z] \| id [#] \| dist <n> \| off` | Walk in a straight line, without the mesh; it stops within 10 unless `dist` (or `mdist`, also inline after `loc` or `id`) set another distance. |
| `/stick [<distance>] [behind] [id <#>]`, `/stick off`, `/stick pause`, `/stick unpause` | Stay with the target or a spawn. MQ2MoveUtils' `hold`, `snaproll`, `uw`, `delaystrafe`, `moveback` and `imsafe` are taken too (docs/navigation.md). |
| `/target ...`, `/face ...` | Target or face by MacroQuest's spawn search (`/target` is above). |
| `/mapfilter [help \| option [show\|hide\|on\|off] \| color R G B \| radius]` | MacroQuest's map filters: spawn types, colours, target lines, paths and circles, markers, vectors and custom spawn searches. Repeat `/mapfilter custom pc guild` after changing guilds to refresh the search. `vanilla` shows only the map background, without labels, marks, routes or overlays; navigation keeps working. Settings are shared by every character; a custom search lasts until cleared or the client exits. `on`/`off` are aliases for `show`/`hide`. `targetpath` is Hailstone's own: it keeps a silent server path on the target (MQ2Map's only lets a right-click on a map label through), asked once the target has stayed selected for half a second and at most once a second. NPC marks follow the server's map policy (docs/plugins.md "Map policy"), and a server whose `[commands]` rules deny `/mapfilter` switches the saved options off while you play there. The NPCs in Consider Colours and Line to Your Target controls set the same saved options. Find them in Modern's Options > Interface > Nameplate, spell and map conveniences or Gamepad's Options > QoL. |
| `/look <angle>` | Look up or down (MacroQuest's): 128 straight up, -128 straight down, 0 or nothing level. The look keys and Look Spring take it from there. |
| `/keypress <command> [hold\|release]` | Press a key command by name. |
| `/echo <text>` | Print a line to chat. As in MacroQuest, `\a` then a colour letter colours what follows (`\ayYellow \agGreen\ax`), `\n` breaks the line and `\\` is a backslash. A colour that comes from a `${...}` in a typed line (a server's text) does not colour. |
| `/beep [sound]` | Play a sound (MacroQuest's; scripts use it as an alert). With nothing given, the Beep sound chosen in Individual Sounds: the tone (1280 Hz for a quarter second, as MacroQuest), a short list of game sounds that suit an alert, or any sound of your game folder (the drop-down has a search). With a sound name or any game sound file (`/beep LevelUp.WAV`) it plays that instead; MacroQuest plays any file path, Hailstone only the game folder's own sounds, and a name it lacks plays the tone. All at the Beep volume. |
| `/foreground` | Bring the game's window to the front with the keyboard focus, as MacroQuest does (scripts use it to call a box set's window up). A minimized window is restored first, as it was: a maximized window stays maximized. On Wayland the desktop decides: while another program has the focus it may only mark the window as wanting attention. |
| `/hsbox attach <character>`, `/hsbox detach`, `/hsbox camp <character>`, `/hsbox camp-all`, `/hsbox close <character>`, `/hsbox close-all` | Hailstone's own: the box set's windows from the chat line, as the Box Set window's buttons. A character is named as it plays, or as its set's entry names it, or by its account, in any case. `attach` shows a box in this window (only a display login, a window that plays no character of its own, shows one; the box must be in the world); `detach` stops showing it, and it plays on. `camp` camps a box to character select, and `camp-all` every box of the set in the world (a window of the set camps itself). `close` ends a window or box of the set (a box in the world exits at once), and `close-all` ends every one but this window. While a box is shown, `/hsbox` stays the window's. |
| `/docommand <line>`, `/noparse <line>` | Run a line; run it without expanding `${...}`. |
| `/loadcfg <name>` | Run a `.cfg` file's command lines now, as MacroQuest does (docs/autoexec.md): a name from the character's, the server's or the global `cfg/` folder, or (typed by you only) a path to a `.cfg` file inside one of those folders. |
| `/invoke ${...}` | Read the line's `${...}` and do nothing else: what acts is the read, for MacroQuest's window methods (`${Window[InventoryWindow].DoOpen}`, `${Window[BigBankWnd].Child[BIGB_AutoButton].LeftMouseUp}`). Where the server's command rules block `/notify`, a method that clicks is refused from any line, and where they block `/invoke`, `DoOpen` and `DoClose` are. |
| `/squelch <line>` | Run a line without the chat lines it prints. |
| `/timed <deciseconds> <line>` | Run a line that many tenths of a second later (MacroQuest's). Its `${...}` are read when it runs; a local add-on's line is cancelled on logout, server switch, unload or a change in its capabilities. At most 1000 wait at once. |
| `/doortarget [id <n> \| <name>]`, `/doortarget clear` | Pick a door for `${DoorTarget}` (MacroQuest's): the one with that id, or the nearest whose name holds the text (the nearest door with no text); `clear` drops it. |
| `/itemtarget [id <n> \| <name>]`, `/itemtarget clear` | Pick a ground item (a temporary ground spawn) for `${ItemTarget}`: that drop id, or the nearest whose name holds the text; bare, the nearest. `clear` drops it. |
| `/makemevisible` | End your invisibility (MacroQuest's; the client's own MakeMeVisible). |
| `/removelev` | Click off every buff that levitates you, saying each (MacroQuest's). |
| `/removeaura <name>` | Remove each of your auras whose name holds the text, any case (MacroQuest's). |
| `/removebuff [-pet\|-both] <name>` | Click off the first of your buffs or songs whose name holds the text, any case; `=name` for the whole name only. The name is the rest of the line, or the text between quotes. `-pet` clicks off your pet's instead, `-both` your pet's and then yours. Detrimental buffs stay (MacroQuest's). |
| `/removepetbuff <name>` | Click off your pet's first buff whose name holds the text, as `/removebuff -pet` (MacroQuest's). |
| `/popup <text>`, `/popcustom [colour] [seconds] <text>`, `/popupecho [colour] [seconds] <text>` | Show a line in the centre of the screen (the game's own large text), as MacroQuest does. `/popup` shows the whole line in light blue for 3 seconds. The other two read a leading number as the colour (the game's chat colour numbers) and a second number as the seconds, at most 60 (a longer hold is cut to 60 seconds: a deliberate difference, as MacroQuest takes any); `/popupecho` also writes `Popup:: <text>` to chat. MacroQuest's colour codes are left out of the screen text (a deliberate difference: MacroQuest shows them as written) and kept in the chat line, where the typed `\a` codes of `/echo` work too (a Hailstone addition). |
| `/memspell <gem> "<spell>"` | Memorize a spell from your book into gem 1..12, by its exact name (any case) or its id (MacroQuest's; as the spell sets do it). Nothing for a spell not in the book or above your level (the level the spell book shows, a server plugin's on a multiclass server). |
| `/click left target`, `/click right target` | Click your target as the mouse would (MacroQuest's): a left click with an item on the cursor gives it; a right click loots, talks and the rest. MacroQuest's other places (`center`, a screen point ...) are not supported. |
| `/itemnotify <slot> <notification>`, `/itemnotify in <bag> <n> <notification>`, `/itemnotify "<item>" <notification>` | Click an item slot (MacroQuest's): `leftmouseup` picks up, puts down or loots as a left click does; `rightmouseup` uses, reads or opens and closes a bag; `rightmouseheld` shows the item. Slots: 0..33, the worn slots' names, `pack1`..`pack10`, `cursor`, `loot1`.., `bank1`..`bank24`, `sharedbank1`..`2`, `trade1`.., `enviro1`..; in a bag (`pack`, `bank` or `sharedbank`), slot n counted from 1; an item by its exact name or `#id`. A bag's slot works whether or not its window is open. |
| `/notify <window> <child> leftmouseup\|rightmouseup\|listselect <n>\|tabselect <n>\|newvalue <n>` | Click a window's child, select row or tab n (from 1), or set a slider, as MacroQuest's: `/notify TradeWnd TRDW_Trade_Button leftmouseup`. A child is named by its ScreenID or its XML item name, in any case (`CD_Yes_Button`, `TSEL_AcceptButton`, `BIGB_AutoButton`), and a page by its own name (`TBW_PersonalPage`). `listselect` counts the window's own rows (a merchant's in its own order, unusable items hidden unless Show All), not a pack's sorted or searched view, so a script gets the same row with or without a UI. What E3 uses runs from the client's state, the same with or without a UI loaded: trade and give accept and cancel; loot all and done; the confirmation's and large dialog's yes and no; task select (its list, accept, decline); the respawn window (its list, select); bank auto and done; tribute activate; raid lock and unlock; the merchant (its list, buy, sell, done); the quantity dialog (`QTYW_Slider newvalue`, accept); the inventory's coin buttons and Alt. Currency page (its list, reclaim, create item). The windows show the same selections. A script's or plugin's Yes on a destroy's or a guild disband's question is refused (only the player answers it). Anything else goes to the stock window when a UI is loaded. |
| `/nomodkey <line>`, `/shiftkey <line>`, `/ctrlkey <line>` | Run a line with the modifier keys forced off, or Shift or Ctrl held, for the clicks it makes (MacroQuest's): `/shiftkey /itemnotify pack1 leftmouseup` picks up a whole stack. Without them a command's click reads the keyboard. |

In a social's lines, `/pause` waits and `/timer` sets the button's cooldown (docs/dev-ui.md).

## GM-only commands

These need a GM account and are not commands at all for other players, as in the original. On EQEmu, most of what a
GM does goes through the server's `#` commands instead.

- `/find <name>` (Hailstone: a path to the named spawn or the target. For everyone, the Find window does this: Ctrl+F.)
- Not run by Hailstone: `/shownpcnames`, `/private`, `/goto`, `/becomenpc`, `/searchcorpse`, `/emoteworld`,
  `/emotezone`, `/summon`, `/summoncorpse`, `/broadcast`, `/lastname`, `/zone`, `/kick`, `/kill`, `/delcorpse`,
  `/hideme`, `/servers`, `/height`, `/selfkill`, `/toggletell`, `/inquire`, `/praise`, `/warn`, `/approval`,
  `/adventure`.

## Commands not supported

These are in the original client's table but answer "not supported by this client yet". Most are the publisher's
own services or test commands with nothing behind them on an EQEmu server.

`/adriver` `/sdriver` `/aggressive` `/beta` `/betabuff` `/dopropertinting` `/eqplayersguildupdate`
`/eqplayersupdate` `/facebook` `/fb` `/kickplayers` `/mcicontrol` `/resetCreationServer`
`/share` `/system` `/testbuffme` `/testcopy` `/tweet` `/twitter` `/voicechat` `/webupdate` `/welcomescreen`

Left out on purpose, so they answer as unknown commands: the voice macros (`/vplay`, `/vtell`, `/vgroup`,
`/vraid`), `/mp3` (Hailstone has no music player), `/legendsofnorrath` and `/tcg`.

## Keys

Every key command can be rebound in **Options > Controls**, two keys each, with or without Shift, Ctrl and Alt.
Modern shows the list under **Key Bindings**. The
middle mouse button and up to five side buttons bind like keys (MOUS MID, MOUS AUX1..AUX5). A key bound to more than
one command is shown in red there and runs each of them. Bindings are saved in `hailstone.ini`, for every
character.

Choose **Diagnostics** beside **Default Keys** in **Options → Controls** to review conflicting shortcuts
and broken hotbuttons. The number on the button counts the current findings. You can also use
**EQ → Help → Keybinding Diagnostics** (**All Windows → Help** on Gamepad) or type `/keydiagnostics`.
**Game Help** in the same submenu opens the help pages.

Select a conflict to choose which action keeps the shortcut, or **Keep both** if you use it intentionally.
To remap an action, click its **Primary** or **Alternate** key and press a new shortcut. **Escape** cancels
the assignment. Right-click a key to clear it. On Gamepad, focus the key and use **A** to assign or **X** to clear.
If the new shortcut is in use, review the affected actions. **Move here** removes it from those actions,
**Keep both** shares it, and **Cancel** leaves each assignment alone. Other shortcuts stay in place.
Capturing a new shortcut needs a keyboard on the character's local client.
The scanner excludes chat-only reply cycling, so the default Tab shortcut for targeting works without a warning.
You can leave either or both key slots empty, even for an action with a default shortcut.
Broken links show the bar, page and button. Choose a replacement or clear just that button.
**Apply changes** saves the reviewed choices. **Revert** or closing the window drops the draft.
You can keep an intentional setup for this session and use **Rescan** to review it again.

The defaults below are the original's. Movement uses WASD unless `UseWASDDefault=0` is set in `hailstone.ini`; then
the number pad moves you and **D** ducks.

### Movement

| Action | Key | Second key |
|---|---|---|
| Forward / back | W / S (Num 8 / Num 2) | Up / Down |
| Turn left / right | A / D (Num 4 / Num 6) | Left / Right |
| Jump | Space | |
| Duck | X (D) | |
| Auto run | Num Lock | |
| Move down (swimming, flying) | End | |
| Look up / down | Num 9 / Num 3 | Page Up / Page Down |
| Center view | Num 5 | Home |
| Sit / stand | Ctrl+S | |
| Run / walk | Ctrl+R | |
| Mouse look | F12 | |

### Targeting

| Action | Key | Second key |
|---|---|---|
| Target yourself, then your pet | F1 | |
| Target group member 1..5, then their pet | F2..F6 | |
| Target nearest player | F7 | |
| Target nearest NPC | Tab | F8 |
| Consider | C | |
| Hail | H | |
| Auto attack | Q | |
| Use (doors, objects) | U | |

**Tab is Hailstone's change:** the original put Tab on "toggle target" and F8 on the nearest NPC. Tab, F8 and the NPC
cycle skip NPCs you cannot see, as the original's F8 does, and (Hailstone) NPCs off screen. In Modern, Options >
Interface > Targeting > Targeting - Tab Key has **Tab Target Through Walls and Doors** and **Tab Target Off-Screen**. In Gamepad, Options > Interface has
**Target through walls and doors** and **Target off-screen**. Each turns its test off on its own
(docs/mechanics.md "The NPC target keys").

### Hot buttons, spells and abilities

| Action | Key |
|---|---|
| Hot button 1..12 of bar 1 | 1..0, -, = |
| Hot bar page 1..10 | Shift+1..Shift+0 |
| Cast spell gem 1..12 | Alt+1..Alt+0, Alt+-, Alt+= |
| Combat ability 1..8 | Ctrl+1..Ctrl+8 |
| Stop casting | Shift+S |

The other bars' buttons, pages, potion belt slots and extended target slots have keys to bind but none by default.

While a spell is cast, or another request waits on the server (an item click, memorizing), RoF2 refuses every hot
button with "You can't use that command right now." Hailstone's option `buttons_while_casting` (hailstone.ini
`game.buttons_while_casting`, Options > Gameplay > Casting & Buffs in Modern or Options > Game in Gamepad, on by default) still presses the buttons
that can neither cast, use an item nor use a skill: socials, actions (who, invite, sit, the windows), pet commands and
leadership abilities (`game::free_while_pending`). A social's lines are commands, a plugin's or a script's too, and
each keeps its own checks, so one that would cast or use an item is refused by that command. Spell gem, skill, combat
ability, attack and item buttons stay refused. While stunned the option still presses a social, so its plugin and
script commands run (each refuses on its own when it cannot act: the pet command, camp, a cast); every other button
stays refused as in RoF2. Off, every hot button is refused in both cases as in RoF2. Commands a plugin or script sends by itself (`mq.cmd`) were never held by this check.

### Chat

| Action | Key |
|---|---|
| Start typing | Enter |
| Start a command | / |
| Start a chat server line | ; or [ |
| Say / emote mode | ' / Shift+; |
| Tell | T |
| Reply | R |
| Cycle the players who told you | Tab / Shift+Tab (on a `/tell` or `/rtarget` line) |
| Target the last player who told you | Ctrl+T |
| Earlier / later lines you sent | Shift+Up / Shift+Down (Shift+Num 8 / Shift+Num 2) |
| Scroll chat a page | Shift+Page Up / Shift+Page Down (Shift+Num 9 / Shift+Num 3) |

### Camera

| Action | Key | Second key |
|---|---|---|
| Next camera | F9 | |
| Zoom in / out | Num 7 / Num 1 | Insert / Delete |
| Camera forward / back | Alt+Num 8 / Alt+Num 2 | Alt+Up / Alt+Down |
| Camera left / right | Alt+Num 4 / Alt+Num 6 | Alt+Left / Alt+Right |
| Camera pitch up / down | Alt+Num 9 / Alt+Num 3 | Alt+Page Up / Alt+Page Down |
| View distance nearer / farther | Shift+- / Shift+= | |
| Screenshot | Num - | |

From first person or the centered view behind you, press **F9** once for the right shoulder and again for
the left. The next press goes to overhead. **Options > Graphics & Display > Camera > Shoulder Offset** (Gamepad:
**Options > Camera**) adjusts both sides. At 0% the cycle skips both shoulders. The six original views (first
person, overhead, chase, user 1, user 2 and tether) also have individual keys to bind.

### Windows and actions

| Window or action | Key | | Window or action | Key |
|---|---|---|---|---|
| Inventory | I | | Spell book | Ctrl+B |
| Open or close all bags | Shift+B | | Spell gems | Alt+S |
| Map | Backspace, M | | Alternate advancement | V |
| Find window | Ctrl+F | | Leadership | L |
| EQ menu | Alt+M | | Combat abilities | Alt+C |
| Options | Alt+O | | Auras | Shift+A |
| Player | Alt+Y | | Bandolier | B |
| Group | Alt+P | | Potion belt | Shift+P |
| Target | Alt+T | | Titles | Shift+T |
| Buffs | Alt+B | | Tasks | Alt+Q |
| Short buffs | Alt+E | | Expeditions | Alt+Z |
| Hot bar 1 | Alt+H | | Tribute benefits | Alt+U |
| Compass | Alt+D | | Raid | Alt+R |
| Friends | Alt+F | | Guild management | Alt+G |
| Pet | Alt+F1 | | Journal | Alt+J |
| Mail | Ctrl+E | | Story | Alt+N |
| Bazaar (trader) | Alt+I | | PvP stats | Ctrl+P |
| Bazaar search | Alt+A | | Housing items | Shift+I |
| Actions: abilities / combat / socials / main | Ctrl+A / Ctrl+C / Ctrl+O / Ctrl+M | | Who | Ctrl+W |
| Invite or follow | Ctrl+I | | Disband | Ctrl+D |
| Camp | Ctrl+X | | Adventures (LDoN) | Alt+V |

Housing item placement has its keys on Shift+Z, Shift+Q, Shift+W, Shift+E, Shift+R, Shift+D, Shift+F and Shift+G.

F10 toggles all in-game UI presentations, including addon windows, captions and selection/navigation overlays. Press it again to restore the interface; its window visibility and layout settings are retained. Remap **Toggle UI Display** in Options > Controls (either binding). Loading and pregame screens remain visible.

F11 toggles the **Network Bar**, which starts hidden. It uses the existing network statistics binding in Options > Controls.

Bound by default but doing nothing in Hailstone yet: Alt+W (selector window),
Alt+K (music player), Shift+Alt+R (release the mouse cursor), and the voice
keys Num + and Ctrl+Tab (Hailstone has no voice chat).

### Fixed shortcuts

These shortcuts are fixed.

| Key | What it does |
|---|---|
| Print Screen | Take a screenshot, unless you bound Print Screen to another command. |
| Alt+Enter | Center the mouse pointer. |
| Ctrl+Shift+D | The developer windows (info panel, spawn list, Plugins & Lua). |
| Ctrl+Shift+P | The performance window. |
| Up / Down, Enter, Esc | Character select: next or previous character, enter the world, quit. |

### Modern UI

| Shortcut | What it does |
|---|---|
| Drag a frame, or Alt+drag | Move a HUD frame. |
| Right-click a frame | Its menu: lock, layout mode, scale, opacity, reset, hide. |
| Alt+right-click | The client's window menu, where the game has a menu of its own. |
| Ctrl+mouse wheel | Scale the window or menu under the pointer. |
| Double-click a title bar | Roll the window up or down. |
| Ctrl+Enter | Accept in the social editor. |
| Tab | Complete a slash command in the social editor. |
| Ctrl+A, Ctrl+click, Shift+click | Select rows in the Advanced Inventory and the journal. |
| Enter | Run the search in the bazaar, barter, marketplace and tradeskill windows. |

## Mouse

- **Left click** a spawn to target it. Left click picks up and puts down items.
- **Right button held** is mouse look; while it is held, the turn keys strafe.
- **Mouse wheel** zooms between first person and the camera behind you.
- **Right click** a player to open a menu (Hailstone's: the original opened a trader's shop, a buyer's barter
  window, or inspected the player); right click an item to use it.
- **Hold the right button** on an item to see its display, or **Alt + left click** it: an inventory or bag slot, or
  any window's item slot. Neither picks the item up. **Alt + left click** a buff icon (yours, the target's or your
  pet's) for its Spell Info, which a right click offers in the buff's menu.
- **Hold the left button** on an inventory or bag item, or drag it off the slot, and let go over a hot bar to make
  a hot button for it. With Alt held, the button is for the slot instead of the item.
- In the map: wheel to zoom, drag to pan, right click for "Find a path here".
