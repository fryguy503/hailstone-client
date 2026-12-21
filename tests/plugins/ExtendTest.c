/* A test plugin for the server extension interface (sdk/hailstone_plugin.h, ABI 2; tests/native_extension_test.cpp):
 * it sets class masks, pets, switches and vitals from InitializePlugin and answers a few hooks. /exton and /extoff
 * switch it active and inactive; /extclass <id> [name [short]] names a class (set_class_name; no name: NULL);
 * /extnewclass <id> <like> [name [short]] registers a new class (register_class; it says the result).
 *
 * Also built with an ABI 1 declaration, with a shortened hook table and as a pre-0.7
 * library whose retired exports the host must reject. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hailstone_plugin.h"

#if defined(HAILSTONE_TEST_RETIRED)
const PluginHostApi* host = 0;
HAILSTONE_EXPORT uint32_t nmsc_plugin_abi(void) { return 1; }
HAILSTONE_EXPORT void nmsc_plugin_set_host(const PluginHostApi* h) { host = h; }
#elif defined(HAILSTONE_TEST_ABI1)
const PluginHostApi* host = 0;
HAILSTONE_EXPORT uint32_t hailstone_plugin_abi(void) { return 1; }
HAILSTONE_EXPORT void hailstone_plugin_set_host(const PluginHostApi* h) { host = h; }
HAILSTONE_EXPORT void InitializePlugin(void) { WriteChatf("[ExtendTestV1] loaded"); }
#else
HAILSTONE_PLUGIN

static void ext_on(void* user, const char* args) {
    (void)user;
    (void)args;
    host->set_active(host->host, 1);
}

static void ext_off(void* user, const char* args) {
    (void)user;
    (void)args;
    host->set_active(host->host, 0);
}

static void ext_contribution(void* user, const char* args) {
    HailstoneUiContribution entry = {sizeof entry, HAILSTONE_UI_CONTRIBUTION_DISABLED, "sample",
        "OptionsWindow", "setting:vsync", args, "Open settings", "/exton"};
    (void)user;
    if (!HAILSTONE_HOST_HAS(host, set_ui_contribution) || !HAILSTONE_HOST_HAS(host, remove_ui_contribution)) return;
    if (strcmp(args, "clear") == 0) {
        WriteChatf("contribution removed %d", host->remove_ui_contribution(host->host, entry.id));
        return;
    }
    if (strcmp(args, "short") == 0) entry.size = sizeof entry.size;
    /* "escape <setting>": the same entry on one of the rows that may never be disabled; "notice <setting>": a notice
     * there without the flag. */
    if (strncmp(args, "escape ", 7) == 0 || strncmp(args, "notice ", 7) == 0) {
        static char target[64];
        snprintf(target, sizeof target, "setting:%s", args + 7);
        entry.target = target;
        entry.text = "Managed by ExtendTest";
        if (args[0] == 'n') entry.flags = 0;
    }
    WriteChatf("contribution written %d", host->set_ui_contribution(host->host, &entry));
}

static void ext_class(void* user, const char* args) {
    unsigned id = 0;
    char name[64] = "", short_name[16] = "";
    int n;
    (void)user;
    if (!HAILSTONE_HOST_HAS(host, set_class_name)) return;
    n = sscanf(args ? args : "", "%u %63s %15s", &id, name, short_name);
    host->set_class_name(host->host, id, n >= 2 ? name : NULL, n >= 3 ? short_name : NULL);
}

static void ext_new_class(void* user, const char* args) {
    unsigned id = 0, like = 0;
    char name[64] = "", short_name[16] = "";
    int n;
    (void)user;
    if (!HAILSTONE_HOST_HAS(host, register_class)) return;
    n = sscanf(args ? args : "", "%u %u %63s %15s", &id, &like, name, short_name);
    WriteChatf("register_class %d", host->register_class(host->host, id, n >= 3 ? name : NULL,
                                                         n >= 4 ? short_name : NULL, like));
}

static int is_spellcaster(int* out) {
    *out = 1;
    return 1;
}

static uint32_t guild_member_classes(uint32_t value) { return value >= 1000 ? value - 1000 : 0; }

static const char* label(int id, const char* text) {
    (void)text;
    return id == 42 ? "plugin label" : NULL;
}

static int hide_xtarget_slot(int slot) { return slot == 19; }
static uint32_t spell_id_limit(void) { return 90000u; }

static int skill_gate(int32_t skill, uint32_t mask, int32_t profile_skill, int* has) {
    (void)mask;
    (void)profile_skill;
    if (skill != 53) return 0;
    *has = 0;
    return 1;
}

