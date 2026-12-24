"""TEST-009-04 / BUD-03 single-pass draw counts and upload bytes."""

from copy import deepcopy
import unittest

from batches import analyze

MAX_INT64 = (1 << 63) - 1


class _StrSubclass(str):
    pass


class _DictSubclass(dict):
    pass


def frame(**changes):
    return dict(
        expected=12, drawn=12, steps_due=0, steps_done=0,
        draw_calls=1, breaks={}, upload_bytes=0, allocations=0,
    ) | changes


class BatchTests(unittest.TestCase):
    def test_single_draw_without_steps_or_uploads(self):
        result = analyze({"frames": [frame(expected=1, drawn=1)]})
        self.assertIs(result["passed"], True)
        self.assertEqual(result["total_draw_calls"], 1)
        self.assertEqual(result["breaks"], {})
        self.assertEqual(result["upload_bytes"], 0)
        self.assertEqual(result["allocations"], 0)

    def test_breaks_count_only_boundaries_within_each_pass(self):
        # The five-draw target applies only to a designated compatible workload.
        frames = [
            frame(draw_calls=6, breaks={"texture": 3, "blend": 2},
                  upload_bytes=576, allocations=2, steps_due=2, steps_done=2),
            frame(draw_calls=3, breaks={"texture": 1, "scissor": 1},
                  upload_bytes=80, allocations=1),
            frame(),
        ]
        result = analyze({"frames": frames})
        self.assertIs(result["passed"], True)
        self.assertEqual(result["total_draw_calls"], 10)
        self.assertEqual(result["breaks"], {"texture": 4, "blend": 2, "scissor": 1})
        self.assertEqual(result["upload_bytes"], 656)
        self.assertEqual(result["allocations"], 3)

    def test_opposite_frame_errors_do_not_cancel(self):
        for first, second in [
            (frame(drawn=11), frame(drawn=13)),
            (frame(steps_due=1), frame(steps_done=1)),
        ]:
            with self.subTest(first=first):
                result = analyze({"frames": [first, second]})
                self.assertIs(result["passed"], False)
                self.assertEqual(result["total_draw_calls"], 2)

    def test_complete_but_mismatched_work_still_reports_totals(self):
        for changes in [{"drawn": 0}, {"drawn": 13}, {"steps_due": 1}, {"steps_done": 1}]:
            with self.subTest(changes=changes):
                result = analyze({"frames": [frame(**changes), frame(upload_bytes=48)]})
                self.assertIs(result["passed"], False)
                self.assertEqual(result["upload_bytes"], 48)

    def test_break_accounting_is_validated_per_frame(self):
        with self.assertRaises(ValueError):
            analyze({"frames": [frame(draw_calls=2), frame(breaks={"blend": 1})]})

    def test_missing_and_malformed_frames(self):
        for data in [{}, {"frames": None}, {"frames": []}, {"frames": frame()},
                     {"frames": [frame(), None]}]:
            with self.subTest(data=data), self.assertRaises(ValueError):
                analyze(data)
        for field in frame():
            incomplete = frame()
            del incomplete[field]
            with self.subTest(missing=field), self.assertRaises(ValueError):
                analyze({"frames": [incomplete]})

    def test_invalid_counts_and_empty_pass(self):
        for field in frame().keys() - {"breaks"}:
            for value in [True, False, -1, 1.0, "1", None, float("nan"), float("inf")]:
                with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                    analyze({"frames": [frame(**{field: value})]})
        for changes in [{"expected": 0, "drawn": 0}, {"draw_calls": 0}]:
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                analyze({"frames": [frame(**changes)]})

    def test_break_reasons_and_positive_counts(self):
        for reasons in [None, [], "", {"": 1}, {"  ": 1}, {1: 1}, {"blend": True},
                        {"blend": 1.0}, {"a": 0, "b": 1}, {"a": -1, "b": 2}]:
            with self.subTest(reasons=reasons), self.assertRaises(ValueError):
                analyze({"frames": [frame(draw_calls=2, breaks=reasons)]})

    def test_rejects_non_dict_root_and_corrupt_truncated_inputs(self):
        for payload in (None, [], '{"frames":[', b'{"frames":', 0, True, _DictSubclass(frames=[frame()])):
            with self.subTest(payload=payload), self.assertRaises(ValueError):
                analyze(payload)
        with self.assertRaises(ValueError):
            analyze({"frames": [_DictSubclass(frame())]})
        with self.assertRaises(ValueError):
            analyze({"frames": [frame(draw_calls=2, breaks=_DictSubclass(blend=1))]})

    def test_rejects_extra_keys_and_dishonest_status_fields(self):
        for extra in (
            {"status": "blocked"},
            {"status": "untested"},
            {"blocked": True},
            {"untested": True},
            {"skipped": True},
            {"simulated": True},
            {"mock": True},
            {"extrapolated": True},
            {"truncated": True},
            {"unexpected": 1},
            {1: "bad", "extra": 2},
        ):
            with self.subTest(top=extra), self.assertRaises(ValueError):
                analyze({"frames": [frame()]} | extra)
            with self.subTest(frame=extra), self.assertRaises(ValueError):
                analyze({"frames": [frame() | extra]})

    def test_rejects_int64_overflow_in_single_and_cumulative_counts(self):
        over = MAX_INT64 + 1
        for field in frame().keys() - {"breaks"}:
            with self.subTest(field=field), self.assertRaises(ValueError):
                analyze({"frames": [frame(**{field: over})]})
        with self.subTest(breaks="single"), self.assertRaises(ValueError):
            analyze({"frames": [frame(draw_calls=over, breaks={"texture": MAX_INT64})]})
        half_plus_one = (1 << 62) + 1
        for pair in (
            [frame(upload_bytes=half_plus_one), frame(upload_bytes=half_plus_one)],
            [frame(allocations=half_plus_one), frame(allocations=half_plus_one)],
            [frame(draw_calls=half_plus_one, breaks={"texture": half_plus_one - 1}),
             frame(draw_calls=half_plus_one, breaks={"texture": half_plus_one - 1})],
            [frame(draw_calls=MAX_INT64, breaks={"blend": MAX_INT64 - 1}),
             frame(draw_calls=2, breaks={"blend": 1})],
        ):
            with self.subTest(cumulative=pair[0]["draw_calls"]), self.assertRaises(ValueError):
                analyze({"frames": pair})

    def test_rejects_whitespace_padded_and_control_char_break_reasons(self):
        for bad_reason in (" texture", "texture ", "texture\n", "texture\r", "texture\t",
                           "texture\x00", "texture\x7f", _StrSubclass("texture")):
            with self.subTest(reason=bad_reason), self.assertRaises(ValueError):
                analyze({"frames": [frame(draw_calls=2, breaks={bad_reason: 1})]})

    def test_deterministic_break_key_order_and_no_input_mutation(self):
        data = {"frames": [
            frame(draw_calls=4, breaks={"texture": 1, "scissor": 1, "blend": 1}),
            frame(draw_calls=2, breaks={"blend": 1}),
        ]}
        before = deepcopy(data)
        result = analyze(data)
        self.assertEqual(data, before)
        self.assertEqual(list(result["breaks"].keys()), ["blend", "scissor", "texture"])
        self.assertEqual(result["breaks"], {"blend": 2, "scissor": 1, "texture": 1})
