# SPDX-FileCopyrightText: 2025 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""
This file does not run anything, its methods are accessed for tests by ``run_blender_setup.py``.
"""
from typing import Any, NamedTuple

import modules.ui_test_utils as ui
from test_sculpt import _view3d_startup_area_maximized

POSITION_EPSILON = 1e-12


class StrokeStats(NamedTuple):
    changed: int
    total: int
    non_finite: int
    changed_indices: Any
    bounds_min: Any
    bounds_max: Any
    max_displacement: float
    mean_displacement: Any
    max_difference: float


def _create_test_plane(e, window):
    """
    Flat 32x32 quad grid (33x33 verts) at the origin, viewed from above.
    """
    import bpy

    area = ui.get_window_area_by_type(window, 'VIEW_3D')
    region = next(r for r in area.regions if r.type == 'WINDOW')

    with bpy.context.temp_override(window=window, area=area, region=region):
        bpy.ops.mesh.primitive_grid_add(
            x_subdivisions=32,
            y_subdivisions=32,
            size=2.0,
            location=(0.0, 0.0, 0.0),
        )

    # Top view, frame the grid
    yield e.numpad_7().numpad_period()


def _activate_brush(brush_name):
    import bpy

    sculpt = bpy.context.tool_settings.sculpt
    if sculpt.brush.name != brush_name:
        bpy.ops.brush.asset_activate(
            asset_library_type='ESSENTIALS',
            relative_asset_identifier=(
                'brushes/essentials_brushes-mesh_sculpt.blend/Brush/{}'.format(brush_name)
            ),
        )
        if sculpt.brush.name != brush_name:
            raise RuntimeError("Failed to activate brush {!r}".format(brush_name))
    return sculpt.brush


def _configure_brush(
        brush_name="Draw",
        *,
        stroke_method="SPACE",
        tip_roundness=1.0,
        spacing=10,
        size=60,
        strength=1.0,
        use_smooth_stroke=False,
        smooth_stroke_radius=10,
        smooth_stroke_factor=0.5):
    import bpy

    sculpt = bpy.context.tool_settings.sculpt
    brush = _activate_brush(brush_name)

    brush.tip_roundness = tip_roundness
    brush.spacing = spacing

    brush.use_unified_size = False
    brush.size = size
    brush.use_locked_size = 'VIEW'
    brush.use_scene_spacing = 'VIEW'

    brush.strength = strength
    brush.use_unified_strength = False

    brush.stroke_method = stroke_method

    brush.input_samples = 1
    brush.use_unified_input_samples = False
    brush.use_smooth_stroke = use_smooth_stroke
    brush.smooth_stroke_radius = smooth_stroke_radius
    brush.smooth_stroke_factor = smooth_stroke_factor

    brush.use_pressure_size = False
    brush.use_pressure_strength = False

    brush.jitter = 0.0
    brush.jitter_absolute = 0
    brush.use_accumulate = False

    sculpt.use_symmetry_x = False
    sculpt.use_symmetry_y = False
    sculpt.use_symmetry_z = False


def _snapshot_positions(window):
    # TODO: Find/add a way to get that info when there is a multires active in Sculpt mode.
    import numpy as np

    window.view_layer.update()
    obj = window.view_layer.objects.active
    tmp_mesh = obj.to_mesh(preserve_all_data_layers=True)
    positions = np.empty(len(tmp_mesh.vertices) * 3, dtype=np.float32)
    tmp_mesh.vertices.foreach_get("co", positions)
    obj.to_mesh_clear()
    return positions.reshape(-1, 3)


def _position_stats(before, after, threshold=POSITION_EPSILON):
    import numpy as np

    before = np.asarray(before, dtype=np.float64)
    after = np.asarray(after, dtype=np.float64)

    delta = after - before
    finite = np.isfinite(after).all(axis=1)
    distances = np.linalg.norm(delta, axis=1)
    changed_mask = finite & (distances > threshold)
    changed_indices = np.nonzero(changed_mask)[0]
    changed = int(changed_indices.size)

    if changed:
        changed_positions = after[changed_mask]
        bounds_min = changed_positions.min(axis=0)
        bounds_max = changed_positions.max(axis=0)
        mean_displacement = delta[changed_mask].mean(axis=0)
        max_displacement = float(distances[changed_mask].max())
    else:
        bounds_min = None
        bounds_max = None
        mean_displacement = None
        max_displacement = 0.0

    finite_delta = np.isfinite(delta).all(axis=1)
    max_difference = float(np.abs(delta[finite_delta]).max()) if np.any(finite_delta) else 0.0

    return StrokeStats(
        changed=changed,
        total=int(after.shape[0]),
        non_finite=int((~finite).sum()),
        changed_indices=changed_indices,
        bounds_min=bounds_min,
        bounds_max=bounds_max,
        max_displacement=max_displacement,
        mean_displacement=mean_displacement,
        max_difference=max_difference,
    )


def _assert_changed(t, before, after):
    stats = _position_stats(before, after)
    t.assertEqual(stats.non_finite, 0)
    t.assertGreater(stats.changed, 0)
    return stats


def _assert_unchanged(t, before, after):
    stats = _position_stats(before, after)
    t.assertEqual(stats.non_finite, 0)
    t.assertEqual(stats.changed, 0)
    return stats


def _assert_positions_differ(t, before, after):
    stats = _position_stats(before, after)
    t.assertEqual(stats.non_finite, 0)
    t.assertGreater(stats.max_difference, 0)
    return stats


def _move_to(e, position):
    e.cursor_position_set(round(position[0]), round(position[1]), move=True)
    yield


def _press(e, position):
    yield from _move_to(e, position)
    e.leftmouse.press()
    yield


def _release(e):
    e.leftmouse.release()
    yield


def _stroke_from_to(e, start, end, steps=10):
    yield from _press(e, start)

    for i in range(1, steps + 1):
        factor = i / steps
        x = start[0] + (end[0] - start[0]) * factor
        y = start[1] + (end[1] - start[1]) * factor
        yield from _move_to(e, (x, y))

    yield from _release(e)


def _setup_sculpt_plane(e, window):
    yield from _view3d_startup_area_maximized(e)
    yield from _create_test_plane(e, window)
    yield e.ctrl.tab().s()
    yield


def on_press():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    # Setup draw brush.
    _configure_brush()

    before = _snapshot_positions(window)

    yield from _press(e, center)
    yield from _release(e)

    _assert_changed(t, before, _snapshot_positions(window))


def on_small_drag():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    # Setup a draw brush that needs movement.
    # Spacing is set to 100 to test whether spacing affects whether an early dab is put down. It should not.
    _configure_brush(tip_roundness=0.5, spacing=100)

    before = _snapshot_positions(window)

    yield from _stroke_from_to(e, center, (center[0] + 10, center[1]), steps=10)

    _assert_changed(t, before, _snapshot_positions(window))


def anchored():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')
    start = (center[0] + 3, center[1] + 3)

    _configure_brush(stroke_method='ANCHORED')

    before = _snapshot_positions(window)

    yield from _press(e, start)
    # Anchored strokes use the drag distance as the brush radius, pressing alone does nothing.
    _assert_unchanged(t, before, _snapshot_positions(window))

    move_steps = 10
    pixels_per_step = 10

    for i in range(1, move_steps + 1):
        yield from _move_to(e, (start[0] + i * pixels_per_step, start[1]))

    drag_stats = _assert_changed(t, before, _snapshot_positions(window))

    yield from _release(e)

    t.assertIsNotNone(drag_stats.bounds_min)
    t.assertIsNotNone(drag_stats.bounds_max)
    # The affected region grows with the drag distance.
    t.assertGreater(drag_stats.bounds_max[0] - drag_stats.bounds_min[0], 0)


def dots():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    # Disable spacing so only the DOTS stroke method inserts dabs.
    _configure_brush(stroke_method='DOTS', spacing=100)

    before = _snapshot_positions(window)

    yield from _press(e, center)

    previous_positions = _snapshot_positions(window)

    move_steps = 5
    pixels_per_step = 40

    for i in range(1, move_steps + 1):
        yield from _move_to(e, (center[0] + i * pixels_per_step, center[1]))

        positions = _snapshot_positions(window)
        # Every mouse movement adds another dab.
        _assert_positions_differ(t, previous_positions, positions)
        previous_positions = positions

    yield from _release(e)


def drag_dot():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    _configure_brush(stroke_method='DRAG_DOT', size=40)

    before = _snapshot_positions(window)
    previous_min = None

    yield from _press(e, center)

    move_steps = 3
    pixels_per_step = 60

    for i in range(1, move_steps + 1):
        yield from _move_to(e, (center[0] + i * pixels_per_step, center[1]))

        stats = _assert_changed(t, before, _snapshot_positions(window))
        t.assertIsNotNone(stats.bounds_min)
        if previous_min is not None:
            # The previous dab is replaced instead of leaving a strip behind.
            t.assertGreater(stats.bounds_min[0], previous_min[0])
        previous_min = stats.bounds_min

    yield from _release(e)


def move_on_to_mesh():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')
    area = ui.get_window_area_by_type(window, 'VIEW_3D')
    outside = (area.x + int(area.width * 0.08), center[1])

    _configure_brush()

    before = _snapshot_positions(window)

    yield from _press(e, outside)
    _assert_unchanged(t, before, _snapshot_positions(window))

    # Moving while still outside the mesh should not start painting.
    yield from _move_to(e, (outside[0] + 40, outside[1]))
    _assert_unchanged(t, before, _snapshot_positions(window))

    # Painting starts as soon as the cursor enters the mesh.
    yield from _move_to(e, center)
    _assert_changed(t, before, _snapshot_positions(window))

    yield from _release(e)


def test_line():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    _configure_brush(stroke_method='LINE')

    before = _snapshot_positions(window)

    yield from _press(e, center)
    _assert_unchanged(t, before, _snapshot_positions(window))

    move_steps = 10
    pixels_per_step = 20

    for i in range(1, move_steps + 1):
        yield from _move_to(e, (center[0] + i * pixels_per_step, center[1]))

    # Nothing is painted until the stroke is confirmed.
    _assert_unchanged(t, before, _snapshot_positions(window))

    yield from _release(e)

    _assert_changed(t, before, _snapshot_positions(window))


def grab():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    # Grab brush's default stroke method is dots.
    _configure_brush(brush_name='Grab', stroke_method='DOTS')

    before = _snapshot_positions(window)

    start = (center[0] - 60, center[1])
    end = (center[0] + 60, center[1])
    yield from _stroke_from_to(e, start, end, steps=20)

    stats = _assert_changed(t, before, _snapshot_positions(window))

    t.assertIsNotNone(stats.mean_displacement)
    # Grab moves the affected vertices in the drag direction.
    t.assertGreater(stats.mean_displacement[0], 0)


def smooth():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    _configure_brush(
        stroke_method='SPACE',
        spacing=10,
        use_smooth_stroke=True,
        smooth_stroke_radius=20,
        smooth_stroke_factor=0.5,
    )

    before = _snapshot_positions(window)

    yield from _press(e, center)

    # Short movements stay inside the smoothing radius and should not add dabs.
    for i in range(1, 6):
        yield from _move_to(e, (center[0] + i * 3, center[1]))

    _assert_unchanged(t, before, _snapshot_positions(window))

    # Once the cursor leaves the smoothing radius, the stroke starts painting.
    yield from _move_to(e, (center[0] + 60, center[1]))
    _assert_changed(t, before, _snapshot_positions(window))

    yield from _release(e)
