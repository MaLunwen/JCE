"""Check actual scene setter wiring, including the split mesh owner."""
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location(
    "cull_consumers", Path(__file__).resolve().parents[1] / "lint/check_cull_gen_consumers.py")
gate = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gate)


class ConsumerCheck(unittest.TestCase):
    def test_production_setters_are_seen(self):
        required = gate.components_read_by_cull() - gate.COVERED_ELSEWHERE.keys()
        self.assertTrue({"point_light", "spot_light", "mesh_renderer"} <= required)
        self.assertFalse(required - gate.components_that_bump())

    def test_missing_writes_do_not_count(self):
        main = gate.SCENE_SOURCE
        mesh = main.with_name("jce_scene_mesh_access.inc.h")
        for file, token, missing in (
            (main, "++(s)->cull_data_gen;", {"point_light", "spot_light"}),
            (main, "if (_point_light_cull_changed) JCE_COMP_CULL_BUMP(s);", {"point_light"}),
            (main, "JCE_COMP_CULL_APPLY(s);", {"point_light", "spot_light", "layer_component"}),
            (mesh, "++s->cull_data_gen;", {"mesh_renderer"}),
            (mesh, "jce_scene_internal_store_mesh(s, e, value, false);", {"mesh_renderer"}),
        ):
            with self.subTest(token=token), tempfile.TemporaryDirectory() as tmp:
                for source in (main, mesh):
                    text = source.read_text(encoding="utf-8")
                    if source == file:
                        self.assertEqual(text.count(token), 1)
                        text = text.replace(token, "/* " + token + " */")
                    (Path(tmp) / source.name).write_text(text, encoding="utf-8")
                with patch.object(gate, "SCENE_SOURCE", Path(tmp) / main.name):
                    self.assertFalse(missing & gate.components_that_bump())

    def test_grid_consumer_is_checked(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "jce_sr_cull.c"
            path.write_text('#include "jce_sr_cull_grid.inc.h"\n', encoding="utf-8")
            path.with_name("jce_sr_cull_grid.inc.h").write_text(
                "jce_scene_get_future_component(s, e); // jce_scene_get_ignored()\n", encoding="utf-8")
            with patch.object(gate, "CULL_SOURCE", path):
                self.assertEqual(gate.components_read_by_cull(), {"future_component"})


if __name__ == "__main__":
    unittest.main()
