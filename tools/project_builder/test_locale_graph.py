"""Shared Runtime2D locale metadata, Nano AOT key union and native handoff."""
from hashlib import sha256
from pathlib import Path
import tempfile
import unittest

from nova_builder.locale_graph import FIXED_LOCALES, resolve_locale_graph, validate_locale_graph
from nova_builder.native_runtime import _content
from nova_builder.pipeline import PipelineError, _frozen_locale_template_vars, _locale_csv_sizes


def edge(source, target):
    return {"from": source, "to": target}


class LocaleGraphTests(unittest.TestCase):
    def setUp(self):
        tags = ["en-US", "zh-Hans", "zh-Hant", "fr-FR", "de-DE", "ja-JP", "ko-KR"]
        self.tables = {tag: f"loc/{tag}.csv" for tag in tags}
        self.edges = [edge("zh-Hant", "zh-Hans"), edge("zh-Hans", "en-US"),
                      *(edge(tag, "en-US") for tag in tags[3:])]
        self.graph = dict(schemaVersion=1, locales=self.tables, defaultLocale="zh-Hans", fallbackEdges=self.edges)
        self.runtime = dict(localeFallbackGraphJson="loc/graph.json")

    def test_ordered_seven_locale_graph_and_starting_locale(self):
        self.runtime["initialLocale"] = "ja-JP"
        result = resolve_locale_graph(self.runtime, self.tables, self.graph)
        self.assertEqual(result, dict(initialLocale="ja-JP", localeFallbacks=self.edges))
        self.assertEqual(resolve_locale_graph({}, {}, None), dict(initialLocale="zh-Hans"))
        self.assertNotIn("localeFallbacks", resolve_locale_graph({}, self.tables, None))
        self.assertNotIn("localeFallbacks", resolve_locale_graph(self.runtime, self.tables,
                                                                 dict(self.graph, fallbackEdges=[])))
        result = resolve_locale_graph(dict(localeFallbackGraphJson="graph.json"), self.tables,
                                      dict(self.graph, defaultLocale="de-DE"))
        self.assertEqual(result["initialLocale"], "de-DE")

    def test_graph_table_identity_and_unregistered_initial(self):
        for change in (dict(schemaVersion=True), dict(defaultLocale="es"),
                       dict(locales={}), dict(locales={**self.tables, "fr-FR": "other.csv"}),
                       dict(fallbackEdges=None)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                resolve_locale_graph(self.runtime, self.tables, {**self.graph, **change})
        for tag in ("", "en-us", "ja", "x-0", None):
            with self.subTest(tag=tag), self.assertRaises(ValueError):
                validate_locale_graph(self.tables, tag, [])

    def test_edges_reject_invalid_or_ambiguous_graphs(self):
        for edges in ([edge("fr-FR", "es")], [edge("xx", "en-US")], [edge("fr-FR", "fr-FR")],
                      self.edges * 2, self.edges + [edge("en-US", "zh-Hant")],
                      [dict(source="zh-Hans", target="en-US")], [None]):
            with self.subTest(edges=edges), self.assertRaises(ValueError):
                validate_locale_graph(self.tables, "de-DE", edges)

    def test_table_and_chain_capacity_have_distinct_limits(self):
        tags = ["x" + chr(97 + i) for i in range(17)]
        validate_locale_graph(tags[:16], tags[0], [])
        with self.assertRaises(ValueError):
            validate_locale_graph(tags, tags[0], [])
        with self.assertRaises(ValueError):
            validate_locale_graph([*tags[:2], tags[0]], tags[0], [])
        chain = [edge(tags[i], tags[i + 1]) for i in range(9)]
        fan = [edge(tags[0], target) for target in tags[1:10]]
        validate_locale_graph(tags[:16], tags[0], chain[:8])
        validate_locale_graph(tags[:16], tags[0], fan[:8])
        for edges in (chain, fan, fan[:8] + [edge(tags[1], tags[9])]):
            with self.subTest(edges=edges), self.assertRaises(ValueError):
                validate_locale_graph(tags[:16], tags[0], edges)

    def test_csv_limits_also_apply_outside_nano_aot(self):
        self.assertEqual(_locale_csv_sizes(b"key,text\n", "en.csv"), {})
        self.assertEqual(_locale_csv_sizes(b'k,"a,b"\n', "en.csv"), {b"k": 3})
        for data in (b"\n", b"key,text\nbad", b"key,text\none,1\none,2", b"one,val\0",
                     b"key,text\nk," + b"x" * 1025, b"k,value,," + b"n" * 257,
                     b"".join(b"k%d,x\n" % i for i in range(4097))):
            with self.assertRaisesRegex(PipelineError, "en.csv"):
                _locale_csv_sizes(data, "en.csv")

    def test_nano_union_includes_extension_only_keys_and_longest_values(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            assets = {}

            def add(key, payload):
                path = root / str(len(assets))
                path.write_bytes(payload)
                assets[key] = dict(path=path.name, sizeBytes=len(payload), sha256=sha256(payload).hexdigest())

            keys = {tag: key for key, tag in FIXED_LOCALES.items()}
            for tag in self.tables:
                rows = "title,one\n" if tag != "ko-KR" else "title,longest value\nextra,추가\n"
                add(keys.get(tag, "locale:" + tag), ("key,text\n" + rows).encode())
            frozen = _frozen_locale_template_vars(root, assets)
            self.assertIn(r'"\x65\x78\x74\x72\x61"', frozen["FROZEN_LOCALE_KEYS_INIT"])
            self.assertEqual(int(frozen["FROZEN_LOCALE_BUFFER_BYTES"]),
                             5 + len("longest value") + 5 + len("추가".encode()) + 4)
            add("uiRml", b"<rml/>")
            add("uiRcss", b"body{}")
            meta = dict(initialLevelId=1, initialSceneName="game",
                        **resolve_locale_graph(self.runtime, self.tables, self.graph))
            result = _content(root, assets, meta, b"manifest", b"bundle")
            self.assertIn("config.localeFallbacks = {localeFallbacks, 6u}", result["PREPARE_CONTENT"])
            self.assertIn("config.initialLocaleTables = {localeTables, 4u}", result["PREPARE_CONTENT"])
            self.assertIn("const ProjectLocaleFallback localeFallbacks[]", result["STATIC_CONTENT"])
            meta.pop("localeFallbacks")
            self.assertIn("config.localeFallbacks = {};",
                          _content(root, assets, meta, b"manifest", b"bundle")["PREPARE_CONTENT"])
            add("locale:en-US", b"key,text\nextra,other\n")
            with self.assertRaisesRegex(ValueError, "duplicate"):
                _content(root, assets, meta, b"manifest", b"bundle")
            add("locale:es-ES", b"key,text\n" + b"".join(b"k%d,x\n" % i for i in range(257)))
            with self.assertRaisesRegex(PipelineError, "256 unique keys"):
                _frozen_locale_template_vars(root, assets)
