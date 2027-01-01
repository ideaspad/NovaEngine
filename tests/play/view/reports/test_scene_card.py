"""Synthetic scene-page fixtures. No window, input device or graphics backend."""

from base64 import b64decode
from html.parser import HTMLParser
import importlib.util
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest


SPEC = importlib.util.spec_from_file_location("scene_card", Path(__file__).with_name("scene_card.py"))
card = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(card)

PNG = b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk"
               "+A8AAQUBAScY42YAAAAASUVORK5CYII=")


class Links(HTMLParser):
    def __init__(self):
        super().__init__()
        self.urls = []
        self.tags = []

    def handle_starttag(self, tag, attrs):
        self.tags.append(tag)
        for name, value in attrs:
            if name in ("src", "href"):
                self.urls.append((tag, value))


def row(stage, value):
    original = stage == "original"
    layers = [
        dict(layer="default", value=15, file="catalog:" + "a"*64, path="/types/abcd/fields/1/defaultText"),
        dict(layer="field", value=40.0, file="Assets/ship.json", path="/children/0/components/0/fields/speed")
    ]
    if not original:
        layers.append(dict(layer="placement", value=value, file="Assets/hangar.json",
                           path="/children/2/overrides/0/value"))
    return dict(stage=stage, placement="16" if original else "18", field="speed", value=value,
                file=layers[-1]["file"], path=layers[-1]["path"], layers=layers,
                project="C:/private/project", token="credential-should-stay-private")


class SceneCardTests(unittest.TestCase):
    def setUp(self):
        work = TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.out = Path(work.name) / "星潮 样本"
        self.out.mkdir()
        self.rows = [row("original", 40), row("edited", 80)]
        self.result = dict(game="Starfall", mode="offline", views=self.rows)

    def add_captures(self):
        self.result.update(mode="presented", game="Starport")
        for item in self.rows:
            folder = self.out / item["stage"]
            folder.mkdir()
            (folder / "screen.png").write_bytes(PNG)
            item["presented"] = dict(frame=3, submission=19, point=[0, 0], runtime=item["value"],
                                     png="C:/private/image.png", screen="private-screen-digest")

    def render(self):
        target = card.write_card(self.out, self.result)
        self.assertEqual(target, self.out / "index.html")
        html = target.read_bytes().decode("utf-8")
        self.assertNotIn("private", html)
        links = Links()
        links.feed(html)
        self.assertFalse(set(links.tags) & {"script", "link", "iframe", "object", "base", "form"})
        self.assertNotIn("url(", html.lower())
        self.assertNotIn("://", html)
        return html, links.urls

    def test_offline_is_source_only_and_exclusive(self):
        html, urls = self.render()
        self.assertEqual(urls, [])
        self.assertNotIn("输入命中", html)
        for part in ("星潮", "仅查源", "原有放置 #16", "新增放置 #18", "默认值", "模板", "放置覆盖",
                     "speed", "<strong>40</strong>", "<strong>80</strong>", "Assets/ship.json",
                     "Assets/hangar.json", "/children/2/overrides/0/value", "/types/abcd/fields/1/defaultText"):
            self.assertIn(part, html)
        self.assertNotIn("自定义覆盖", html)
        with self.assertRaises(FileExistsError):
            card.write_card(self.out, self.result)
        self.assertEqual((self.out / "index.html").read_bytes(), html.encode())

    def test_presented_three_stages_preserve_images_and_distinguish_coverage(self):
        self.rows.append(row("custom", 120))
        self.add_captures()
        for i, covered in enumerate((True, False)):
            self.rows[i]["presented"]["pixel"] = dict(point=[.5, .5], covered=covered, rgb="#4ce4ca")
        self.rows.reverse()
        html, urls = self.render()
        expected = [(tag, f"{stage}/screen.png") for stage in ("original", "edited", "custom")
                    for tag in ("a", "img")]
        self.assertEqual(urls, expected)
        for _, url in urls:
            self.assertEqual((self.out / url).read_bytes(), PNG)
        self.assertIn("星港", html)
        self.assertIn("自定义覆盖 #18", html)
        self.assertIn("输入命中 (0, 0)", html)
        self.assertIn("像素中心 (0.5, 0.5)", html)
        self.assertIn("#4ce4ca", html)
        self.assertEqual(html.count("该对象对像素中心有贡献"), 1)
        self.assertEqual(html.count("输入命中，但像素中心没有该对象贡献，不能据此推断对象可见"), 1)
        self.assertEqual(html.count("像素中心未核对"), 1)

    def test_untrusted_strings_cannot_set_links_styles_or_absolute_paths(self):
        self.add_captures()
        self.rows[0].update(field='"><img onerror="bad"> &', file="C:/private/file", path="/home/private")
        self.rows[0]["layers"][1]["file"] = "Assets/../private.json"
        self.rows[1]["presented"]["pixel"] = dict(point=[.5, .5], covered=False, rgb="red;background:url(x)")
        html, urls = self.render()
        self.assertIn("&quot;&gt;&lt;img onerror=&quot;bad&quot;&gt; &amp;", html)
        self.assertEqual(len(urls), 4)
        self.assertEqual(html.count("<img "), 2)

    def test_stage_and_coordinate_validation_precede_publication(self):
        self.add_captures()
        for stage in ("../outside", "original"):
            self.rows[1]["stage"] = stage
            with self.assertRaises(ValueError):
                card.write_card(self.out, self.result)
        self.rows[1]["stage"] = "edited"
        self.rows[0]["presented"]["point"] = [1, 0]
        with self.assertRaises(ValueError):
            card.write_card(self.out, self.result)
        self.assertFalse((self.out / "index.html").exists())

    def test_truncated_png_header_prevents_publication(self):
        self.add_captures()
        image = self.out / "edited/screen.png"
        image.write_bytes(PNG[:20])
        with self.assertRaises(ValueError):
            card.write_card(self.out, self.result)
        self.assertFalse((self.out / "index.html").exists())
        image.write_bytes(PNG)
        html, _ = self.render()
        self.assertEqual(html.count("像素中心未核对"), 2)


if __name__ == "__main__":
    unittest.main()