static int who_lines(const HailstoneWho* who, HailstoneLineFn add, void* ctx) {
    char line[128];
    snprintf(line, sizeof line, "who: %u", (unsigned)who->count);
    add(ctx, line);
    if (who->count) {
        const HailstoneWhoEntry* e = HAILSTONE_WHO_ENTRY(who, 0);
        snprintf(line, sizeof line, "%s level %u", e->name, (unsigned)e->level);
        add(ctx, line);
    }
    return 1;
}

static const char* item_level_line(uint32_t spell_id) { return spell_id == 7 ? "Level Needed: test" : NULL; }

static int item_right_click(const HailstoneItemSlot* slot) {
    if (slot->slot != HAILSTONE_SLOT_CURSOR) return 0;
    WriteChatf("[click] cursor");
    return 1;
}

static const char* list_level(const HailstoneItem* item) { return item->id == 5001 ? "L42" : NULL; }

/* The maps: the group member (labelled with its con colour) and the rat (green, layer 1); nothing else. */
static int map_spawn(const HailstoneSpawn* s, HailstoneMapSpawn* out) {
    if (s->in_group) {
        snprintf(out->label, sizeof out->label, "%s con %u", s->name, (unsigned)s->con_color);
        return 1;
    }
    if (s->id != 10) return 0;
    out->color = 0x00aa00;
    out->layer = 1;
    return 1;
}

/* /extnext <id>: next_spawn after that id. */
static void ext_next(void* user, const char* args) {
    HailstoneSpawn s;
    (void)user;
    s.size = sizeof s;
    if (host->next_spawn(host->host, (uint32_t)strtoul(args ? args : "0", NULL, 10), &s))
        WriteChatf("[next] %u", (unsigned)s.id);
    else
        WriteChatf("[next] none");
}

/* /extread: the readers, printed. */
static void ext_read(void* user, const char* args) {
    HailstonePlayer p;
    HailstoneSpawn s;
    HailstoneSpell sp;
    HailstoneItem it;
    HailstoneBuff b;
    HailstoneItemSlot bag = {0, 24, 0, -1};
    uint32_t id = 0;
    int count = 0;
    char buf[64];
    struct {
        uint32_t size;
        uint32_t spawn_id;
    } old;
    (void)user;
    (void)args;
    p.size = sizeof p;
    if (host->get_player(host->host, &p))
        WriteChatf("[read] player %s %u class %u target %u group %d hp %lld/%lld", p.name, (unsigned)p.level,
                   (unsigned)p.class_id, (unsigned)p.target_id, (int)p.in_group, (long long)p.cur_hp, (long long)p.max_hp);
    s.size = sizeof s;
    while (host->next_spawn(host->host, id, &s)) {
        id = s.id;
        ++count;
    }
    WriteChatf("[read] spawns %d", count);
    if (host->get_spawn(host->host, 10, &s)) WriteChatf("[read] spawn %s npc %d", s.name, (int)s.is_npc);
    sp.size = sizeof sp;
    if (host->get_spell(host->host, 11, &sp)) WriteChatf("[read] spell %s cleric %u", sp.name, (unsigned)sp.class_level[1]);
    it.size = sizeof it;
    if (host->get_item(host->host, &bag, &it)) WriteChatf("[read] item %s x%u", it.name, (unsigned)it.stack_count);
    b.size = sizeof b;
    if (host->get_buff(host->host, 0, &b)) WriteChatf("[read] buff %u", (unsigned)b.spell_id);
    if (HAILSTONE_HOST_HAS(host, spell_id_limit) && HAILSTONE_HOST_HAS(host, spell_data_ready))
        WriteChatf("[read] spell limit %u ready %d", (unsigned)host->spell_id_limit(host->host),
                   host->spell_data_ready(host->host));
    WriteChatf("[read] eqstr %d", host->eqstr(host->host, 999999, NULL, 0, buf, sizeof buf));
    /* A struct as an older plugin knew it: only its own fields are written. */
    old.size = sizeof old;
    old.spawn_id = 0;
    host->get_player(host->host, (HailstonePlayer*)(void*)&old);
    WriteChatf("[read] old %u size %u", (unsigned)old.spawn_id, (unsigned)old.size);
}

