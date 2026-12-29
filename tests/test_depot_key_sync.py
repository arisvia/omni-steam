#!/usr/bin/env python3
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

from depot_key_sync import extract_keys_from_text, import_local_paths, merge_into
from depot_key_tool import unpack_bin_to_dict
from depot_key_sync import atomic_write_bin


class DepotKeySyncTests(unittest.TestCase):
    def test_extract_addappid_and_vdf(self):
        lua = '''
        addappid(2358720)
        addappid(2358721, 0, "78d5a284965b2206de191dc4ca99d43c9caf5b5e78b47cf0c366fbbb884190d8")
        setManifestid(2358721, "2985710911012900154")
        '''
        found, skipped = extract_keys_from_text(lua, "test")
        self.assertEqual(found.get(2358721), "78d5a284965b2206de191dc4ca99d43c9caf5b5e78b47cf0c366fbbb884190d8")
        self.assertNotIn(2358720, found)

        vdf = '"depots"\n{\n  "402"\n  {\n    "DecryptionKey" "1d9699c90f13a7549a97e5935b9eb152502aa664ce6944a56573c5f9a5c6d2f1"\n  }\n}'
        found2, _ = extract_keys_from_text(vdf, "test_vdf")
        self.assertIn(402, found2)

    def test_rejects_dummy_and_low_entropy(self):
        dummy = f'addappid(12345, 1, "{"0"*64}")\n'
        dummy2 = f'addappid(12345, 1, "{"f"*64}")\n'
        dummy3 = f'addappid(12345, 1, "{"ab"*32}")\n'  # only 2 unique chars
        f1, s1 = extract_keys_from_text(dummy + dummy2 + dummy3, "dummy")
        self.assertEqual(len(f1), 0)
        self.assertEqual(len(s1), 3)

    def test_rejects_uint32_overflow_ids(self):
        big_id = 4294967296  # 2^32
        text = f'addappid({big_id}, 1, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")\n'
        found, skipped = extract_keys_from_text(text, "overflow")
        self.assertEqual(len(found), 0)
        self.assertTrue(any(r == "depot_id_out_of_uint32" for _, _, r in skipped))

    def test_appid_not_in_setmanifestid_guard(self):
        # Topic about AppID 4115450 where someone pasted key on AppID line, no setManifestid
        text = 'addappid(4115450, 1, "78d5a284965b2206de191dc4ca99d43c9caf5b5e78b47cf0c366fbbb884190d8")'
        found, skipped = extract_keys_from_text(text, "3a", primary_app_ids={4115450})
        self.assertNotIn(4115450, found)
        self.assertTrue(any(r == "appid_not_in_setManifestid" for _, _, r in skipped))

        # But if setManifestid explicitly references 4115450 (workshop manifest), keep it
        text2 = text + '\nsetManifestid(4115450, "123456789")'
        found2, _ = extract_keys_from_text(text2, "3a", primary_app_ids={4115450})
        self.assertIn(4115450, found2)

    def test_merge_never_overwrites_by_default(self):
        base = {100: "a" * 63 + "b"}
        conflicts = []
        incoming = {
            100: "c" * 63 + "d",
            200: "e" * 63 + "f",
        }
        a, u = merge_into(base, incoming, "src", conflicts, overwrite=False)
        self.assertEqual(a, 1)
        self.assertEqual(u, 0)
        self.assertEqual(base[100], "a" * 63 + "b")
        self.assertEqual(len(conflicts), 1)
        self.assertFalse(conflicts[0]["overwritten"])

    def test_import_local_lua_and_write_bin(self):
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            lua_file = tdp / "sample.lua"
            lua_file.write_text(
                'addappid(620, 1, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")\n',
                encoding="utf-8",
            )
            base = {}
            scanned, added, updated = import_local_paths([str(tdp)], base)
            self.assertEqual(scanned, 1)
            self.assertEqual(added, 1)
            out_bin = tdp / "out" / "depotkeys.bin"
            atomic_write_bin(base, out_bin)
            loaded = unpack_bin_to_dict(str(out_bin))
            self.assertEqual(loaded.get(620), "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")


if __name__ == "__main__":
    unittest.main()
