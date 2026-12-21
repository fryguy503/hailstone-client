from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import addon_api
import check_public_api as api

SDK = """
#define HAILSTONE_PLUGIN_ABI 4
typedef int (*Callback)(void* context);
#pragma pack(push, 1)
typedef struct Row { int x; float y; } Row;
#pragma pack(pop)
typedef struct HailstoneHooks { int first; } HailstoneHooks;
typedef struct PluginHostApi { int size; void (*run)(int n); } PluginHostApi;
"""


def sample(text=SDK):
    return dict(api.sdk_contract(text), ui={"session.InGame": "METHOD"})


class ContractTests(unittest.TestCase):
    def test_alias_gate_hook_and_constant_values_require_review(self):
        catalog = ('UI_HOOK_POLICY("Read")\nUI_METHOD("Read", "session", "Value", kCapRead | kCapUi)\n'
                   'UI_CONSTANT("Slot", "inventory", "Slot")\n')
        def surface(source, slot="1"):
            return dict(sample(), ui=api.ui_contract(source, {"Slot": {"value": slot}}))
        old = surface(catalog)
        self.assertFalse(list(api.changes(old, surface(catalog.replace("kCapRead | kCapUi", "kCapUi|kCapRead")))))
        for changed in (surface(catalog.replace("Read", "Other")), surface(catalog.replace("kCapRead", "kCapMove")),
                        surface(catalog.split("\n", 1)[1]), surface(catalog, "2")):
            self.assertTrue(list(api.changes(old, changed)))

    def test_included_records_enums_exports_and_pack_widget_availability(self):
        headers = "typedef struct View { int size; } View;\nenum Options { PublicFlag = 2 };\n" + SDK
        old = sample(headers + "\nHAILSTONE_API int hailstone_test(void) { return 0; }")
        for group in ("exports", "enums"):
            self.assertTrue(old[group])
            self.assertTrue(list(api.changes(old, dict(old, **{group: {}}))))
        self.assertIn("View", old["records"])
        self.assertTrue(list(api.changes(dict(old, widgets={"Draw": "shared"}), dict(old, widgets={"Draw": "pack"}))))

    def test_sdk_expression_flags_string_entries_and_macro_exports(self):
        header = SDK + r'''
#define HAILSTONE_EVENT_ANY INT64_MIN
#define HAILSTONE_UI_CONTRIBUTION_DISABLED (1u << 0)
#define HAILSTONE_UPSCALER_ENTRY "hailstone_upscaler"
#ifndef HAILSTONE_HOST
/* HAILSTONE_API void Example(void) { } */
#define HAILSTONE_PLUGIN \
    HAILSTONE_API int hailstone_plugin_abi(void) { return 4; } \
    HAILSTONE_API int example_plugin_entry(void) { return 4; }
#endif
'''
        old = sample(header)
        self.assertEqual(set(old["exports"]), {"hailstone_plugin_abi", "example_plugin_entry"})
        self.assertFalse(list(api.changes(old, sample(header.replace("1u << 0", "1u<<0")))))
        for before, after in (("INT64_MIN", "INT32_MIN"), ("1u << 0", "1u << 1"), ('"hailstone_upscaler"', '"other"'),
                              ("example_plugin_entry", "renamed_abi"), ("int example_", "float example_")):
            with self.subTest(before=before):
                self.assertTrue(list(api.changes(old, sample(header.replace(before, after)))))

    def test_loader_callback_names_and_signatures(self):
        source = """
            using Check = int (*)(std::uint32_t, std::size_t);
            auto check = symbol<Check>(p.lib, "hailstone_plugin_imgui_compatible");
            p.hooks_fn = symbol<const HailstoneHooks* (*)()>(p.lib, "hailstone_plugin_hooks");
            p.pulse = symbol<void (*)()>(p.lib, "OnPulse");
            // p.pulse = symbol<int (*)()>(p.lib, "OnPulse");
            /* symbol<void (*)()>(p.lib, "Example"); */
        """
        old = dict(sample(), loader=api.loader_contract(source))
        self.assertEqual(old["loader"], {
            "hailstone_plugin_imgui_compatible": "int(*)(std::uint32_t,std::size_t)",
            "hailstone_plugin_hooks": "const HailstoneHooks*(*)()",
            "OnPulse": "void(*)()",
        })
        for before, after in (("std::size_t", "int"), ("OnPulse", "OnFrame"), ("const ", "")):
            with self.subTest(before=before):
                changed = dict(sample(), loader=api.loader_contract(source.replace(before, after)))
                self.assertTrue(list(api.changes(old, changed)))

    def test_hailstone_lua_registrations_and_flag_mappings(self):
        module = """
            void register_hailstone(lua_State* L) {
                push_nameplate_canvas(L, std::move(canvas));
                lua_setfield(L, -2, "nameplates");
                for (auto entry : {{"spawn", l_spawn}, /* {"old", l_old} */ {"spell", l_spell}}) {}
                set_int(L, "RAID_ME", HS_BULK_RAID_ME);
                // set_int(L, "PRIVATE", 99);
            }
            void unrelated() { set_int(L, "UNRELATED", 1); }
        """
        canvas = """
            void push_nameplate_canvas(lua_State* L, Env env) {
                lua_pushinteger(L, 1);
                lua_setfield(L, -2, "version");
                static constexpr luaL_Reg functions[] = {{"Register", Register}};
            }
        """
        def snapshot(main, nested):
            return dict(sample(), hailstone=api.hailstone_contract(main, nested))

        old = snapshot(module, canvas)
        self.assertEqual(old["hailstone"], {
            "nameplates": "table", "nameplates.Register": "function", "nameplates.version": "number 1",
            "spawn": "function", "spell": "function", "RAID_ME": "number HS_BULK_RAID_ME",
        })
        for changed in (snapshot(module.replace("HS_BULK_RAID_ME", "HS_BULK_RAID_MARKER"), canvas),
                        snapshot(module.replace('"spawn"', '"other"'), canvas),
                        snapshot(module, canvas.replace("Register", "Removed")),
                        snapshot(module, canvas.replace("L, 1", "L, 2"))):
            self.assertTrue(list(api.changes(old, changed)))
        with self.assertRaises(ValueError):
            snapshot(module.replace("RAID_ME", "spell"), canvas)

    def test_additions_need_a_snapshot_and_update_cannot_accept_a_break(self):
        def run(current, *args):
            with patch.object(sys, "argv", ["check_public_api.py", *args]), patch.object(api, "BASELINE", path), \
                    patch.object(api, "contract", return_value=current), redirect_stderr(io.StringIO()):
                return api.main()

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "public_api.json"
            path.write_text(json.dumps(sample()), encoding="utf-8")
            extended = sample(SDK.replace("int first;", "int first; int second; int third;"))
            extended["ui"]["session.Addition"] = "METHOD"
            self.assertEqual(run(extended), 1)
            self.assertEqual(json.loads(path.read_text(encoding="utf-8")), sample())
            self.assertEqual(run(extended, "--update"), 0)
            self.assertEqual(run(extended), 0)
            swapped = sample(SDK.replace("int first;", "int first; int third; int second;"))
            swapped["ui"] = extended["ui"]
            self.assertEqual(run(swapped, "--update"), 1)
            self.assertEqual(run(sample(), "--update"), 1)
            self.assertEqual(json.loads(path.read_text(encoding="utf-8")), extended)

    def test_commented_widgets_and_flag_entries_are_not_public(self):
        read = Path.read_text

        def without_widgets(path, **kwargs):
            source = read(path, **kwargs)
            if path.name == "lua_imgui.cpp":
                for entry in ('{"Begin", Begin},', '{"Left", 0},'):
                    self.assertIn(entry, source)
                    source = source.replace(entry, "/*" + entry + "*/")
            return source

        with patch.object(Path, "read_text", without_widgets):
            widgets = api.widget_contract(api.ROOT)
        self.assertNotIn("Begin", widgets)
        self.assertNotIn("Mouse.Left", widgets)
        self.assertEqual(widgets["End"], "shared")
        self.assertEqual(widgets["Mouse.Right"], "1")

    def test_comments_spacing_and_appending_to_tables_are_compatible(self):
        new = sample(SDK.replace("int first;", "int first; int second;")
                     .replace("int n);", "  int   n ); /* comment */ void (*extra)(int n);"))
        new["ui"]["session.Addition"] = "METHOD"
        self.assertEqual(list(api.changes(sample(), new)), [])

    def test_binding_stack_changes_do_not_pass_silently(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "ui.cpp"
            def snapshot(check, returns, push="boolean"):
                source.write_text(f"int F(lua_State* L) {{ luaL_{check}(L, 1); lua_push{push}(L, 0); return {returns}; }}")
                shapes = api.binding_shapes({"F": {"path": source, "line": 1}})
                return dict(sample(), ui_stack=shapes)
            old = snapshot("checkinteger", 2)
            self.assertTrue(list(api.changes(old, snapshot("checkstring", 2))))
            self.assertTrue(list(api.changes(old, snapshot("checkinteger", 1))))
            self.assertTrue(list(api.changes(old, snapshot("checkinteger", 2, "integer"))))
            self.assertTrue(list(api.changes(dict(old, ui_parameters={"F": "x,y?"}),
                                              dict(old, ui_parameters={"F": "y,x?"}))))

    def test_removal_insertion_signature_packing_and_fixed_record_changes(self):
        for before, after in (("int first;", ""), ("int size;", "int new_field; int size;"),
                              ("int n", "float n"), ("void* context", "void** context"),
                              ("float y;", "float y; int z;"), ("int x; float y;", "float y; int x;"),
                              ("ABI 4", "ABI 5"), ("#pragma pack(push, 1)", "")):
            with self.subTest(before=before):
                text = SDK.replace(before, after)
                if not after and "pragma" in before:
                    text = text.replace("#pragma pack(pop)", "")
                self.assertTrue(list(api.changes(sample(), sample(text))))

    def test_a_ui_method_cannot_disappear_or_become_a_constant(self):
        for ui in ({}, {"session.InGame": "CONSTANT"}):
            self.assertTrue(list(api.changes(sample(), dict(sample(), ui=ui))))


class AddonApiTests(unittest.TestCase):
    def test_mq_and_versioned_services_are_pinned(self):
        header = '''
            const char* kMqNames[] = {"cmd", "delay", /* "retired", */ "imgui"};
            const char* kMqImguiNames[] = {"exists"};
            const char* kMqWebNames[] = {"open"};
            const char* kMqLinkNames[] = {"Item"};
        '''
        module = '''
            const luaL_Reg* find_service(lua_State* L) {
                if (lua_tointeger(L, 2) != 1) return nullptr;
                static constexpr luaL_Reg spawns[] = {
                    {"page", l_page}, // {"old", l_old},
                    {"get", l_get}, {"set", l_write<false>}, {"reset", l_write<true>}, {nullptr, nullptr}};
                if (name == HAILSTONE_SERVICE_SPAWNS) return spawns;
            }
        '''
        def surface(text, source):
            return dict(sample(), mq=api.mq_contract(text), services=api.service_contract(
                source, {"HAILSTONE_SERVICE_SPAWNS": '"spawns"'}))
        old = surface(header, module)
        self.assertEqual(set(old["mq"]), {"cmd", "delay", "imgui", "imgui.exists", "web.open", "LinkTypes.Item"})
        self.assertEqual(set(old["services"]), {"spawns.1.get", "spawns.1.page", "spawns.1.set", "spawns.1.reset"})
        with self.assertRaises(ValueError):
            surface(header, module.replace('"set"', "METHOD_NAME"))
        for new in (surface(header.replace("delay", "wait"), module),
                    surface(header, module.replace("page", "list")), surface(header, module.replace("!= 1", "!= 2"))):
            self.assertTrue(list(api.changes(old, new)))
        with self.assertRaises(ValueError):
            surface(header, module.replace('"page"', '"get"'))

    def test_find_and_check_names_across_snapshots(self):
        old = dict(sample(SDK.replace("int x; float y;", "float x,y,z;")), ui_parameters={"session.InGame": "it?"},
                   mq={"delay": "member"}, services={"spawns.1.get": "function"})
        target = dict(old, **api.sdk_contract(SDK.replace("int n", "float n")))
        with tempfile.TemporaryDirectory() as folder:
            before = Path(folder) / "before.json"
            after = Path(folder) / "after.json"
            before.write_text(json.dumps(old), encoding="utf-8")
            after.write_text(json.dumps(target), encoding="utf-8")

            def run(*args, status=0):
                text = io.StringIO()
                with redirect_stdout(text):
                    self.assertEqual(addon_api.main(["--json", "--snapshot", str(after), *args]), status)
                return json.loads(text.getvalue())

            self.assertIn("sdk.Row.y", addon_api.load(before))
            self.assertIn("float x,y,z", addon_api.load(before)["sdk.Row"])
            self.assertIn("int n", addon_api.load(before)["sdk.PluginHostApi.run"])
            self.assertEqual(run("find", "INgame")["entries"], {"hs.UI.session.InGame": "(it?) METHOD"})
            run("check", "mq.delay", "service.spawns.1.get", "--against", str(before))
            self.assertIn("mq.delay", run("check", "mq.Delay", status=1)["errors"][0])
            self.assertIn("changed", run("check", "sdk.PluginHostApi.run", "--against", str(before),
                                         status=1)["errors"][0])
            self.assertIn("missing", run("check", "sdk.Row.z", status=1)["errors"][0])