/* /extmore: the rest of the host (folders, zone names, actions, the camera), printed. */
static void ext_more(void* user, const char* args) {
    char buf[512];
    uint32_t augs[6] = {1, 2, 3, 4, 5, 6};
    HailstonePlayer p;
    HailstoneServer sv;
    (void)user;
    (void)args;
    host->write_chat_color(host->host, "[more] yellow", 15);
    WriteChatf("[more] server %d %s", host->server_config_dir(host->host, buf, sizeof buf), buf);
    buf[0] = 0;
    WriteChatf("[more] character %d %s", host->character_config_dir(host->host, buf, sizeof buf), buf);
    buf[0] = 0;
    host->zone_name(host->host, 1, buf, sizeof buf);
    WriteChatf("[more] zone %s %d", buf, host->zone_name(host->host, 999999, buf, sizeof buf));
    host->set_window_pet(host->host, 301);
    host->clear_spell_recovery(host->host);
    host->close_spell_book(host->host);
    WriteChatf("[more] inspect %d", host->inspect_item(host->host, 5001, augs));
    host->set_max_camera_distance(host->host, 90.0f);
    WriteChatf("[more] camera %d", (int)host->max_camera_distance(host->host));
    p.size = sizeof p;
    if (host->get_player(host->host, &p))
        WriteChatf("[more] player pet %u stand %u casting %u", (unsigned)p.pet_id, (unsigned)p.stand_state,
                   (unsigned)p.casting_spell_id);
    host->set_hot_button(host->host, 1, 2, 3, "HA1,A-1,0000000000000000,0,Attack");
    host->set_hot_bar_page(host->host, 1, 4);
    buf[0] = 0;
    WriteChatf("[more] hot %d %s page %d bad %d", host->hot_button(host->host, 1, 2, 3, buf, sizeof buf), buf,
               (int)host->hot_bar_page(host->host, 1), host->hot_button(host->host, 10, 0, 0, buf, sizeof buf));
    WriteChatf("[more] skill %d aa %u none %u", (int)host->skill(host->host, 53),
               (unsigned)host->aa_value(host->host, 777), (unsigned)host->aa_value(host->host, 778));
    sv.size = sizeof sv;
    if (host->server_info(host->host, &sv))
        WriteChatf("[more] server_info %s|%s|%u|%s|%s", sv.name, sv.host, (unsigned)sv.port, sv.world, sv.world_host);
    else
        WriteChatf("[more] server_info none");
}

/* For its Lua windows: info(text, {key = ...}) gives {echo, field, level, rows = {1, 2, 3}}; an option "mode". */
static int mode = 2;
static int get_mode(void* user) {
    (void)user;
    return mode;
}
static void set_mode(void* user, int value) {
    (void)user;
    mode = value;
}

static void out_int(HailstoneOut* out, int64_t i) {
    HailstoneValue v;
    memset(&v, 0, sizeof v);
    v.kind = HAILSTONE_INT;
    v.i = i;
    host->out_value(host->host, out, &v);
}

/* p.nodes({{}, {42, 'A\0B'}}, {kind='mixed', [9]=false}, nil). A plugin can traverse
 * a table without relying on the order in which Lua supplied its fields. */
static int ui_nodes(void* user, const HailstoneArgs* args, HailstoneOut* out) {
    HailstoneArgNode node;
    HailstoneValue old;
    size_t path[2] = {0, 0};
    int fields = 0;
    (void)user;
    if (!HAILSTONE_HOST_HAS(host, arg_node) ||
        !host->arg(host->host, args, 0, &old) || old.kind != HAILSTONE_TABLE ||
        !host->arg_node(host->host, args, 0, NULL, 0, &node) || node.value.kind != HAILSTONE_ARG_ARRAY ||
        node.count != 2 || node.key ||
        !host->arg_node(host->host, args, 0, path, 1, &node) || node.value.kind != HAILSTONE_ARG_ARRAY ||
        node.count || node.key) return 0;
    path[0] = 1;
    if (!host->arg_node(host->host, args, 0, path, 2, &node) || node.value.kind != HAILSTONE_INT ||
        node.value.i != 42 || node.key) return 0;
    path[1] = 1;
    if (!host->arg_node(host->host, args, 0, path, 2, &node) || node.value.kind != HAILSTONE_STRING ||
        node.string_size != 3 || memcmp(node.value.s, "A\0B", 3) != 0) return 0;
    if (!host->arg_node(host->host, args, 1, NULL, 0, &node) || node.value.kind != HAILSTONE_TABLE ||
        node.count != 2) return 0;
    for (path[0] = 0; path[0] < 2; ++path[0]) {
        if (!host->arg_node(host->host, args, 1, path, 1, &node) || !node.key) return 0;
        if (node.key_size == 4 && strcmp(node.key, "kind") == 0 && node.value.kind == HAILSTONE_STRING &&
            strcmp(node.value.s, "mixed") == 0) fields |= 1;
        if (node.key_size == 1 && node.key[0] == '9' && node.value.kind == HAILSTONE_BOOL && !node.value.i)
            fields |= 2;
    }
    if (!host->arg_node(host->host, args, 2, NULL, 0, &node) || node.value.kind != HAILSTONE_NIL ||
        host->arg_node(host->host, args, 3, NULL, 0, &node) ||
        host->arg_node(host->host, args, 1, path, 1, &node) ||
        host->arg_node(host->host, args, 0, NULL, 1, &node) ||
        host->arg_node(host->host, args, 0, path, HAILSTONE_ARG_MAX_DEPTH + 1, &node)) return 0;
    out_int(out, fields);
    return 1;
}

