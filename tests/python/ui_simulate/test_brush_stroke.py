# SPDX-FileCopyrightText: 2025 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""
This file does not run anything, its methods are accessed for tests by ``run_blender_setup.py``.
"""
import modules.ui_test_utils as ui
from test_sculpt import _view3d_startup_area_maximized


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


def _extract_mesh_positions(window):
    # TODO: Find/add a way to get that info when there is a multires active in Sculpt mode.
    window.view_layer.update()
    tmp_mesh = window.view_layer.objects.active.to_mesh(preserve_all_data_layers=True)
    tmp_cos = [0.0] * len(tmp_mesh.vertices) * 3
    tmp_mesh.vertices.foreach_get("co", tmp_cos)
    window.view_layer.objects.active.to_mesh_clear()
    return tmp_cos


def _position_stats(before, after):
    import math

    changed = 0
    non_finite = 0
    max_disp = 0.0
    min_coords = [math.inf, math.inf, math.inf]
    max_coords = [-math.inf, -math.inf, -math.inf]

    threshold = 1e-12

    for i in range(0, len(after), 3):
        ax, ay, az = after[i:i + 3]
        bx, by, bz = before[i:i + 3]

        if not (math.isfinite(ax) and math.isfinite(ay) and math.isfinite(az)):
            non_finite += 1
            continue

        dx = ax - bx
        dy = ay - by
        dz = az - bz
        dist_sq = dx * dx + dy * dy + dz * dz

        if dist_sq > threshold:
            changed += 1
            max_disp = max(max_disp, math.sqrt(dist_sq))
            for axis, value in enumerate((ax, ay, az)):
                min_coords[axis] = min(min_coords[axis], value)
                max_coords[axis] = max(max_coords[axis], value)

    return {
        "changed": changed,
        "total": len(after) // 3,
        "non_finite": non_finite,
        "max_disp": max_disp,
        "min": min_coords if changed else None,
        "max": max_coords if changed else None,
    }


def _mean_changed_displacement(before, after):
    import math

    dx_sum = 0.0
    dy_sum = 0.0
    dz_sum = 0.0
    changed = 0
    threshold = 1e-12

    for i in range(0, len(after), 3):
        dx = after[i] - before[i]
        dy = after[i + 1] - before[i + 1]
        dz = after[i + 2] - before[i + 2]
        if dx * dx + dy * dy + dz * dz > threshold:
            dx_sum += dx
            dy_sum += dy
            dz_sum += dz
            changed += 1

    if not changed:
        return None
    return (dx_sum / changed, dy_sum / changed, dz_sum / changed)


def _max_position_difference(before, after):
    return max(abs(a - b) for a, b in zip(before, after))


def _stroke_from_to(e, start, end, steps=10):
    e.cursor_position_set(*start, move=True)
    yield
    e.leftmouse.press()
    yield

    for i in range(1, steps + 1):
        factor = i / steps
        x = start[0] + (end[0] - start[0]) * factor
        y = start[1] + (end[1] - start[1]) * factor
        e.cursor_position_set(round(x), round(y), move=True)
        yield

    e.leftmouse.release()
    yield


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

    before = _extract_mesh_positions(window)

    e.cursor_position_set(*center, move=True)
    yield
    e.leftmouse.press()
    yield
    e.leftmouse.release()
    yield

    after_press = _extract_mesh_positions(window)
    stats = _position_stats(before, after_press)

    changed = stats["changed"]
    t.assertGreater(changed, 0)


def on_small_drag():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    # Setup a draw brush that needs movement.
    # Spacing is set to 100 to test whether spacing affects whether an early dab is put down. It should not.
    _configure_brush(tip_roundness=0.5, spacing=100)

    before = _extract_mesh_positions(window)

    yield from _stroke_from_to(e, center, (center[0] + 10, center[1]), steps=10)

    after_press = _extract_mesh_positions(window)
    stats = _position_stats(before, after_press)

    changed = stats["changed"]

    t.assertGreater(changed, 0)


def anchored():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')
    start = (center[0] + 3, center[1] + 3)

    _configure_brush(stroke_method='ANCHORED')

    before = _extract_mesh_positions(window)

    e.cursor_position_set(*start, move=True)
    yield
    e.leftmouse.press()
    yield

    press_stats = _position_stats(before, _extract_mesh_positions(window))
    # Anchored strokes use the drag distance as the brush radius, pressing alone does nothing.
    t.assertEqual(press_stats["changed"], 0)

    move_steps = 10
    pixels_per_step = 10

    for i in range(1, move_steps + 1):
        e.cursor_position_set(start[0] + i * pixels_per_step, start[1], move=True)
        yield

    drag_stats = _position_stats(before, _extract_mesh_positions(window))

    e.leftmouse.release()
    yield

    t.assertGreater(drag_stats["changed"], 0)
    t.assertIsNotNone(drag_stats["min"])
    t.assertIsNotNone(drag_stats["max"])
    # The affected region grows with the drag distance.
    t.assertGreater(drag_stats["max"][0] - drag_stats["min"][0], 0)


def dots():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    # Disable spacing so only the DOTS stroke method inserts dabs.
    _configure_brush(stroke_method='DOTS', spacing=100)

    before = _extract_mesh_positions(window)

    e.cursor_position_set(*center, move=True)
    yield
    e.leftmouse.press()
    yield

    previous_positions = _extract_mesh_positions(window)

    move_steps = 5
    pixels_per_step = 40

    for i in range(1, move_steps + 1):
        e.cursor_position_set(center[0] + i * pixels_per_step, center[1], move=True)
        yield

        positions = _extract_mesh_positions(window)
        # Every mouse movement adds another dab.
        t.assertGreater(_max_position_difference(previous_positions, positions), 0)
        previous_positions = positions

    e.leftmouse.release()
    yield


def drag_dot():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    _configure_brush(stroke_method='DRAG_DOT', size=40)

    before = _extract_mesh_positions(window)
    previous_min = None

    e.cursor_position_set(*center, move=True)
    yield
    e.leftmouse.press()
    yield

    move_steps = 3
    pixels_per_step = 60

    for i in range(1, move_steps + 1):
        e.cursor_position_set(center[0] + i * pixels_per_step, center[1], move=True)
        yield

        stats = _position_stats(before, _extract_mesh_positions(window))
        t.assertGreater(stats["changed"], 0)
        t.assertIsNotNone(stats["min"])
        if previous_min is not None:
            # The previous dab is replaced instead of leaving a strip behind.
            t.assertGreater(stats["min"][0], previous_min[0])
        previous_min = stats["min"]

    e.leftmouse.release()
    yield


def move_on_to_mesh():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')
    area = ui.get_window_area_by_type(window, 'VIEW_3D')
    outside = (area.x + int(area.width * 0.08), center[1])

    _configure_brush()

    before = _extract_mesh_positions(window)

    e.cursor_position_set(*outside, move=True)
    yield
    e.leftmouse.press()
    yield

    t.assertEqual(_position_stats(before, _extract_mesh_positions(window))["changed"], 0)

    # Moving while still outside the mesh should not start painting.
    e.cursor_position_set(outside[0] + 40, outside[1], move=True)
    yield
    t.assertEqual(_position_stats(before, _extract_mesh_positions(window))["changed"], 0)

    # Painting starts as soon as the cursor enters the mesh.
    e.cursor_position_set(*center, move=True)
    yield
    t.assertGreater(_position_stats(before, _extract_mesh_positions(window))["changed"], 0)

    e.leftmouse.release()
    yield


def test_line():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    _configure_brush(stroke_method='LINE')

    before = _extract_mesh_positions(window)

    e.cursor_position_set(*center, move=True)
    yield
    e.leftmouse.press()
    yield

    t.assertEqual(_position_stats(before, _extract_mesh_positions(window))["changed"], 0)

    move_steps = 10
    pixels_per_step = 20

    for i in range(1, move_steps + 1):
        e.cursor_position_set(center[0] + i * pixels_per_step, center[1], move=True)
        yield

    # Nothing is painted until the stroke is confirmed.
    t.assertEqual(_position_stats(before, _extract_mesh_positions(window))["changed"], 0)

    e.leftmouse.release()
    yield

    t.assertGreater(_position_stats(before, _extract_mesh_positions(window))["changed"], 0)


def grab():
    e, t, window = ui.test_window()
    yield from _setup_sculpt_plane(e, window)

    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    # Grab brush's default stroke method is dots.
    _configure_brush(brush_name='Grab', stroke_method='DOTS')

    before = _extract_mesh_positions(window)

    start = (center[0] - 60, center[1])
    end = (center[0] + 60, center[1])
    yield from _stroke_from_to(e, start, end, steps=20)

    after = _extract_mesh_positions(window)
    stats = _position_stats(before, after)

    t.assertGreater(stats["changed"], 0)

    displacement = _mean_changed_displacement(before, after)
    t.assertIsNotNone(displacement)
    # Grab moves the affected vertices in the drag direction.
    t.assertGreater(displacement[0], 0)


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

    before = _extract_mesh_positions(window)

    e.cursor_position_set(*center, move=True)
    yield
    e.leftmouse.press()
    yield

    # Short movements stay inside the smoothing radius and should not add dabs.
    for i in range(1, 6):
        e.cursor_position_set(center[0] + i * 3, center[1], move=True)
        yield

    t.assertEqual(_position_stats(before, _extract_mesh_positions(window))["changed"], 0)

    # Once the cursor leaves the smoothing radius, the stroke starts painting.
    e.cursor_position_set(center[0] + 60, center[1], move=True)
    yield
    t.assertGreater(_position_stats(before, _extract_mesh_positions(window))["changed"], 0)

    e.leftmouse.release()
    yield
