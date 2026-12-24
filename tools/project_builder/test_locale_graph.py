"""Shared Runtime2D locale metadata, Nano AOT key union, authoring audit, pseudo-locale, and translator packs."""
from hashlib import sha256
import json
from pathlib import Path
import tempfile
import unittest

from nova_builder.locale_graph import (
    FIXED_LOCALES,
    TRANSLATOR_PACK_FORMAT,
    TRANSLATOR_PACK_SCHEMA_VERSION,
    audit_locale_tables,
    export_translator_pack_json,
    extract_placeholders,
    generate_pseudo_locale_csv,
    generate_pseudo_locale_text,
    import_translator_pack_json,
    parse_locale_csv,
    parse_message_placeholders,
    resolve_locale_graph,
    scan_locale_references,
    scan_project_locale_references,
    validate_locale_graph,
)
from nova_builder.native_runtime import _content
from nova_builder.pipeline import PipelineError, _frozen_locale_template_vars, _locale_csv_sizes, run_project_check
from nova_builder.scaffold import scaffold_project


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


class LocalizationAuditAndToolsTests(unittest.TestCase):
    def test_coverage_and_untranslated_stats(self):
        en_csv = (
            "key,text,args,note\n"
            "hud.title,StarHopper,,Game title\n"
            'hud.score,"Score: {score}",score:number,Current score\n'
            "hud.ready,READY,,Ready banner\n"
            "hud.pause,Paused,,Pause label\n"
        )
        zh_csv = (
            "key,text,args,note\n"
            "hud.title,StarHopper,,游戏标题\n"
            'hud.score,"得分: {score}",score:number,当前分数\n'
            "hud.ready,,,\n"
            "hud.extra_only,仅中文,,Extra key\n"
        )
        report = audit_locale_tables({"en": en_csv, "zh-CN": zh_csv}, base_locale="en")
        self.assertTrue(report["ok"])
        self.assertEqual(report["baseLocale"], "en")
        self.assertEqual(report["baseKeyCount"], 4)

        en_stats = report["locales"]["en"]
        self.assertEqual(en_stats["coverageRate"], 1.0)
        self.assertEqual(en_stats["untranslatedRate"], 0.0)
        self.assertEqual(en_stats["missingKeys"], [])

        zh_stats = report["locales"]["zh-CN"]
        self.assertEqual(zh_stats["totalKeys"], 4)
        self.assertEqual(zh_stats["presentKeys"], 2)
        self.assertEqual(zh_stats["missingKeys"], ["hud.pause"])
        self.assertEqual(zh_stats["emptyKeys"], ["hud.ready"])
        self.assertEqual(zh_stats["untranslatedKeys"], ["hud.pause", "hud.ready"])
        self.assertEqual(zh_stats["sameAsBaseKeys"], ["hud.title"])
        self.assertEqual(zh_stats["extraKeys"], ["hud.extra_only"])
        self.assertEqual(zh_stats["coverageRate"], 0.5)
        self.assertEqual(zh_stats["untranslatedRate"], 0.5)
        self.assertEqual(zh_stats["sameAsBaseRate"], 0.25)

    def test_placeholder_extraction_and_parity_audit(self):
        # ICU plural, nested placeholders, and apostrophe contractions.
        self.assertEqual(
            extract_placeholders("Don't lose {player}'s '{literal}' {count, number}"),
            {"player": None, "count": "number"},
        )
        nested = extract_placeholders("{count, plural, one {{user} has # coin} other {{user} has # coins}}")
        self.assertEqual(nested, {"count": "plural", "user": None})

        # Plural in en vs number in zh-Hans is valid per docs/localization.md §3.2.
        valid_report = audit_locale_tables(
            {
                "en": {
                    "inv.coins": "{count, plural, one {# coin} other {# coins}}",
                    "hud.score": "Score: {score}",
                },
                "zh-Hans": {
                    "inv.coins": "{count, number} 枚金币",
                    "hud.score": "得分: {score}",
                },
            },
            base_locale="en",
        )
        self.assertTrue(valid_report["ok"])
        self.assertEqual(valid_report["placeholderIssues"], [])

        # Missing, extra, type-mismatched, and malformed placeholders are all caught.
        bad_report = audit_locale_tables(
            {
                "en": {
                    "k.missing": "Hello {name}, score {score}",
                    "k.extra": "Wave {wave}",
                    "k.type": "Price: {amount, number}",
                    "k.broken": "Value: {val}",
                    "k.no_other": "{n, plural, one {# item}}",
                },
                "fr-FR": {
                    "k.missing": "Bonjour {name}",
                    "k.extra": "Vague {wave} ({bonus})",
                    "k.type": "Prix: {amount, date}",
                    "k.broken": "Valeur: {val",
                    "k.no_other": "{n, plural, one {# objet} other {# objets}}",
                },
            },
            base_locale="en",
        )
        self.assertFalse(bad_report["ok"])
        by_key = {(i["locale"], i["key"]): i for i in bad_report["placeholderIssues"]}
        self.assertEqual(by_key[("fr-FR", "k.missing")]["kind"], "missing_placeholder")
        self.assertEqual(by_key[("fr-FR", "k.missing")]["missing"], ["score"])
        self.assertEqual(by_key[("fr-FR", "k.extra")]["kind"], "extra_placeholder")
        self.assertEqual(by_key[("fr-FR", "k.extra")]["extra"], ["bonus"])
        self.assertEqual(by_key[("fr-FR", "k.type")]["kind"], "type_mismatch")
        self.assertIn("amount", by_key[("fr-FR", "k.type")]["typeMismatches"])
        self.assertEqual(by_key[("fr-FR", "k.broken")]["kind"], "malformed_placeholder")
        self.assertEqual(by_key[("en", "k.no_other")]["kind"], "malformed_placeholder")

        # Stray closing brace detection.
        stray = parse_message_placeholders("Oops } here")
        self.assertTrue(stray["errors"])

    def test_rml_and_das_reference_scanning_and_missing_key_detection(self):
        rml_src = (
            "<rml>\n"
            "<!-- <div data-loc=\"hud.commented_out\">ignored</div> -->\n"
            '<body>\n'
            '  <div data-loc="hud.title"></div>\n'
            "  <span data-loc='hud.missing_rml'></span>\n"
            '  <button>{{ tr("hud.btn.play") }}</button>\n'
            "</body>\n"
            "</rml>\n"
        )
        das_src = (
            "options gen2\n"
            '// tr("hud.commented_line")\n'
            '/* tr("hud.commented_block") */\n'
            "def show() {\n"
            '    let a = tr("hud.score")\n'
            '    let b = tr("hud.missing_das", score)\n'
            '    let c = str("not.a.loc.key")\n'
            "}\n"
        )
        rml_refs = scan_locale_references(rml_src, "ui/hud.rml")
        self.assertEqual(
            [(r["key"], r["line"], r["kind"]) for r in rml_refs],
            [
                ("hud.title", 4, "data-loc"),
                ("hud.missing_rml", 5, "data-loc"),
                ("hud.btn.play", 6, "tr"),
            ],
        )
        das_refs = scan_locale_references(das_src, "scripts/main.das")
        self.assertEqual(
            [(r["key"], r["line"], r["kind"]) for r in das_refs],
            [
                ("hud.score", 5, "tr"),
                ("hud.missing_das", 6, "tr"),
            ],
        )

        # Also verify directory walk via project_root.
        with tempfile.TemporaryDirectory(prefix="nova-loc-scan-") as tmp:
            root = Path(tmp)
            (root / "ui").mkdir()
            (root / "scripts").mkdir()
            (root / "ui/hud.rml").write_text(rml_src, encoding="utf-8")
            (root / "scripts/main.das").write_text(das_src, encoding="utf-8")

            walked = scan_project_locale_references(root)
            self.assertEqual(len(walked), 5)

            audit = audit_locale_tables(
                {
                    "en": {
                        "hud.title": "Game",
                        "hud.btn.play": "Play",
                        "hud.score": "Score: {score}",
                    }
                },
                project_root=root,
            )
            self.assertFalse(audit["ok"])
            self.assertEqual(
                [(r["key"], r["file"], r["line"]) for r in audit["missingReferencedKeys"]],
                [
                    ("hud.missing_das", "scripts/main.das", 6),
                    ("hud.missing_rml", "ui/hud.rml", 5),
                ],
            )

    def test_pseudo_locale_generator_determinism_expansion_placeholders_and_rtl(self):
        src = "Score: {score} for {player_name}"
        pseudo_a = generate_pseudo_locale_text(src)
        pseudo_b = generate_pseudo_locale_text(src)
        self.assertEqual(pseudo_a, pseudo_b)
        self.assertTrue(pseudo_a.startswith("[") and pseudo_a.endswith("]"))
        # Placeholders preserved intact without mangling.
        self.assertIn("{score}", pseudo_a)
        self.assertIn("{player_name}", pseudo_a)
        self.assertEqual(extract_placeholders(pseudo_a), {"score": None, "player_name": None})
        # Accented Latin glyphs present and string expanded by at least +35%.
        self.assertNotEqual(pseudo_a, f"[{src}]")
        self.assertGreaterEqual(len(pseudo_a) - 2, int(len(src) * 1.35))
        self.assertIn("~", pseudo_a)

        # Custom expansion percentages (0% vs 50%).
        no_exp = generate_pseudo_locale_text("Hello {user}", expansion_percent=0)
        hi_exp = generate_pseudo_locale_text("Hello {user}", expansion_percent=50)
        self.assertNotIn("~", no_exp)
        self.assertIn("{user}", no_exp)
        self.assertGreater(len(hi_exp), len(no_exp))

        # Pseudo-RTL adds Unicode BiDi markers without reversing placeholder names.
        rtl = generate_pseudo_locale_text("Play {mode}", pseudo_rtl=True)
        self.assertTrue(rtl.startswith("\u2067\u200f["))
        self.assertTrue(rtl.endswith("]\u2069"))
        self.assertIn("\u2066{mode}\u2069", rtl)
        self.assertEqual(extract_placeholders(rtl), {"mode": None})

        # Empty string stays empty; invalid expansion_percent rejected.
        self.assertEqual(generate_pseudo_locale_text(""), "")
        with self.assertRaises(ValueError):
            generate_pseudo_locale_text("Hello", expansion_percent=-5)
        with self.assertRaises(ValueError):
            generate_pseudo_locale_text("Hello", expansion_percent=float("nan"))

        # CSV round-trip preserves keys, metadata, and passes placeholder parity audit!
        src_csv = (
            "key,text,args,note\n"
            'hud.score,"Score: {score}",score:number,HUD score\n'
            'inv.coins,"{count, plural, one {# coin} other {# coins}}",count:number,Coin count\n'
        )
        pseudo_csv = generate_pseudo_locale_csv(src_csv, expansion_percent=40)
        parsed_pseudo = parse_locale_csv(pseudo_csv)
        self.assertEqual(set(parsed_pseudo), {"hud.score", "inv.coins"})
        self.assertEqual(parsed_pseudo["hud.score"]["args"], "score:number")
        self.assertEqual(parsed_pseudo["hud.score"]["note"], "HUD score")
        self.assertIn("{score}", parsed_pseudo["hud.score"]["text"])
        self.assertIn("{count, plural, one {# coin} other {# coins}}", parsed_pseudo["inv.coins"]["text"])

        audit = audit_locale_tables({"en": src_csv, "pseudo": pseudo_csv}, base_locale="en")
        self.assertTrue(audit["ok"], audit["placeholderIssues"])
        self.assertEqual(audit["locales"]["pseudo"]["coverageRate"], 1.0)

    def test_translator_pack_export_import_and_conflict_detection(self):
        en_csv = (
            "key,text,args,note\n"
            "hud.title,StarHopper,,Title\n"
            'hud.score,"Score: {score}",score:number,Score banner\n'
            "hud.start,Start Game,,Start button\n"
        )
        zh_csv = (
            "key,text,args,note\n"
            "hud.title,星跃,,标题\n"
            'hud.score,"得分: {score}",score:number,分数\n'
            "hud.keep_me,保留键,,Local-only entry\n"
        )

        # Deterministic full export & only_untranslated filter.
        pack_str_a = export_translator_pack_json(en_csv, zh_csv, base_locale="en", target_locale="zh-CN")
        pack_str_b = export_translator_pack_json(en_csv, zh_csv, base_locale="en", target_locale="zh-CN")
        self.assertEqual(pack_str_a, pack_str_b)
        pack = json.loads(pack_str_a)
        self.assertEqual(pack["schemaVersion"], TRANSLATOR_PACK_SCHEMA_VERSION)
        self.assertEqual(pack["format"], TRANSLATOR_PACK_FORMAT)
        self.assertEqual(pack["baseLocale"], "en")
        self.assertEqual(pack["targetLocale"], "zh-CN")
        by_key = {e["key"]: e for e in pack["entries"]}
        self.assertEqual(by_key["hud.score"]["placeholders"], ["score"])
        self.assertEqual(by_key["hud.score"]["status"], "translated")
        self.assertEqual(by_key["hud.start"]["status"], "untranslated")
        self.assertIsNone(by_key["hud.start"]["baseTranslationSha256"])

        untranslated_pack = json.loads(
            export_translator_pack_json(en_csv, zh_csv, only_untranslated=True)
        )
        self.assertEqual([e["key"] for e in untranslated_pack["entries"]], ["hud.start"])

        # Clean import: translator fills hud.start and refines hud.score.
        edited = json.loads(pack_str_a)
        for entry in edited["entries"]:
            if entry["key"] == "hud.start":
                entry["translation"] = "开始游戏"
            elif entry["key"] == "hud.score":
                entry["translation"] = "分数: {score}"
        clean_res = import_translator_pack_json(edited, zh_csv, current_base_table=en_csv)
        self.assertTrue(clean_res["ok"])
        self.assertEqual(clean_res["conflicts"], [])
        self.assertEqual(clean_res["addedKeys"], ["hud.start"])
        self.assertEqual(clean_res["updatedKeys"], ["hud.score"])
        self.assertEqual(clean_res["unchangedKeys"], ["hud.title"])
        merged = parse_locale_csv(clean_res["mergedCsv"])
        self.assertEqual(merged["hud.start"]["text"], "开始游戏")
        self.assertEqual(merged["hud.score"]["text"], "分数: {score}")
        self.assertEqual(merged["hud.keep_me"]["text"], "保留键")

        # Conflict 1: target modified since export -> MUST NOT silently clobber!
        zh_modified_csv = zh_csv.replace("得分: {score}", "当前得分: {score}")
        conflict_res = import_translator_pack_json(edited, zh_modified_csv, current_base_table=en_csv)
        self.assertFalse(conflict_res["ok"])
        self.assertEqual(len(conflict_res["conflicts"]), 1)
        c0 = conflict_res["conflicts"][0]
        self.assertEqual(c0["key"], "hud.score")
        self.assertEqual(c0["reason"], "target_modified_since_export")
        self.assertFalse(c0["applied"])
        self.assertEqual(c0["currentText"], "当前得分: {score}")
        self.assertEqual(c0["incomingText"], "分数: {score}")
        # Non-conflicting key hud.start still applied, conflicting hud.score preserved!
        merged_safe = parse_locale_csv(conflict_res["mergedCsv"])
        self.assertEqual(merged_safe["hud.start"]["text"], "开始游戏")
        self.assertEqual(merged_safe["hud.score"]["text"], "当前得分: {score}")

        # Explicit overwrite_conflicts=True applies conflicting key while still reporting conflict.
        forced_res = import_translator_pack_json(
            edited, zh_modified_csv, current_base_table=en_csv, overwrite_conflicts=True
        )
        self.assertFalse(forced_res["ok"])
        self.assertTrue(forced_res["conflicts"][0]["applied"])
        self.assertEqual(parse_locale_csv(forced_res["mergedCsv"])["hud.score"]["text"], "分数: {score}")

        # Conflict 2: source modified since export -> reported without clobbering.
        en_modified_csv = en_csv.replace("Start Game", "Begin Adventure")
        src_conflict = import_translator_pack_json(edited, zh_csv, current_base_table=en_modified_csv)
        self.assertFalse(src_conflict["ok"])
        self.assertTrue(
            any(
                c["key"] == "hud.start" and c["reason"] == "source_modified_since_export"
                for c in src_conflict["conflicts"]
            )
        )
        self.assertNotIn("hud.start", parse_locale_csv(src_conflict["mergedCsv"]))

        # Placeholder mismatch on incoming translation is flagged in placeholderIssues.
        bad_ph_pack = json.loads(pack_str_a)
        for entry in bad_ph_pack["entries"]:
            if entry["key"] == "hud.score":
                entry["translation"] = "分数: {points}"
        ph_res = import_translator_pack_json(bad_ph_pack, zh_csv, current_base_table=en_csv)
        self.assertEqual(len(ph_res["placeholderIssues"]), 1)
        self.assertEqual(ph_res["placeholderIssues"][0]["key"], "hud.score")
        self.assertEqual(ph_res["placeholderIssues"][0]["missing"], ["score"])
        self.assertEqual(ph_res["placeholderIssues"][0]["extra"], ["points"])

    def test_pipeline_check_reports_placeholder_mismatch_and_missing_references(self):
        with tempfile.TemporaryDirectory(prefix="nova-loc-check-") as tmp:
            proj = Path(tmp) / "loc_game"
            scaffold_project(proj, game_id="loc_game", template="minimal")

            # Baseline scaffold passes with 0 errors and 0 warnings.
            ok_res = run_project_check(proj)
            self.assertTrue(ok_res["ok"], ok_res["diagnostics"])
            self.assertEqual(ok_res["errorCount"], 0)
            self.assertEqual(ok_res["warningCount"], 0)

            # Inject placeholder mismatch, malformed placeholder, empty translation, and missing .rml/.das key refs.
            zh_path = proj / "locales/zh-CN.csv"
            zh_text = zh_path.read_text(encoding="utf-8")
            zh_text = zh_text.replace('hud.score,"得分: {score}"', 'hud.score,"得分: {points}"')
            zh_text = zh_text.replace('hud.wave,"波次 {wave}"', 'hud.wave,"波次 {wave"')
            zh_text = zh_text.replace("hud.status.ready,就绪,,就绪状态", "hud.status.ready,,,就绪状态")
            zh_path.write_text(zh_text, encoding="utf-8")

            rml_path = proj / "ui/hud.rml"
            rml_text = rml_path.read_text(encoding="utf-8")
            rml_path.write_text(
                rml_text.replace(
                    '<div id="hud_title">{{ title_text }}</div>',
                    '<div id="hud_title" data-loc="hud.missing_rml_key">{{ title_text }}</div>',
                ),
                encoding="utf-8",
            )

            das_path = proj / "scripts/main.das"
            das_text = das_path.read_text(encoding="utf-8")
            das_path.write_text(
                das_text + '\ndef helper() : string {\n    return tr("hud.missing_das_key")\n}\n',
                encoding="utf-8",
            )

            chk = run_project_check(proj)
            self.assertFalse(chk["ok"])
            self.assertFalse(chk["checks"]["locales"]["ok"])
            loc_diags = [d for d in chk["diagnostics"] if d["category"] == "locales"]
            by_code: dict[str, list[dict]] = {}
            for d in loc_diags:
                by_code.setdefault(d["code"], []).append(d)

            self.assertIn("locale_placeholder_mismatch", by_code)
            ph_diag = by_code["locale_placeholder_mismatch"][0]
            self.assertEqual(ph_diag["severity"], "error")
            self.assertEqual(ph_diag["file"], "locales/zh-CN.csv")
            self.assertGreater(ph_diag["line"], 1)

            self.assertIn("locale_malformed_placeholder", by_code)
            self.assertEqual(by_code["locale_malformed_placeholder"][0]["severity"], "error")

            self.assertIn("locale_empty_translation", by_code)
            self.assertEqual(by_code["locale_empty_translation"][0]["severity"], "warning")

            self.assertIn("locale_missing_referenced_key", by_code)
            ref_files = {d["file"] for d in by_code["locale_missing_referenced_key"]}
            self.assertEqual(ref_files, {"ui/hud.rml", "scripts/main.das"})
            for d in by_code["locale_missing_referenced_key"]:
                self.assertEqual(d["severity"], "warning")
