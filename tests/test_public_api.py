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
    def test_comments_spacing_and_appending_to_tables_are_compatible(self):
        new = sample(SDK.replace("int first;", "int first; int second;")
                     .replace("int n);", "  int   n ); /* comment */ void (*extra)(int n);"))
        new["ui"]["session.Addition"] = "METHOD"
        self.assertEqual(list(api.changes(sample(), new)), [])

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