static int ui_info(void* user, const HailstoneArgs* args, HailstoneOut* out) {
    HailstoneValue v, k;
    HailstonePlayer p;
    int i;
    (void)user;
    host->out_begin_table(host->host, out);
    if (host->arg(host->host, args, 0, &v) && v.kind == HAILSTONE_STRING) {
        host->out_key(host->host, out, "echo");
        host->out_value(host->host, out, &v);
    }
    if (host->arg_field(host->host, args, 1, "key", &k) && k.kind == HAILSTONE_STRING) {
        host->out_key(host->host, out, "field");
        host->out_value(host->host, out, &k);
    }
    p.size = sizeof p;
    if (host->get_player(host->host, &p)) {
        host->out_key(host->host, out, "level");
        out_int(out, p.level);
    }
    host->out_key(host->host, out, "rows");
    host->out_begin_array(host->host, out);
    for (i = 1; i <= 3; ++i) out_int(out, i);
    host->out_end(host->host, out);
    host->out_end(host->host, out);
    return 1;
}

HAILSTONE_EXPORT const HailstoneHooks* hailstone_plugin_hooks(void) {
    static HailstoneHooks hooks;
    memset(&hooks, 0, sizeof hooks);
    hooks.size = sizeof hooks;
    hooks.is_spellcaster = is_spellcaster;
    hooks.guild_member_classes = guild_member_classes;
    hooks.label = label;
    hooks.hide_xtarget_slot = hide_xtarget_slot;
    hooks.skill_gate = skill_gate;
    hooks.who_lines = who_lines;
    hooks.item_level_line = item_level_line;
    hooks.item_right_click = item_right_click;
    hooks.list_level = list_level;
    hooks.map_spawn = map_spawn;
    hooks.spell_id_limit = spell_id_limit;
#ifdef HAILSTONE_TEST_NEW_HOOKS
    hooks.size = offsetof(HailstoneHooks, spell_id_limit);
#endif
    return &hooks;
}

HAILSTONE_EXPORT void InitializePlugin(void) {
    HailstonePet pets[2] = {{300, 13}, {301, 13}};
    HailstoneVitals v;
    memset(&v, 0, sizeof v);
    v.has = HAILSTONE_VITAL_MAX_HP;
    v.max_hp = 1234;
    host->set_flag(host->host, HAILSTONE_FLAG_WIDE_ITEM_LINKS | HAILSTONE_FLAG_HIDE_ANY_CLASS, 1);
    host->set_player_classes(host->host, 0x3);
    host->set_character_classes(host->host, "Gennro", 0x8001);
    host->set_pet_list(host->host, pets, 2);
    host->set_vitals(host->host, &v);
    AddCommand("/exton", ext_on, 0);
    AddCommand("/extoff", ext_off, 0);
    AddCommand("/extcontribution", ext_contribution, 0);
    AddCommand("/extread", ext_read, 0);
    AddCommand("/extmore", ext_more, 0);
    AddCommand("/extclass", ext_class, 0);
    AddCommand("/extnewclass", ext_new_class, 0);
    AddCommand("/extnext", ext_next, 0);
    host->add_ui_function(host->host, "info", ui_info, 0);
    host->add_ui_function(host->host, "nodes", ui_nodes, 0);
    host->add_option(host->host, "mode", "Mode", 0, 3, get_mode, set_mode, 0);
    if (HAILSTONE_HOST_HAS(host, add_option_in_section)) {
        host->add_option_in_section(host->host, "Display", "scale", "Scale", 0, 5, get_mode, set_mode, 0);
        host->add_option_in_section(host->host, "Invalid\nsection", "scale", "Invalid", 0, 5, get_mode, set_mode, 0);
    }
    host->add_menu(host->host, "Ext Window", "/exton");
}

HAILSTONE_EXPORT void ShutdownPlugin(void) {
    RemoveCommand("/exton");
    RemoveCommand("/extoff");
    RemoveCommand("/extcontribution");
    RemoveCommand("/extread");
    RemoveCommand("/extmore");
    RemoveCommand("/extclass");
    RemoveCommand("/extnewclass");
    RemoveCommand("/extnext");
}
#endif
