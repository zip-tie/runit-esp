"""The checks of the simulated devices' descriptors (tools/descriptors/crosscheck.py `simulation_check`)."""
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "descriptors"))

import _common  # noqa: E402
import crosscheck  # noqa: E402


class SimulationCheck(unittest.TestCase):
    def problems(self, *groups, name="sim_bulb.json", **more):
        """What the check says of one descriptor of the device type 'bulb'."""
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            (root / name).write_text(json.dumps({"id": "bulb", "groups": list(groups), **more}), encoding="utf-8")
            checker = crosscheck.Checker.__new__(crosscheck.Checker)
            checker.problems, checker.devices = [], {"bulb": None}
            with mock.patch.object(_common, "ROOT", root), mock.patch.object(_common, "SIM_DIR", root), \
                    mock.patch.object(_common, "PACKAGES_DIR", root / "packages"):
                checker.simulation_check()
            return checker.problems

    def test_a_level_on_each_side_has_no_problem(self):
        self.assertEqual([], self.problems(
            {"title": "Inputs", "controls": [{"key": "level_{n}", "side": "set"}]},
            {"title": "Outputs", "controls": [{"key": "level_{n}", "side": "output"}]}, summary=["level_{n}"]))

    def test_a_control_in_two_groups_is_told(self):
        self.assertEqual(["sim_bulb.json: groups/1: 'level_{n}' is in the groups twice"], self.problems(
            {"title": "Inputs", "controls": [{"key": "level_{n}", "side": "set"}]},
            {"title": "All", "controls": [{"key": "level_{n}"}]}))

    def test_a_device_type_that_is_none_is_told(self):
        self.assertEqual(["sim_lamp.json: id: 'lamp' is no device type"], self.problems(
            {"title": "All", "controls": [{"key": "fault"}]}, name="sim_lamp.json", id="lamp"))

    def test_a_file_under_another_name_is_told(self):
        self.assertEqual(["sim_x.json: id: the file of 'bulb' is sim_bulb.json"], self.problems(
            {"title": "All", "controls": [{"key": "fault"}]}, name="sim_x.json"))

    def test_a_control_of_no_number_in_a_group_for_each_number_is_told(self):
        self.assertEqual(["sim_bulb.json: groups/0: a group for each number has 'fault', which has no number"], self.problems(
            {"title": "Channel {n}", "controls": [{"key": "fault"}]}))

    def test_a_summary_of_no_control_is_told(self):
        self.assertEqual(["sim_bulb.json: summary: 'voltage' is in no group"], self.problems(
            {"title": "All", "controls": [{"key": "fault"}]}, summary=["voltage"]))


if __name__ == "__main__":
    unittest.main()
