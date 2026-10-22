# SPDX-FileCopyrightText: 2025 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""
This file does not run anything, its methods are accessed for tests by ``run_blender_setup.py``.
"""
import modules.ui_test_utils as ui


def asset_shelf_brush_selection():
    e, t, window = ui.test_window()

    yield e.shift.f5()                              # 3D Viewport.
    yield e.ctrl.alt.space()                        # Full-screen.
    yield e.ctrl.tab().s()                          # Sculpt via pie menu.

    area = ui.get_window_area_by_type(window, 'VIEW_3D')
    # We use this hardcoded area percent position because the asset shelf is very large, this centers the cursor
    # in the correct position.
    position = (area.x + int(area.width * 0.30), area.y + area.height // 2)
    e.cursor_position_set(*position, move=True)     # Move mouse
    yield

    yield e.shift.space()                           # Asset Shelf
    yield e.text("Blob")                            # Search for "Blob"
    yield e.esc()

    # We repeat this again because the asset shelf is too large to fit on the screen the first time...
    yield e.shift.space()                           # Asset Shelf

    e.leftmouse.tap()
    yield

    import bpy
    current_brush = bpy.context.tool_settings.sculpt.brush
    t.assertEqual(current_brush.name, "Blob")


def _view3d_startup_area_maximized(e):
    """
    Set the 3D viewport and set the area full-screen so no other regions.
    """
    yield e.shift.f5()                  # 3D Viewport.
    yield e.ctrl.alt.space()            # Full-screen.
    yield e.a()                         # Select all.
    yield e.delete().ret()              # Delete all.


def _reset_objects(e):
    yield e.ctrl.tab().o()              # Object Mode
    yield e.a()                         # Select all.
    yield e.delete().ret()              # Delete all.


def _subdivide_mesh(e, times):
    yield e.tab()                       # Enter Edit mode.
    for i in range(times):
        yield e.ctrl.e().d()            # Subdivide.
    yield e.tab()                       # Leave Edit mode.


def _create_test_monkey(e):
    yield from ui.call_menu(e, "Add -> Mesh -> Monkey")
    yield e.numpad_period()                                     # View monkey

    yield from _subdivide_mesh(e, 3)

    yield e.ctrl.tab().s()                                      # Sculpt via pie menu.


def _num_matching_face_set(face_set_id):
    import bpy
    import numpy as np

    mesh = bpy.context.object.data

    if not mesh.attributes.get('.sculpt_face_set'):
        return 0

    face_set_attr = mesh.attributes['.sculpt_face_set']

    num_faces = mesh.attributes.domain_size('FACE')

    face_set_data = np.zeros(num_faces, dtype=np.int32)
    face_set_attr.data.foreach_get('value', face_set_data)

    return np.count_nonzero(face_set_data == face_set_id)


def _assertBetween(t, value, low, high):
    t.assertGreaterEqual(value, low)
    t.assertLessEqual(value, high)


def face_set_expand():
    import bpy
    e, t, window = ui.test_window()
    yield from _view3d_startup_area_maximized(e)

    yield from _create_test_monkey(e)

    area = ui.get_window_area_by_type(window, 'VIEW_3D')
    position = (area.x + area.width // 2, area.y + area.height // 2)
    yield e.cursor_position_set(*position, move=True)           # Move mouse to center

    yield e.shift.w()                                           # Expand operator

    yield from _move_horizontal(e, position, 200)
    e.leftmouse.tap()
    yield

    non_default_faces = _num_matching_face_set(2)
    _assertBetween(t, non_default_faces, 8000, 9000)

    default_faces = _num_matching_face_set(1)
    mesh = bpy.context.object.data
    num_faces = mesh.attributes.domain_size('FACE')
    t.assertEqual(default_faces + non_default_faces, num_faces)


def face_set_gestures():
    e, t, window = ui.test_window()
    yield from _view3d_startup_area_maximized(e)

    # Box Face Set
    yield from _create_test_monkey(e)
    yield from ui.call_operator(e, "Box Face Set")
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_xy(window))
    _assertBetween(t, _num_matching_face_set(2), 29500, 30500)
    yield from _reset_objects(e)

    # Lasso Face Set
    yield from _create_test_monkey(e)
    yield from ui.call_operator(e, "Lasso Face Set")
    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_circle(center, 100))
    _assertBetween(t, _num_matching_face_set(2), 8000, 9000)
    yield from _reset_objects(e)

    # Line Face Set
    yield from _create_test_monkey(e)
    yield from ui.call_operator(e, "Line Face Set")
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_y(window))
    _assertBetween(t, _num_matching_face_set(2), 6000, 7000)


def _num_hidden_vertices():
    import bpy
    import numpy as np

    mesh = bpy.context.object.data

    if not mesh.attributes.get('.hide_vert'):
        return 0

    hide_attr = mesh.attributes['.hide_vert']

    num_vertices = mesh.attributes.domain_size('POINT')

    hide_data = np.zeros(num_vertices, dtype=np.bool)
    hide_attr.data.foreach_get('value', hide_data)

    return np.count_nonzero(hide_data)


def hide_gestures():
    e, t, window = ui.test_window()
    yield from _view3d_startup_area_maximized(e)

    # Box Hide
    yield from _create_test_monkey(e)
    t.assertEqual(_num_hidden_vertices(), 0)
    yield from ui.call_operator(e, "Box Hide")
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_xy(window))
    _assertBetween(t, _num_hidden_vertices(), 28500, 29500)
    yield from _reset_objects(e)

    # Lasso Hide
    yield from _create_test_monkey(e)
    t.assertEqual(_num_hidden_vertices(), 0)
    yield from ui.call_operator(e, "Lasso Hide")
    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_circle(center, 100))
    _assertBetween(t, _num_hidden_vertices(), 8000, 9000)
    yield from _reset_objects(e)

    # Line Hide
    yield from _create_test_monkey(e)
    t.assertEqual(_num_hidden_vertices(), 0)
    yield from ui.call_operator(e, "Line Hide")
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_y(window))
    _assertBetween(t, _num_hidden_vertices(), 6000, 7000)


def _move_horizontal(e, start_position, pixels):
    for x in range(pixels // 10):
        position = (start_position[0] + x * 10, start_position[1])
        yield e.cursor_position_set(*position, move=True)


def _num_fully_masked_vertices():
    import bpy
    import numpy as np

    mesh = bpy.context.object.data

    if not mesh.attributes.get('.sculpt_mask'):
        return 0

    mask_attr = mesh.attributes['.sculpt_mask']

    num_vertices = mesh.attributes.domain_size('POINT')

    mask_data = np.zeros(num_vertices, dtype=np.float32)
    mask_attr.data.foreach_get('value', mask_data)

    return np.count_nonzero(mask_data == 1.0)


def mask_expand_and_invert():
    e, t, window = ui.test_window()
    yield from _view3d_startup_area_maximized(e)

    yield from _create_test_monkey(e)

    area = ui.get_window_area_by_type(window, 'VIEW_3D')
    position = (area.x + area.width // 2, area.y + area.height // 2)
    yield e.cursor_position_set(*position, move=True)           # Move mouse to center

    yield e.shift.a()                                           # Expand operator

    yield from _move_horizontal(e, position, 200)
    e.leftmouse.tap()
    yield

    initial_masked_verts = _num_fully_masked_vertices()
    _assertBetween(t, initial_masked_verts, 8000, 9000)

    yield e.a()                                                 # Mask pie menu
    yield e.i()                                                 # Invert

    inverted_masked_verts = _num_fully_masked_vertices()

    import bpy
    mesh = bpy.context.object.data
    total_verts = mesh.attributes.domain_size('POINT')
    t.assertEqual(initial_masked_verts + inverted_masked_verts, total_verts)


def mask_gestures():
    e, t, window = ui.test_window()
    yield from _view3d_startup_area_maximized(e)

    # Box Mask
    yield from _create_test_monkey(e)
    t.assertEqual(_num_fully_masked_vertices(), 0)
    yield from ui.call_operator(e, "Box Mask")
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_xy(window))
    _assertBetween(t, _num_fully_masked_vertices(), 28500, 29500)
    yield from _reset_objects(e)

    # Lasso Mask
    yield from _create_test_monkey(e)
    t.assertEqual(_num_fully_masked_vertices(), 0)
    yield from ui.call_operator(e, "Lasso Mask")
    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_circle(center, 100))
    _assertBetween(t, _num_fully_masked_vertices(), 8000, 9000)
    yield from _reset_objects(e)

    # Line Mask
    yield from _create_test_monkey(e)
    t.assertEqual(_num_fully_masked_vertices(), 0)
    yield from ui.call_operator(e, "Line Mask")
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_y(window))
    _assertBetween(t, _num_fully_masked_vertices(), 6000, 7000)


def _create_test_cube(e):
    yield from ui.call_menu(e, "Add -> Mesh -> Cube")
    yield e.numpad_period()                                     # View Cube

    yield e.ctrl.tab().s()                                      # Sculpt via pie menu.


def trim_gestures():
    import bpy
    e, t, window = ui.test_window()
    yield from _view3d_startup_area_maximized(e)

    # Box Trim
    yield from _create_test_cube(e)
    mesh = bpy.context.object.data
    t.assertEqual(mesh.attributes.domain_size('POINT'), 8)
    yield from ui.call_operator(e, "Box Trim")
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_xy(window))
    t.assertEqual(mesh.attributes.domain_size('POINT'), 28)
    yield from _reset_objects(e)

    # Lasso Trim
    yield from _create_test_cube(e)
    mesh = bpy.context.object.data
    t.assertEqual(mesh.attributes.domain_size('POINT'), 8)
    yield from ui.call_operator(e, "Lasso Trim")
    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_circle(center, 100))
    _assertBetween(t, mesh.attributes.domain_size('POINT'), 85, 95)
    yield from _reset_objects(e)

    # Line Trim
    yield from _create_test_cube(e)
    mesh = bpy.context.object.data
    t.assertEqual(mesh.attributes.domain_size('POINT'), 8)
    yield from ui.call_operator(e, "Line Trim")
    yield from e.leftmouse.cursor_motion(ui.cursor_motion_data_y(window))
    t.assertEqual(mesh.attributes.domain_size('POINT'), 10)


def primitive_tool_add():
    import bpy
    e, t, window = ui.test_window()

    yield e.ctrl.tab().s()                                                # Sculpt via pie menu.

    # The tool is not callable from the F3 menu, as it only sets the active tool instead of activating the
    # gizmo, work around this by using the toolbar to activate it instead.
    area = ui.get_window_area_by_type(window, 'VIEW_3D')
    position = (area.x + int(area.width * 0.05), area.y + area.height // 2)
    e.cursor_position_set(*position, move=True)                           # Move mouse over the toolbar
    yield e.shift.space()
    yield e.five()                                                        # Add Cube

    position = (area.x + area.width // 2, area.y + area.height // 2)
    yield e.cursor_position_set(*position, move=True)                     # Move mouse to center

    e.leftmouse.press()
    yield

    pixels = 10
    for delta in range(pixels):
        position = (position[0] + delta, position[1] + delta)
        yield e.cursor_position_set(*position, move=True)

    e.leftmouse.release()
    yield

    for delta in range(pixels):
        position = (position[0] - delta, position[1] - delta)
        yield e.cursor_position_set(*position, move=True)

    e.leftmouse.tap()
    yield

    mesh = bpy.context.object.data
    num_faces = mesh.attributes.domain_size('FACE')
    t.assertEqual(num_faces, 12)                                          # There should be 6 + 6 faces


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


def _configure_draw_brush(tip_roundness=1.0, spacing=10):
    import bpy

    sculpt = bpy.context.tool_settings.sculpt
    brush = sculpt.brush

    if brush.name != "Draw":
        bpy.ops.brush.asset_activate(
            asset_library_type='ESSENTIALS',
            relative_asset_identifier=(
                'brushes/essentials_brushes-mesh_sculpt.blend/Brush/Draw'
            ),
        )
        brush = sculpt.brush

    brush.tip_roundness = tip_roundness
    brush.spacing = spacing

    brush.use_unified_size = False
    brush.size = 60
    brush.use_locked_size = 'VIEW'
    brush.use_scene_spacing = 'VIEW'

    brush.strength = 1.0
    brush.use_unified_strength = False

    brush.stroke_method = 'SPACE'

    brush.input_samples = 1
    brush.use_unified_input_samples = False
    brush.use_smooth_stroke = False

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


def brush_stroke_on_press():
    import bpy
    e, t, window = ui.test_window()
    yield from _view3d_startup_area_maximized(e)

    area = ui.get_window_area_by_type(window, 'VIEW_3D')
    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    yield from _create_test_plane(e, window)

    yield e.ctrl.tab().s()

    # Setup draw brush.
    _configure_draw_brush()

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


def brush_stroke_on_small_drag():
    import bpy
    e, t, window = ui.test_window()
    yield from _view3d_startup_area_maximized(e)

    area = ui.get_window_area_by_type(window, 'VIEW_3D')
    center = ui.get_area_center_from_spacetype(window, 'VIEW_3D')

    yield from _create_test_plane(e, window)

    yield e.ctrl.tab().s()

    # Setup a draw brush that needs movement.
    # Spacing is set to 100 to test whether spacing affects whether an early dab is put down. It should not.
    _configure_draw_brush(tip_roundness=0.5, spacing=100)

    before = _extract_mesh_positions(window)

    e.cursor_position_set(*center, move=True)
    yield
    e.leftmouse.press()
    yield

    move_steps = 10
    pixels_per_step = 1

    for i in range(1, move_steps + 1):
        e.cursor_position_set(center[0] + i * pixels_per_step, center[1], move=True)
        yield

    e.leftmouse.release()
    yield

    after_press = _extract_mesh_positions(window)
    stats = _position_stats(before, after_press)

    changed = stats["changed"]

    t.assertGreater(changed, 0)
