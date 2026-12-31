"""TEST-011-03. Strict lexical input, exact paths and local source edits."""
from decimal import Decimal, InvalidOperation, localcontext
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/asset_baker"))
try:
    from nova_baker import source_json as source
finally:
    sys.path.pop(0)


class SourceTests(unittest.TestCase):
    def reject(self, raw, code="invalid_json"):
        with self.assertRaises(source.SourceError) as error:
            source.parse(raw)
        self.assertEqual(error.exception.code, code)
        self.assertIsInstance(error.exception.path, tuple)
        self.assertGreaterEqual(error.exception.offset, 0)
        if isinstance(raw, bytes):
            self.assertLessEqual(error.exception.offset, len(raw))
        return error.exception

    def test_utf8_only(self):
        for raw in (b'\xef\xbb\xbf{}', '{}'.encode("utf-16"), '{}'.encode("utf-32"),
                    b'{"\x80":2}', b'{"v":"\xed\xa0\x80"}', b'{"v":"\xf4\x90\x80\x80"}',
                    b'{"v":"\xf0\x9f"}', b'{"v":"\xc0\x80"}', b'{"v":1}\xff', "{}", None):
            with self.subTest(raw=raw):
                self.reject(raw)
        prefix = '{"名":["😀","正'.encode()
        error = self.reject(prefix + b'\xff"]}')
        self.assertEqual((error.path, error.offset), (("名", 1), len(prefix)))
        literal = '{"名":"\ufeff字"}'.encode()
        self.assertEqual(source.parse(literal).value, {"名": "\ufeff字"})

    def test_unicode_and_escapes(self):
        raw = br'{"\u540d":"\ud83d\ude00\n\\\/\b\t\r\f\"\u0000","a\\":"end\\"}'
        self.assertEqual(source.parse(raw).value, {"名": '😀\n\\/\b\t\r\f"\0', "a\\": "end\\"})
        for bad in (br'"\uD800"', br'"\uDC00"', br'"\uD800\u0041"', br'"\uZZ00"',
                    br'"\x00"', br'"\q"', br'"\u123"', b'"\0"', b'"\t"', b'"\r\n"'):
            with self.subTest(bad=bad):
                self.reject(b'{"v":' + bad + b'}')
                self.reject(b'{' + bad + b':0}')

    def test_duplicate_keys_point_to_second_spelling(self):
        for key, second in (("a", b'"a"'), ("a", br'"\u0061"'), ("字", br'"\u5b57"'),
                            ("😀", br'"\ud83d\ude00"'), ("", b'""')):
            with self.subTest(key=key, second=second):
                prefix = ('{"名":[{"' + key + '":0,\r\n  ').encode()
                error = self.reject(prefix + second + b':1}]}', "duplicate_key")
                self.assertEqual((error.path, error.offset), (("名", 0, key), len(prefix)))
        self.assertEqual(source.parse(b'{"a":1,"A":2,"b":{"a":3}}').value["b"]["a"], 3)

    def test_object_root_and_grammar(self):
        for raw in (b' [] ', b'false', b'123', b'null', b'"{}"'):
            self.reject(raw, "expected_object")
        for raw in (b'', b' ', b'{a:1}', b"{'a':2}", b'{"x" 2}', b'{"x":}',
                    b'{"x":1,}', b'{"x":[0,]}', b'{"x":[0 2]}', b'{"x":[,]}',
                    b'{"x":2 "y":4}', b'{}{}', b'{} // comment', b'/* no */{}',
                    b'{"x":\x0b1}', b'{"x":\x0c1}', b'{}\0', b'{"a":TRUE}'):
            with self.subTest(raw=raw):
                self.reject(raw)
        valid = br'{"a":[null,false,true,1e-2,{"b":"x\"y\u0022"}]}'
        for length in range(len(valid)):
            with self.subTest(length=length):
                self.reject(valid[:length])
        self.assertEqual(source.parse(valid).value["a"][-1], {"b": 'x"y"'})

    def test_exact_numbers_before_declared_precision(self):
        raw = (b'{"n":[0.1,0.10000000149011612,-0.00e+02,1e999,1E-999,-0,'
               b'9007199254740992,9007199254740993,18446744073709551615]}')
        with localcontext() as ctx:
            ctx.prec = 2
            doc = source.parse(raw)
        values = doc.value["n"]
        self.assertTrue(all(type(v) is Decimal for v in values[:5]))
        self.assertTrue(all(type(v) is int for v in values[5:]))
        self.assertEqual(values, json.loads(raw, parse_float=Decimal)["n"])
        self.assertNotEqual(values[0], values[1])
        self.assertNotEqual(values[6], values[7])
        self.assertTrue(values[2].is_signed())
        self.assertEqual(raw[slice(*doc.spans["n", 5])], b"-0")

    def test_bad_numbers_are_not_prefixes(self):
        for value in (b'NaN', b'Infinity', b'-Infinity', b'nan', b'01', b'-01', b'1.',
                      b'.5', b'1..0', b'+1', b'-', b'1e', b'-.5', b'1E+', b'0x1', b'1_2',
                      b'1e9999999999999999999999999', '１'.encode()):
            with self.subTest(value=value):
                error = self.reject(b'{"n":[1,' + value + b']}')
                self.assertEqual((error.path, error.offset), (("n", 1), 8))
        with localcontext() as ctx:
            ctx.traps[InvalidOperation] = False
            self.reject(b'{"n":1e9999999999999999999999999}')

    def test_half_open_key_and_value_spans_in_bytes(self):
        raw = (' \r\n{"名":[{},[],{"\\u5b57":"😀", "a.b":[false,true,null], "0":""}]}\t').encode()
        doc = source.parse(raw)
        self.assertEqual(raw[slice(*doc.spans[()])], raw.strip())
        self.assertEqual(raw[slice(*doc.key_spans["名",])], '"名"'.encode())
        self.assertEqual(raw[slice(*doc.key_spans["名", 2, "字"])], br'"\u5b57"')
        self.assertEqual(raw[slice(*doc.spans["名", 2, "字"])], '"😀"'.encode())
        self.assertEqual(set(doc.key_spans), {("名",), ("名", 2, "字"), ("名", 2, "a.b"), ("名", 2, "0")})
        for path, span in doc.spans.items():
            current = doc.value
            for part in path:
                current = current[part]
            fragment = raw[slice(*span)]
            self.assertEqual(fragment, fragment.strip())
            self.assertEqual(json.loads(fragment), current)
        self.assertEqual(len(doc.spans), 11)

    def test_only_target_bytes_change_and_indexes_refresh(self):
        before = (' \r\n{\r\n  "名": "剑😀", "children": [\r\n'
                  '    {"localId":"9007199254740992", "opacity": 1.00e+0},\r\n'
                  '    {"localId":"9007199254740993", "\\u006fpacity" :\t').encode()
        after = b'  , "other": -0.00E+08}\r\n  ]\r\n}\r\n'
        raw = before + b'1.00e+0' + after
        doc = source.parse(raw)
        path = ("children", 1, "opacity")
        changed = doc.replace(path, b'0.5')
        self.assertEqual(changed.raw, before + b'0.5' + after)
        self.assertEqual(changed.spans[path], (len(before), len(before) + 3))
        self.assertEqual(changed.value["children"][1]["opacity"], Decimal("0.5"))
        other = ("children", 1, "other")
        self.assertEqual(changed.spans[other][0], changed.raw.index(b'-0.00E+08'))
        self.assertEqual(changed.replace(other, b'null').raw, changed.raw.replace(b'-0.00E+08', b'null'))
        self.assertEqual(changed.replace(path, b'1.00e+0').raw, raw)
        self.assertEqual(doc.raw, raw)

    def test_replacement_must_span_exactly_one_value(self):
        raw = b' \n{"items":[0,1],"z":2}\r\n'
        doc = source.parse(raw)
        for path, value in ((("items", 0), b'0,42'), (("z",), b'2,"extra":1'),
                            (("z",), b' 1'), (("z",), b'1 '), (("z",), b'{"a":1,"a":2}'),
                            (("z",), b'NaN'), (("z",), b'"\xff"'), (("z",), b''),
                            (("z",), "2"), ((), b'[]')):
            with self.subTest(path=path, value=value):
                with self.assertRaisesRegex(source.SourceError, "invalid_replacement"):
                    doc.replace(path, value)
                self.assertEqual(doc.raw, raw)
        for invalid in (("items", 1.0), ("items", True), ("items", -1), ("items", 2),
                        ("items", "0"), ("missing",), ["z"], ([],), None):
            with self.assertRaisesRegex(source.SourceError, "invalid_path"):
                doc.replace(invalid, b'0')
        changed = doc.replace(("items", 0), '{"新":[2,3]}'.encode())
        self.assertIn(("items", 0, "新", 1), changed.spans)
        self.assertEqual(doc.replace((), b'{}').raw, b' \n{}\r\n')

    def test_depth_limit_and_recovery(self):
        for depth in (source.MAX_DEPTH, source.MAX_DEPTH + 1, 4096):
            raw = b'{"a":' + b'[' * (depth - 1) + b'0' + b']' * (depth - 1) + b'}'
            if depth > source.MAX_DEPTH:
                error = self.reject(raw, "depth_limit")
                self.assertEqual(len(error.path), source.MAX_DEPTH)
            else:
                self.assertEqual(len(source.parse(raw).spans), depth + 1)
        self.assertEqual(source.parse(b'{"a":[]}').value, {"a": []})

    def test_byte_and_index_limits_at_boundary(self):
        raw = b'{"a":[1,2]}'
        with patch.object(source, "MAX_FILE_BYTES", len(raw)):
            doc = source.parse(raw)
            self.reject(raw + b' ', "source_too_large")
            with self.assertRaisesRegex(source.SourceError, "source_too_large"):
                doc.replace(("a", 0), b'12')
        for limit, count in (("MAX_VALUES", 4), ("MAX_PATH_ELEMENTS", 5)):
            with patch.object(source, limit, count):
                self.assertEqual(source.parse(raw).value, {"a": [1, 2]})
                error = self.reject(b'{"a":[1,2,3]}', "index_limit")
                self.assertEqual(error.path, ("a", 2))


if __name__ == "__main__":
    unittest.main()
