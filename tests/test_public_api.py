from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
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

    def test_sdk_expression_flags_string_entries_and_compatibility_exports(self):
        header = SDK + r'''
#define HAILSTONE_UI_CONTRIBUTION_DISABLED (1u << 0)
#define HAILSTONE_UPSCALER_ENTRY "hailstone_upscaler"
#ifndef HAILSTONE_HOST
/* HAILSTONE_API void Example(void) { } */
#define HAILSTONE_PLUGIN \
    HAILSTONE_API int hailstone_plugin_abi(void) { return 4; } \
    HAILSTONE_API int compat_plugin_abi(void) { return 4; }
#endif
'''
        old = sample(header)
        self.assertEqual(set(old["exports"]), {"hailstone_plugin_abi", "compat_plugin_abi"})
        self.assertFalse(list(api.changes(old, sample(header.replace("1u << 0", "1u<<0")))))
        for before, after in (("1u << 0", "1u << 1"), ('"hailstone_upscaler"', '"other"'),
                              ("compat_plugin_abi", "renamed_abi"), ("int compat_", "float compat_")):
            with self.subTest(before=before):
                self.assertTrue(list(api.changes(old, sample(header.replace(before, after)))))

    def test_commented_widgets_and_flag_entries_are_not_public(self):
        from unittest.mock import patch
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
        import tempfile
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
