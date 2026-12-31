#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Regression cases for the two measured Windows test sets."""
import unittest

from windows_test_parts import check_cover, link_times, partition, target


class TestParts(unittest.TestCase):
    def test_cost_and_stable_order(self):
        names = ["a", "b", "c", "d", "new"]
        costs = {"a": 90, "b": 20, "c": 80, "d": 10}
        halves, totals = partition(names, costs)
        self.assertEqual(sorted(totals), [10000, 10100])
        self.assertEqual(partition(names[::-1], costs), (halves, totals))
        self.assertEqual(sorted(halves[0] + halves[1]), sorted(names))

    def test_dominant_program(self):
        costs = {"a": 90, "b": 30, "c": 30, "d": 30, "e": 1, "f": 1, "g": 1}
        halves, totals = partition(list(costs), costs)
        self.assertLessEqual(abs(totals[0] - totals[1]), 100)
        self.assertEqual(sorted(map(len, halves)), [3, 4])

    def test_link_intervals(self):
        rows = ["# ninja log v7", "0\t5\t0\ta.exe\t1", "2\t4\t0\tsub\\b.exe\t1",
                "3\t9\t0\tc.exe\t1", "5\t100\t0\ttool.exe\t1", "11\t15\t0\td.exe\t1"]
        self.assertEqual(link_times(rows, list("abcd")), (4, 17, 13))

    def test_aliases(self):
        self.assertEqual(target("adi_tests_textproj"), "adi_tests_textproj")
        self.assertEqual(target("adi_ui_document_tests_render"), "adi_ui_document_tests")
        self.assertEqual(target("adi_undo_walk_budget_tests"), "adi_undo_sequence_tests")
        self.assertEqual(target("adi_plugin_server_discovery_tests"), "adi_plugin_server_catalogue_tests")
        self.assertEqual(target("adi_undo_declared_reads_drag_loop"), "adi_undo_declared_reads_tests")
        names = ["adi_a_tests_1", "adi_a_tests_2", "adi_b_tests"]
        halves, _ = partition(names, {"adi_a_tests": 100})
        self.assertEqual(halves[0], names[:2])
        with self.assertRaises(ValueError):
            check_cover(names, [names[:1], names[1:]])

    def test_bad_schedules(self):
        for halves in ([["a"], ["a", "b"]], [["a"], ["c"]], [["a"], []],
                       [["a"], ["a"]], [["a", "b"], ["extra"]]):
            with self.subTest(halves=halves), self.assertRaises(ValueError):
                check_cover(["a", "b"], halves)
        for names in ([], ["a"], ["a", "a", "b"], ["a", "--other"]):
            with self.subTest(names=names), self.assertRaises(ValueError):
                partition(names, {})


if __name__ == "__main__":
    unittest.main()
