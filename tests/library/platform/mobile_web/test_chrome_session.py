"""Offline contracts for the physical Chrome runner. No browser or ADB access."""
from contextlib import contextmanager
from hashlib import sha256
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run_chrome_session as app


class Settings:
    def __init__(self, original=("1", "3")):
        self.state = original
        self.writes = []

    def __call__(self, mode, *args):
        assert mode == "shell"
        if args[0].startswith("settings get"):
            return "\r\n".join(self.state)
        assert args[:2] == ("wm", "user-rotation")
        self.writes.append(args[2:])
        if args[2] == "lock":
            self.state = ("0", args[3])
        else:
            assert args[2:] == ("free",)
            self.state = ("1", self.state[1])
        return ""


class SessionTest(unittest.TestCase):
    def test_device_http_echo_and_order_are_part_of_the_record(self):
        state = dict(launch="cdp", server=36001, deviceHttpPin="7" * 64, adbPort=5049)
        files = {"index.html": "1" * 64, "app.js": "2" * 64}
        entries = [dict(path=name, bytes=5, sha256=files[name]) for name in sorted(files)]
        order = [1, 0, 0]
        phone = dict(schema="nova.platform.mobile_web.device_http.v1", deviceId="test", protocol="NOVAHTTP2",
                     binaryPin=state["deviceHttpPin"], appCount=2, port=36001, adbPort=5049,
                     done=3, sent=order, echo=entries, serverClosed=True, cleaned=True, exitCode=0)
        http = dict(device=dict(deviceId="test"),
                    httpResponses=[dict(entries[i], status=200) for i in order])
        app.validate_phone(state, phone, http, files)
        for change in (dict(sent=[True, 0, 0]), dict(sent=[-1, 0, 0]), dict(sent=[1, 0, 2]),
                       dict(sent=[0, 0, 1]), dict(serverClosed=1), dict(cleaned=1), dict(exitCode=False),
                       dict(done=2), dict(appCount=3), dict(throw=True, failure="failed"),
                       dict(port=36000), dict(adbPort=5037), dict(deviceId="other"), dict(protocol="NOVAHTTP1"),
                       dict(binaryPin="0" * 64), dict(echo=entries[::-1]),
                       dict(echo=[dict(entries[0], sha256="0" * 64), entries[1]])):
            with self.subTest(change=change), self.assertRaises(app.vm.MobileWebError):
                app.validate_phone(state, {**phone, **change}, http, files)
        with self.assertRaises(app.vm.MobileWebError):
            app.validate_phone(state, phone, dict(http, httpResponses=http["httpResponses"][:-1]), files)
        landing = dict(path="nova-landing-" + "b" * 32 + ".html", bytes=54,
                       sha256="0e729144d0aa1b1436f196e5ef7671d8e8233bf05c50445f653e7722d82faef6")
        other = dict(phone, sent=[2, *order], done=4, echo=[*entries, landing])
        url = "http://127.0.0.1:36001/" + landing["path"]
        intent = dict(state, launch="intent", landingSha256=sha256(url.encode()).hexdigest())
        app.validate_phone(intent, other, http, files)
        for bad in (dict(bytes=53), dict(sha256="7" * 64), dict(path=landing["path"].replace("b", "c"))):
            with self.subTest(bad=bad), self.assertRaises(app.vm.MobileWebError):
                app.validate_phone(intent, dict(other, echo=[*entries, {**landing, **bad}]), http, files)
        with self.assertRaises(app.vm.MobileWebError):
            app.validate_phone(intent, dict(other, sent=[*order, 2]), http, files)
        with self.assertRaises(app.vm.MobileWebError):
            app.validate_phone(state, other, http, files)

    def test_game_landing_and_navigation_share_one_launch(self):
        base = "http://127.0.0.1:36001"
        marker = "a" * 32
        url = f"{base}/index.html#{marker}"
        landing = f"{base}/nova-landing-{marker}.html"
        state = dict(server=36001, launch="intent", transport="device", urlSha256=sha256(url.encode()).hexdigest(),
                     landingSha256=sha256(landing.encode()).hexdigest())
        command = dict(method="Page.navigate", params=dict(url=url))
        app.validate_navigation(state, [command])
        app.validate_navigation(dict(state, transport="reverse", server=40101, reverse=36001), [command])
        for change in (dict(server=36000), dict(server=True), dict(urlSha256="0" * 64),
                       dict(landingSha256="f" * 64)):
            with self.subTest(change=change), self.assertRaises(app.vm.MobileWebError):
                app.validate_navigation({**state, **change}, [command])
        for wrong in ([], [command, command], [dict(command, params={"url": url, "frameId": "7"})]):
            with self.assertRaises(app.vm.MobileWebError):
                app.validate_navigation(state, wrong)
        for wrong in (url.replace(marker, "3" * 32), url.replace("127.0.0.1", "localhost"), url + "?extra"):
            with self.assertRaises(app.vm.MobileWebError):
                app.validate_navigation(dict(state, urlSha256=sha256(wrong.encode()).hexdigest()),
                                        [dict(command, params={"url": wrong})])

    def test_all_seven_stage_files_are_bound_to_the_capture(self):
        stages = ["first", "touch", "cancel", "rotated", "resumed", "restored", "recoveredTouch"]
        images = [dict(name=s, file=s + ".png", sha256=str(i) * 64) for i, s in enumerate(stages)]
        files = {"drive/" + s["file"]: s["sha256"] for s in images}
        app.validate_images(dict(shots=images), files)
        for broken in (images[:-1], images[::-1], [dict(images[0], file="touch.png"), *images[1:]],
                       [dict(images[0], sha256="8" * 64), *images[1:]]):
            with self.assertRaises(app.vm.MobileWebError):
                app.validate_images(dict(shots=broken), files)
        del files["drive/cancel.png"]
        with self.assertRaises(app.vm.MobileWebError):
            app.validate_images(dict(shots=images), files)

    def test_device_http_cleanup_separate_from_reverse(self):
        state = dict(completed=True, manual=False, transport="device", deviceHttpPin="3" * 64,
                     target="game", backgrounds=[dict(target="bg", closed=True, restored=True)],
                     cleanup=dict(server="ok", forward="ok", tab="ok"))
        app.validate_cleanup(state)
        for change in (dict(transport="other"), dict(transport="reverse"), dict(reverse=1234),
                       dict(reverseRequested=0), dict(deviceHttpPin=3), dict(deviceHttpPin="f" * 63),
                       dict(cleanup=None), dict(backgrounds=[1]),
                       dict(cleanup={**state["cleanup"], "reverse": "ok"}),
                       dict(cleanup={**state["cleanup"], "server": "failed"})):
            with self.subTest(change=change), self.assertRaises(app.vm.MobileWebError):
                app.validate_cleanup({**state, **change})

    def test_replay_requires_physical_turn_and_original_settings(self):
        for angle in (0, 90, 180, 270):
            expected = "1" if angle in (0, 180) else "0"
            state = dict(original=["1", "3"], angle=angle, requested=expected, final=["1", "3"])
            app.validate_rotation(state)
            for change in (dict(angle=False), dict(angle=360), dict(original=["0", "3"]),
                           dict(requested=str(1-int(expected))), dict(final=None),
                           dict(original=["0", "4"], final=["0", "4"])):
                with self.subTest(change=change), self.assertRaises(app.vm.MobileWebError):
                    app.validate_rotation({**state, **change})

    def test_restore_after_failure_with_auto_rotate(self):
        settings = Settings()
        log = {}
        with self.assertRaisesRegex(RuntimeError, "capture failure"):
            with app.system_rotation(settings, log) as rotate:
                rotate(180)
                self.assertEqual(settings.state, ("0", "1"))
                raise RuntimeError("capture failure")
        self.assertEqual(settings.writes, [("lock", "1"), ("lock", "3"), ("free",)])
        self.assertEqual(log["original"], log["final"])

    def test_locked_landscape_and_invalid_angles(self):
        for angle in (90, 270):
            settings = Settings(("0", "1"))
            with app.system_rotation(settings, {}) as rotate:
                rotate(angle)
                self.assertEqual(settings.state, ("0", "0"))
            self.assertEqual(settings.state, ("0", "1"))
            self.assertNotIn(("free",), settings.writes)
        for bad in (True, "90", 1, None, 360):
            settings = Settings()
            with self.assertRaises(app.vm.MobileWebError):
                with app.system_rotation(settings, {}) as rotate:
                    rotate(bad)
            self.assertEqual(settings.writes, [])

    def test_preserve_external_change(self):
        settings = Settings()
        with self.assertRaisesRegex(app.vm.MobileWebError, "another actor"):
            with app.system_rotation(settings, {}) as rotate:
                rotate(0)
                settings.state = ("0", "2")
        self.assertEqual(settings.state, ("0", "2"))
        self.assertEqual(settings.writes, [("lock", "1")])

    def test_unknown_rotation_and_device_failure(self):
        with self.assertRaises(app.vm.MobileWebError):
            with app.system_rotation(Settings(("null", "0")), {}):
                self.fail()
        settings = Settings()

        def lost_ack(*args):
            result = settings(*args)
            if args[-2:] == ("lock", "1"):
                raise TimeoutError
            return result

        with self.assertRaises(TimeoutError):
            with app.system_rotation(lost_ack, {}) as rotate:
                rotate(0)
        self.assertEqual(settings.state, ("1", "3"))

    def test_fresh_navigation_only(self):
        client = Mock()
        site = Mock(landing_url="landing", url="game")
        site.check_target.side_effect = ["landing", "another"]
        with self.assertRaises(app.vm.MobileWebError):
            app.navigate(site, client)
        client.send_command.assert_not_called()
        site.check_target.side_effect = ["landing", "landing", "game"]
        client.send_command.return_value = {"frameId": "id"}
        app.navigate(site, client)
        client.send_command.assert_called_once_with("Page.navigate", {"url": "game"}, timeout=30)

    def test_game_failure_during_background_closes_extra_tab(self):
        actions = []

        @contextmanager
        def other_page():
            actions.append("entered")
            try:
                yield object()
            finally:
                actions.append("restored")

        def interrupted(*args, **kwargs):
            kwargs["background"]()
            raise TimeoutError

        site = Mock(url="game", background_page=other_page)
        with patch.object(app.drive_chrome, "drive", side_effect=interrupted):
            with self.assertRaises(TimeoutError):
                app.interact(site, Mock(), Path("."), {}, Mock(), 12)
        self.assertEqual(actions, ["entered", "restored"])

    def test_cleanup_requires_full_identity_and_mapping_return(self):
        state = {
            "completed": True, "manual": False, "target": "game",
            "backgrounds": [{"target": "blank", "closed": True, "restored": True}],
            "cleanup": {k: "ok" for k in ("server", "reverse", "forward", "tab")},
        }
        app.validate_cleanup(state)
        for key in state["cleanup"]:
            with self.assertRaises(app.vm.MobileWebError):
                app.validate_cleanup(dict(state, cleanup={**state["cleanup"], key: "failed"}))
        for change in (dict(completed=1), dict(manual=True), dict(target="blank"), dict(backgrounds=[])):
            with self.assertRaises(app.vm.MobileWebError):
                app.validate_cleanup({**state, **change})


if __name__ == "__main__":
    unittest.main()
