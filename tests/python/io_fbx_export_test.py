# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

import math
import pathlib
import re
import sys
import tempfile
import unittest

import bpy
from mathutils import Matrix, Vector


class FBXExportTest(unittest.TestCase):
    def setUp(self):
        bpy.ops.wm.read_factory_settings(use_empty=True)
        self.tempdir = tempfile.TemporaryDirectory()
        self.addCleanup(self.tempdir.cleanup)
        self.filepath = pathlib.Path(self.tempdir.name) / "scene.fbx"

    def mesh_object(self, name, mesh=None, collection=None):
        if mesh is None:
            mesh = bpy.data.meshes.new(name + "Mesh")
            mesh.from_pydata([(0, 0, 0), (1, 0, 0), (0, 1, 0)], [], [(0, 1, 2)])
        obj = bpy.data.objects.new(name, mesh)
        (collection or bpy.context.scene.collection).objects.link(obj)
        return obj

    def empty(self, name):
        obj = bpy.data.objects.new(name, None)
        bpy.context.scene.collection.objects.link(obj)
        return obj

    def material_object(self, name):
        obj = self.mesh_object(name)
        material = bpy.data.materials.new(name + 'Material')
        obj.data.materials.append(material)
        tree = material.node_tree
        tree.nodes.clear()
        shader = tree.nodes.new('ShaderNodeBsdfPrincipled')
        output = tree.nodes.new('ShaderNodeOutputMaterial')
        tree.links.new(shader.outputs['BSDF'], output.inputs['Surface'])
        return material, shader

    def texture_image(self, name):
        image = bpy.data.images.new(name, width=2, height=2, alpha=False)
        source = pathlib.Path(self.tempdir.name) / 'source'
        source.mkdir(exist_ok=True)
        image.filepath_raw = str(source / (name + '.png'))
        image.file_format = 'PNG'
        image.save()
        return image

    def export(self, ascii=False, **kwargs):
        kwargs.setdefault('add_leaf_bones', False)
        self.assertEqual(
            bpy.ops.wm.fbx_export(filepath=str(self.filepath), ascii_format=ascii, **kwargs),
            {'FINISHED'},
        )
        return self.filepath.read_text() if ascii else None

    def import_exported(self, **kwargs):
        bpy.ops.wm.read_factory_settings(use_empty=True)
        self.assertEqual(bpy.ops.wm.fbx_import(filepath=str(self.filepath), **kwargs), {'FINISHED'})
        bpy.context.view_layer.update()

    def assert_matrix_equal(self, actual, expected):
        for row in range(4):
            for col in range(4):
                self.assertAlmostEqual(actual[row][col], expected[row][col], places=4)

    def test_linked_geometry_and_hierarchy(self):
        parent = self.empty("Parent")
        first = self.mesh_object("First")
        second = self.mesh_object("Second", first.data)
        first.parent = parent
        second.parent = parent
        second.location.x = 3
        text = self.export(ascii=True)
        self.assertEqual(len(re.findall(r'(?m)^\s*Geometry: \d+,', text)), 1)
        self.assertEqual(len(re.findall(r'(?m)^\s*Model: \d+,', text)), 3)
        self.import_exported()
        for name in ("First", "Second"):
            self.assertEqual(bpy.data.objects[name].parent.name, "Parent")

    def test_evaluated_transforms(self):
        parent = self.empty("Parent")
        parent.location = (2, -1, 4)
        parent.rotation_euler = (0.2, 0.3, math.pi / 2)
        parent.scale = (2, 2, 2)
        child = self.mesh_object("Child")
        child.parent = parent
        child.location = (1, 2, 3)
        child.delta_location = (0.5, -0.2, 0.7)
        child.rotation_euler = (0.3, -0.2, 0.7)
        target = self.empty("Target")
        target.location = (7, 8, 9)
        constraint = child.constraints.new('COPY_LOCATION')
        constraint.target = target
        bpy.context.view_layer.update()
        # Include parent inverse as well as evaluated constraints and delta channels
        child.matrix_parent_inverse = parent.matrix_world.inverted()
        bpy.context.view_layer.update()
        expected = {obj.name: obj.matrix_world.copy() for obj in (parent, child)}
        self.export()
        self.import_exported()
        for name, matrix in expected.items():
            self.assert_matrix_equal(bpy.data.objects[name].matrix_world, matrix)

    def test_baked_object_animation(self):
        scene = bpy.context.scene
        scene.frame_start = 3
        scene.frame_end = 7
        scene.render.fps = 48
        scene.render.fps_base = 1.25

        parent = self.empty("Parent")
        child = self.mesh_object("Child")
        child.parent = parent
        target = self.empty("Target")
        constraint = child.constraints.new('COPY_LOCATION')
        constraint.target = target

        for frame, angle, x, scale in ((3, 170, 1, 1), (7, 250, 4, 2)):
            parent.rotation_euler.z = math.radians(angle)
            parent.scale = (scale, scale, scale)
            target.location.x = x
            parent.keyframe_insert("rotation_euler", frame=frame)
            parent.keyframe_insert("scale", frame=frame)
            target.keyframe_insert("location", frame=frame)

        expected = {}
        for frame in range(scene.frame_start, scene.frame_end + 1):
            scene.frame_set(frame)
            expected[frame] = (parent.matrix_world.copy(), child.matrix_world.copy())

        scene.frame_set(5, subframe=0.25)
        static_matrices = (parent.matrix_world.copy(), child.matrix_world.copy())
        self.export()
        self.assertEqual(scene.frame_current, 5)
        self.assertAlmostEqual(scene.frame_subframe, 0.25)

        animated_path = self.filepath
        static_path = self.filepath.with_stem('static')
        self.filepath = static_path
        self.export(export_animation=False)

        self.filepath = animated_path
        self.import_exported(anim_offset=0)
        scene = bpy.context.scene
        self.assertAlmostEqual(scene.render.fps / scene.render.fps_base, 38.4, places=4)
        parent = bpy.data.objects["Parent"]
        child = bpy.data.objects["Child"]
        self.assertEqual(child.parent, parent)
        self.assertEqual(len(bpy.data.actions), 1)
        for frame, (parent_matrix, child_matrix) in expected.items():
            scene.frame_set(frame)
            self.assert_matrix_equal(parent.matrix_world, parent_matrix)
            self.assert_matrix_equal(child.matrix_world, child_matrix)

        self.filepath = static_path
        self.import_exported()
        self.assertEqual(len(bpy.data.actions), 0)
        for name, matrix in zip(("Parent", "Child"), static_matrices):
            self.assert_matrix_equal(bpy.data.objects[name].matrix_world, matrix)

    def test_baked_animation_subframe(self):
        obj = self.empty('Animated')
        scene = bpy.context.scene
        scene.frame_start, scene.frame_end = 1, 2
        for frame, x in ((1.0, 0), (1.5, 4), (2.0, 0)):
            obj.location.x = x
            obj.keyframe_insert(data_path='location', index=0, frame=frame)

        scene.frame_set(1, subframe=0.25)
        self.export(animation_frame_step=0.5)
        self.assertEqual(scene.frame_current, 1)
        self.assertAlmostEqual(scene.frame_subframe, 0.25)

        self.import_exported(anim_offset=0)
        obj = bpy.data.objects['Animated']
        scene = bpy.context.scene
        for frame, subframe, x in ((1, 0.0, 0), (1, 0.5, 4), (2, 0.0, 0)):
            with self.subTest(frame=frame, subframe=subframe):
                scene.frame_set(frame, subframe=subframe)
                self.assertAlmostEqual(obj.location.x, x)

    def test_baked_animation_fractional_step_keeps_last_frame(self):
        obj = self.empty('Animated')
        scene = bpy.context.scene
        scene.frame_start, scene.frame_end = 1, 5
        for frame, x in ((1, 0), (5, 8)):
            obj.location.x = x
            obj.keyframe_insert(data_path='location', index=0, frame=frame)
        # 4 / 0.1 is slightly less than 40 in single precision, which used to drop the last sample.
        self.export(animation_frame_step=0.1)
        self.import_exported(anim_offset=0)
        bpy.context.scene.frame_set(5)
        self.assertAlmostEqual(bpy.data.objects['Animated'].location.x, 8, places=4)

    def test_baked_action_takes(self):
        mesh = self.mesh_object('Mesh')
        mesh.shape_key_add(name='Basis')
        lift = mesh.shape_key_add(name='Lift')
        lift.data[1].co.z = 2
        keys = mesh.data.shape_keys
        camera = bpy.data.cameras.new('Camera')
        camera_object = bpy.data.objects.new('Camera', camera)
        scene = bpy.context.scene
        scene.collection.objects.link(camera_object)
        other = self.empty('Other')

        shot = bpy.data.actions.new('Shot')
        move = bpy.data.actions.new('Move')
        for datablock, action in ((mesh, shot), (keys, shot), (camera, shot), (other, move)):
            slot = action.slots.new(datablock.id_type, datablock.name)
            adt = datablock.animation_data_create()
            adt.action = action
            adt.action_slot = slot
        bindings = [(datablock, datablock.animation_data.action, datablock.animation_data.action_slot)
                    for datablock in (mesh, keys, camera, other)]

        for frame, x, weight, lens in ((10, 1, 0.25, 35), (12, 5, 0.75, 70)):
            mesh.location.x = x
            lift.value = weight
            camera.lens = lens
            mesh.keyframe_insert(data_path='location', index=0, frame=frame)
            lift.keyframe_insert(data_path='value', frame=frame)
            camera.keyframe_insert(data_path='lens', frame=frame)
        for frame, x in ((20, 3), (22, 7)):
            other.location.x = x
            other.keyframe_insert(data_path='location', index=0, frame=frame)

        # The active Action should be baked without the NLA contribution.
        track = mesh.animation_data.nla_tracks.new()
        strip = track.strips.new('Move', 10, move)
        strip.action_slot = other.animation_data.action_slot
        mesh.animation_data.action_blend_type = 'ADD'
        scene.frame_set(10)
        self.assertAlmostEqual(mesh.location.x, 4)

        scene.frame_start, scene.frame_end = 1, 5
        scene.frame_set(2, subframe=0.25)
        self.export(animation_mode='ACTIONS')
        self.assertEqual(scene.frame_current, 2)
        self.assertAlmostEqual(scene.frame_subframe, 0.25)
        self.assertTrue(mesh.animation_data.use_nla)
        for datablock, action, slot in bindings:
            self.assertEqual(datablock.animation_data.action, action)
            self.assertEqual(datablock.animation_data.action_slot, slot)

        self.import_exported(anim_offset=0)
        self.assertEqual(set(bpy.data.actions.keys()), {'Shot', 'Move'})
        mesh = bpy.data.objects['Mesh']
        keys = mesh.data.shape_keys
        camera = bpy.data.objects['Camera'].data
        other = bpy.data.objects['Other']
        shot = bpy.data.actions['Shot']
        self.assertEqual(len(shot.slots), 3)
        for datablock in (keys, camera):
            self.assertEqual(datablock.animation_data.action, shot)
        move = bpy.data.actions['Move']
        self.assertEqual(other.animation_data.action, move)
        self.assertEqual(len(move.slots), 2)
        # Takes are sorted by name and the importer assigns the first take that animates an object.
        self.assertEqual(mesh.animation_data.action, move)
        mesh.animation_data.action = shot
        mesh.animation_data.action_slot = next(
            slot for slot in shot.slots if slot.target_id_type == 'OBJECT')
        for frame, x, weight, lens, other_x in ((0, 1, 0.25, 35, 3), (2, 5, 0.75, 70, 7)):
            with self.subTest(frame=frame):
                bpy.context.scene.frame_set(frame)
                self.assertAlmostEqual(mesh.location.x, x)
                self.assertAlmostEqual(keys.key_blocks['Lift'].value, weight)
                self.assertAlmostEqual(camera.lens, lens)
                self.assertAlmostEqual(other.location.x, other_x)

    def test_baked_nla_action_takes(self):
        stashed = self.empty('Stashed')
        stripped = self.empty('Stripped')
        clip = bpy.data.actions.new('Clip')
        for obj, start, end in ((stashed, 2, 6), (stripped, 3, 9)):
            adt = obj.animation_data_create()
            slot = clip.slots.new(obj.id_type, obj.name)
            adt.action = clip
            adt.action_slot = slot
            for frame, x in ((10, start), (12, end)):
                obj.location.x = x
                obj.keyframe_insert(data_path='location', index=0, frame=frame)
            track = adt.nla_tracks.new()
            strip = track.strips.new('Clip', 30, clip)
            strip.action_slot = slot
            strip.scale = 2.0
            adt.action = None
            if obj == stashed:
                track.name = '[Action Stash]'
                track.mute = True
                track.lock = True
            else:
                # Reusing the same binding in another strip should not create another take.
                track.strips.new('Repeat', 50, clip).action_slot = slot

        stashed.location.x = 20
        stashed.keyframe_insert(data_path='location', index=0, frame=1)
        active = stashed.animation_data.action
        active.name = 'Active'
        clip_users = clip.users

        self.export(animation_mode='ACTIONS')
        self.assertEqual(stashed.animation_data.action, active)
        self.assertIsNone(stripped.animation_data.action)
        self.assertTrue(stashed.animation_data.nla_tracks[0].mute)
        self.assertEqual(clip.users, clip_users)

        self.import_exported(anim_offset=0)
        self.assertEqual(set(bpy.data.actions.keys()), {'Active', 'Clip'})
        clip = bpy.data.actions['Clip']
        self.assertEqual(len(clip.slots), 2)
        stashed = bpy.data.objects['Stashed']
        stripped = bpy.data.objects['Stripped']
        self.assertEqual(stashed.animation_data.action, bpy.data.actions['Active'])
        self.assertEqual(stripped.animation_data.action, clip)
        stashed.animation_data.action = clip
        stashed.animation_data.action_slot = clip.slots['OBStashed']
        for frame, stashed_x, stripped_x in ((0, 2, 3), (2, 6, 9)):
            with self.subTest(frame=frame):
                bpy.context.scene.frame_set(frame)
                self.assertAlmostEqual(stashed.location.x, stashed_x)
                self.assertAlmostEqual(stripped.location.x, stripped_x)

    def test_action_takes_keep_action_time(self):
        obj = self.empty('Animated')
        for frame, x in ((10, 1), (12, 5)):
            obj.location.x = x
            obj.keyframe_insert(data_path='location', index=0, frame=frame)
        obj.animation_data.action.name = 'Clip'
        self.export(animation_mode='ACTIONS', animation_slide_to_zero=False)
        self.import_exported(anim_offset=0)
        obj = bpy.data.objects['Animated']
        self.assertEqual(obj.animation_data.action.name, 'Clip')
        for frame, x in ((10, 1), (12, 5)):
            with self.subTest(frame=frame):
                bpy.context.scene.frame_set(frame)
                self.assertAlmostEqual(obj.location.x, x)

    def test_action_takes_isolate_other_actions(self):
        lead = self.empty('Lead')
        follow = self.empty('Follow')
        constraint = follow.constraints.new('COPY_LOCATION')
        constraint.target = lead
        for frame, x, angle in ((1, 0, 0), (2, 3, 45), (3, 6, 90)):
            lead.location.x = x
            lead.keyframe_insert(data_path='location', index=0, frame=frame)
            follow.rotation_euler.z = math.radians(angle)
            follow.keyframe_insert(data_path='rotation_euler', index=2, frame=frame)
        lead.animation_data.action.name = 'LeadAction'
        follow.animation_data.action.name = 'FollowAction'
        bpy.context.scene.frame_set(3)

        text = self.export(ascii=True, animation_mode='ACTIONS')
        self.assertEqual(lead.animation_data.action.name, 'LeadAction')
        self.assertEqual(follow.animation_data.action.name, 'FollowAction')
        # Constant channels are kept, but only keyed at the take start and end. The changing
        # properties (Lead translation, Follow rotation) are linear, so they need no middle key.
        key_counts = sorted(int(n) for n in re.findall(r'KeyTime: \*(\d+)', text))
        self.assertEqual(key_counts, [2] * 18)

        self.import_exported(anim_offset=0)
        follow = bpy.data.objects['Follow']
        action = follow.animation_data.action
        self.assertEqual(action.name, 'FollowAction')
        # The take of Follow sees Lead frozen at its static pose, like importers show it.
        for frame, angle in ((0, 0), (1, 45), (2, 90)):
            with self.subTest(frame=frame):
                bpy.context.scene.frame_set(frame)
                self.assertAlmostEqual(follow.matrix_world.translation.x, 6, places=4)
                self.assertAlmostEqual(follow.rotation_euler.z, math.radians(angle), places=4)

    def test_action_takes_start_from_static_pose(self):
        obj = self.empty('Blink')
        for frame, x in ((1, 0), (3, 6)):
            obj.location.x = x
            obj.keyframe_insert(data_path='location', index=0, frame=frame)
        first = obj.animation_data.action
        first.name = 'First'
        # A hidden object is not sampled, so it should keep the static pose in that take.
        second = bpy.data.actions.new('Second')
        obj.animation_data.action = second
        obj.hide_viewport = True
        obj.keyframe_insert(data_path='hide_viewport', frame=1)
        obj.keyframe_insert(data_path='hide_viewport', frame=3)
        track = obj.animation_data.nla_tracks.new()
        track.strips.new('Second', 1, second).action_slot = obj.animation_data.action_slot
        track.mute = True
        obj.animation_data.action = first
        obj.hide_viewport = False
        bpy.context.scene.frame_set(2)
        self.assertAlmostEqual(obj.location.x, 3)

        text = self.export(ascii=True, animation_mode='ACTIONS', visible_objects_only=True)
        self.assertEqual(len(re.findall(r'(?m)^\s*AnimationStack: \d+,', text)), 2)
        self.import_exported(anim_offset=0)
        obj = bpy.data.objects['Blink']
        second = bpy.data.actions['Second']
        obj.animation_data.action = second
        obj.animation_data.action_slot = second.slots[0]
        for frame in (0, 2):
            with self.subTest(frame=frame):
                bpy.context.scene.frame_set(frame)
                self.assertAlmostEqual(obj.location.x, 3)

    def test_animation_linear_key_reduction(self):
        scene = bpy.context.scene
        scene.frame_start, scene.frame_end = 1, 13
        obj = self.empty('Animated')
        # Location: hold, linear ramp, hold. Only the segment ends need keys.
        for frame, x in ((1, 0), (5, 0), (9, 4), (13, 4)):
            obj.location.x = x
            obj.keyframe_insert(data_path='location', index=0, frame=frame)
        anim = obj.animation_data
        channelbag = anim.action.layers[0].strips[0].channelbag(anim.action_slot)
        for key in channelbag.fcurves.find('location', index=0).keyframe_points:
            key.interpolation = 'LINEAR'
        # Rotation: a Bezier ease. Only its middle sample is linearly redundant, since the ease is
        # symmetric around it.
        for frame, angle in ((1, 0), (13, 90)):
            obj.rotation_euler.z = math.radians(angle)
            obj.keyframe_insert(data_path='rotation_euler', index=2, frame=frame)

        expected = {}
        for frame in range(scene.frame_start, scene.frame_end + 1):
            scene.frame_set(frame)
            expected[frame] = obj.matrix_world.copy()

        text = self.export(ascii=True)
        key_counts = sorted(int(n) for n in re.findall(r'KeyTime: \*(\d+)', text))
        self.assertEqual(key_counts, [4] * 3 + [12] * 3)

        self.import_exported(anim_offset=0)
        obj = bpy.data.objects['Animated']
        for frame, matrix in expected.items():
            with self.subTest(frame=frame):
                bpy.context.scene.frame_set(frame)
                self.assert_matrix_equal(obj.matrix_world, matrix)

    def test_disabled_animation_writes_no_takes(self):
        obj = self.empty('Animated')
        obj.keyframe_insert(data_path='location', frame=1)
        for mode in ('SCENE', 'ACTIONS'):
            with self.subTest(mode=mode):
                text = self.export(ascii=True, export_animation=False, animation_mode=mode)
                self.assertNotIn('AnimationStack:', text)
                self.assertNotIn('Take:', text)

    def test_selected_child_keeps_transform_only_parent(self):
        parent = self.mesh_object("Parent")
        child = self.mesh_object("Child")
        child.parent = parent
        self.mesh_object("Unselected")
        child.select_set(True)
        text = self.export(ascii=True, selected_objects_only=True)
        self.assertEqual(len(re.findall(r'(?m)^\s*Geometry: \d+,', text)), 1)
        self.import_exported()
        self.assertEqual(set(bpy.data.objects.keys()), {"Parent", "Child"})
        self.assertEqual(bpy.data.objects["Parent"].type, 'EMPTY')
        self.assertEqual(bpy.data.objects["Child"].parent.name, "Parent")

    def test_static_armature_with_bone_parent(self):
        armature = bpy.data.armatures.new("Rig")
        rig = bpy.data.objects.new("Rig", armature)
        bpy.context.scene.collection.objects.link(rig)
        rig.location = (2, -1, 4)
        rig.rotation_euler = (0.2, 0.3, -0.4)
        rig.scale = (1.5, 1.5, 1.5)

        bpy.context.view_layer.objects.active = rig
        bpy.ops.object.mode_set(mode='EDIT')
        root = armature.edit_bones.new("Root")
        root.head = (0, 0, 1)
        root.tail = (0, 2, 1)
        root.roll = 0.2
        tip = armature.edit_bones.new("Tip")
        tip.parent = root
        tip.head = root.tail
        tip.tail = (1, 3, 2)
        tip.roll = -0.4
        bpy.ops.object.mode_set(mode='OBJECT')

        child = self.empty("Attachment")
        child.parent = rig
        child.parent_type = 'BONE'
        child.parent_bone = "Tip"
        child.location = (1, -0.5, 0.25)
        child.rotation_euler = (0.1, -0.2, 0.3)
        bpy.context.view_layer.update()
        expected_rig = rig.matrix_world.copy()
        expected_child = child.matrix_world.copy()
        expected_bones = {bone.name: bone.matrix_local.copy() for bone in armature.bones}

        self.export()
        self.import_exported()

        rig = bpy.data.objects["Rig"]
        child = bpy.data.objects["Attachment"]
        self.assertEqual(rig.type, 'ARMATURE')
        self.assert_matrix_equal(rig.matrix_world, expected_rig)
        self.assertEqual(set(rig.data.bones.keys()), expected_bones.keys())
        self.assertIsNone(rig.data.bones["Root"].parent)
        self.assertEqual(rig.data.bones["Tip"].parent.name, "Root")
        for name, matrix in expected_bones.items():
            self.assert_matrix_equal(rig.data.bones[name].matrix_local, matrix)
        self.assertEqual(child.parent, rig)
        self.assertEqual(child.parent_type, 'BONE')
        self.assertEqual(child.parent_bone, "Tip")
        self.assert_matrix_equal(child.matrix_world, expected_child)

    def test_static_mesh_skinning(self):
        armature = bpy.data.armatures.new("Rig")
        rig = bpy.data.objects.new("Rig", armature)
        bpy.context.scene.collection.objects.link(rig)
        rig.location = (2, -1, 4)
        rig.rotation_euler.z = 0.3
        bpy.context.view_layer.objects.active = rig
        bpy.ops.object.mode_set(mode='EDIT')
        root = armature.edit_bones.new("Root")
        root.head = (0, 0, 0)
        root.tail = (0, 1, 0)
        tip = armature.edit_bones.new("Tip")
        tip.parent = root
        tip.head = root.tail
        tip.tail = (0, 2, 0)
        bpy.ops.object.mode_set(mode='OBJECT')

        obj = self.mesh_object("Skin")
        obj.parent = rig
        obj.location = (0.2, 0.5, 0)
        obj.rotation_euler.z = -0.4
        root_group = obj.vertex_groups.new(name="Root")
        root_group.add([0], 1.0, 'REPLACE')
        root_group.add([2], 0.25, 'REPLACE')
        tip_group = obj.vertex_groups.new(name="Tip")
        tip_group.add([1], 1.0, 'REPLACE')
        tip_group.add([2], 0.75, 'REPLACE')
        obj.modifiers.new(name="Array", type='ARRAY').count = 2
        obj.modifiers.new(name="Armature", type='ARMATURE').object = rig

        attachment = self.empty("Attachment")
        attachment.parent = rig
        attachment.parent_type = 'BONE'
        attachment.parent_bone = "Tip"
        attachment.location = (0.3, 0.2, 0.1)

        def evaluated_positions(obj):
            bpy.context.view_layer.update()
            evaluated = obj.evaluated_get(bpy.context.evaluated_depsgraph_get())
            return [evaluated.matrix_world @ vertex.co for vertex in evaluated.data.vertices]

        rest_positions = evaluated_positions(obj)
        rest_attachment = attachment.matrix_world.copy()
        rest_bones = {bone.name: bone.matrix_local.copy() for bone in armature.bones}
        rig.pose.bones["Root"].location.x = 0.5
        rig.pose.bones["Tip"].rotation_mode = 'XYZ'
        rig.pose.bones["Tip"].rotation_euler.z = math.pi / 3
        posed_positions = evaluated_positions(obj)
        posed_attachment = attachment.matrix_world.copy()
        posed_bones = {bone.name: bone.matrix.copy() for bone in rig.pose.bones}
        self.assertGreater((posed_positions[2] - rest_positions[2]).length, 0.1)
        self.export()
        self.assertEqual(armature.pose_position, 'POSE')
        self.import_exported()

        rig = bpy.data.objects["Rig"]
        obj = bpy.data.objects["Skin"]
        attachment = bpy.data.objects["Attachment"]
        self.assertEqual(len(obj.modifiers), 1)
        self.assertEqual(obj.modifiers[0].type, 'ARMATURE')
        self.assertEqual(obj.modifiers[0].object, rig)
        weights = [{"Root": 1.0}, {"Tip": 1.0}, {"Root": 0.25, "Tip": 0.75}]
        self.assertEqual(
            [{obj.vertex_groups[g.group].name: g.weight for g in v.groups} for v in obj.data.vertices],
            weights * 2,
        )
        self.assertEqual(attachment.parent, rig)
        self.assertEqual(attachment.parent_type, 'BONE')
        self.assertEqual(attachment.parent_bone, "Tip")
        actual_posed = evaluated_positions(obj)
        self.assert_matrix_equal(attachment.matrix_world, posed_attachment)
        for bone in rig.pose.bones:
            self.assert_matrix_equal(bone.bone.matrix_local, rest_bones[bone.name])
            self.assert_matrix_equal(bone.matrix, posed_bones[bone.name])
            bone.matrix_basis = Matrix.Identity(4)
        actual_rest = evaluated_positions(obj)
        self.assert_matrix_equal(attachment.matrix_world, rest_attachment)
        for actual, expected in ((actual_rest, rest_positions), (actual_posed, posed_positions)):
            self.assertEqual(len(actual), len(expected))
            for actual_pos, expected_pos in zip(actual, expected):
                self.assertAlmostEqual((actual_pos - expected_pos).length, 0, places=4)

    def test_baked_bone_animation(self):
        scene = bpy.context.scene
        scene.frame_end = 4
        armature = bpy.data.armatures.new("Rig")
        rig = bpy.data.objects.new("Rig", armature)
        scene.collection.objects.link(rig)
        rig.location = (2, -1, 4)
        rig.rotation_euler.z = 0.3
        bpy.context.view_layer.objects.active = rig
        bpy.ops.object.mode_set(mode='EDIT')
        root = armature.edit_bones.new("Root")
        root.tail = (0, 1, 0)
        tip = armature.edit_bones.new("Tip")
        tip.parent = root
        tip.head = root.tail
        tip.tail = (0, 2, 0)
        bpy.ops.object.mode_set(mode='OBJECT')

        mesh = self.mesh_object("Skin")
        mesh.parent = rig
        mesh.vertex_groups.new(name="Root").add([0], 1, 'REPLACE')
        mesh.vertex_groups.new(name="Tip").add([1, 2], 1, 'REPLACE')
        mesh.modifiers.new(name="Armature", type='ARMATURE').object = rig

        attachment = self.mesh_object("Attachment")
        attachment.parent = rig
        attachment.parent_type = 'BONE'
        attachment.parent_bone = "Tip"
        attachment.location = (0.25, -0.5, 0.1)

        root = rig.pose.bones["Root"]
        tip = rig.pose.bones["Tip"]
        tip.rotation_mode = 'XYZ'
        for frame, offset, angle in ((1, 0.0, 0.0), (4, 0.75, math.pi / 3)):
            root.location.x = offset
            tip.rotation_euler.z = angle
            attachment.location.y = -0.5 + offset
            attachment.rotation_euler.x = angle * 0.5
            root.keyframe_insert("location", frame=frame)
            tip.keyframe_insert("rotation_euler", frame=frame)
            attachment.keyframe_insert("location", frame=frame)
            attachment.keyframe_insert("rotation_euler", frame=frame)

        def evaluated_positions(obj):
            evaluated = obj.evaluated_get(bpy.context.evaluated_depsgraph_get())
            return [evaluated.matrix_world @ vertex.co for vertex in evaluated.data.vertices]

        expected = {}
        for frame in range(1, 5):
            scene.frame_set(frame)
            expected[frame] = (evaluated_positions(mesh), attachment.matrix_world.copy())

        scene.frame_set(2)
        self.export()
        self.import_exported(anim_offset=0)

        rig = bpy.data.objects["Rig"]
        mesh = bpy.data.objects["Skin"]
        attachment = bpy.data.objects["Attachment"]
        self.assertEqual(mesh.modifiers[0].object, rig)
        self.assertEqual(attachment.parent, rig)
        self.assertEqual(attachment.parent_type, 'BONE')
        self.assertEqual(attachment.parent_bone, "Tip")
        for frame, (positions, matrix) in expected.items():
            with self.subTest(frame=frame):
                bpy.context.scene.frame_set(frame)
                self.assert_matrix_equal(attachment.matrix_world, matrix)
                actual = evaluated_positions(mesh)
                self.assertEqual(len(actual), len(positions))
                for actual_pos, expected_pos in zip(actual, positions):
                    self.assertAlmostEqual((actual_pos - expected_pos).length, 0, places=4)

    def build_transform_scene(self):
        scene = bpy.context.scene
        scene.frame_end = 3
        parent = self.empty("Parent")
        parent.rotation_euler = (0.3, 0.2, 0.1)
        child = self.mesh_object("Child")
        child.parent = parent
        child.location = (0, 1, 0)
        child.rotation_euler = (0.5, 0, 0.2)
        child.shape_key_add(name="Basis")
        child.shape_key_add(name="Up").data[1].co.z += 1
        child.data.shape_keys.key_blocks["Up"].value = 0.5

        armature = bpy.data.armatures.new("Rig")
        rig = bpy.data.objects.new("Rig", armature)
        scene.collection.objects.link(rig)
        rig.location = (-2, 0, 1)
        rig.rotation_euler.z = 0.4
        bpy.context.view_layer.objects.active = rig
        bpy.ops.object.mode_set(mode='EDIT')
        root = armature.edit_bones.new("Root")
        root.tail = (0, 1, 0)
        tip = armature.edit_bones.new("Tip")
        tip.parent = root
        tip.head = root.tail
        tip.tail = (0.5, 2, 0)
        bpy.ops.object.mode_set(mode='OBJECT')
        skin = self.mesh_object("Skin")
        skin.parent = rig
        skin.vertex_groups.new(name="Root").add([0], 1, 'REPLACE')
        skin.vertex_groups.new(name="Tip").add([1, 2], 1, 'REPLACE')
        skin.modifiers.new(name="Armature", type='ARMATURE').object = rig
        attachment = self.mesh_object("Attachment")
        attachment.parent = rig
        attachment.parent_type = 'BONE'
        attachment.parent_bone = "Tip"
        attachment.location = (0.25, -0.5, 0.1)

        camera = bpy.data.objects.new("Camera", bpy.data.cameras.new("Camera"))
        scene.collection.objects.link(camera)
        camera.location = (3, -4, 2)
        camera.rotation_euler = (1.1, 0.1, 0.6)
        light = bpy.data.objects.new("Light", bpy.data.lights.new("Light", 'SPOT'))
        scene.collection.objects.link(light)
        light.parent = parent
        light.location = (1, 0, 2)
        light.rotation_euler = (0.4, 0.3, 0)

        tip_pose = rig.pose.bones["Tip"]
        tip_pose.rotation_mode = 'XYZ'
        for frame, x, angle in ((1, 1, 0.0), (3, 4, 0.8)):
            parent.location.x = x
            tip_pose.rotation_euler.x = angle
            parent.keyframe_insert("location", frame=frame)
            tip_pose.keyframe_insert("rotation_euler", frame=frame)

    def transform_scene_state(self):
        def world_positions(name):
            obj = bpy.data.objects[name]
            evaluated = obj.evaluated_get(bpy.context.evaluated_depsgraph_get())
            return [evaluated.matrix_world @ vertex.co for vertex in evaluated.data.vertices]

        def world_axes(name):
            matrix = bpy.data.objects[name].matrix_world
            return (matrix.translation.copy(),
                    (matrix.to_3x3() @ Vector((0, 0, -1))).normalized(),
                    (matrix.to_3x3() @ Vector((0, 1, 0))).normalized())

        state = {}
        for frame in (1, 2, 3):
            bpy.context.scene.frame_set(frame)
            state[frame] = {
                "positions": {name: world_positions(name) for name in ("Child", "Skin", "Attachment")},
                "axes": {name: world_axes(name) for name in ("Camera", "Light")},
            }
        return state

    def test_axis_conversion_and_scale(self):
        for bake, scale, forward, up in ((True, 2.0, 'NEGATIVE_Z', 'Y'),
                                         (False, 2.0, 'X', 'NEGATIVE_Y'),
                                         (True, 0.5, 'X', 'Z'),
                                         (True, 1.0, 'Y', 'Z')):
            with self.subTest(bake_axis_conversion=bake, scale=scale, forward=forward, up=up):
                bpy.ops.wm.read_factory_settings(use_empty=True)
                self.build_transform_scene()
                expected = self.transform_scene_state()
                clip_end = bpy.data.cameras["Camera"].clip_end
                bpy.context.scene.frame_set(2)
                self.export(bake_axis_conversion=bake, global_scale=scale,
                            forward_axis=forward, up_axis=up)
                self.import_exported(anim_offset=0)
                self.assertAlmostEqual(bpy.data.cameras["Camera"].clip_end, clip_end * scale, places=3)
                actual = self.transform_scene_state()
                for frame, state in expected.items():
                    for name, positions in state["positions"].items():
                        for actual_pos, expected_pos in zip(actual[frame]["positions"][name], positions):
                            self.assertAlmostEqual((actual_pos - expected_pos * scale).length, 0,
                                                   places=4, msg=f"{name} at frame {frame}")
                    for name, (location, direction, up_dir) in state["axes"].items():
                        actual_location, actual_direction, actual_up = actual[frame]["axes"][name]
                        self.assertAlmostEqual((actual_location - location * scale).length, 0,
                                               places=4, msg=f"{name} at frame {frame}")
                        self.assertAlmostEqual((actual_direction - direction).length, 0,
                                               places=4, msg=f"{name} at frame {frame}")
                        if name == "Camera":
                            self.assertAlmostEqual((actual_up - up_dir).length, 0,
                                                   places=4, msg=f"{name} at frame {frame}")

    def test_axis_conversion_header_and_roots(self):
        def model_rotation(text, name):
            block = re.search(r'Model: \d+, "Model::' + name + r'".*?\n\t}', text, re.S).group(0)
            match = re.search(r'"Lcl Rotation", "Lcl Rotation", "", "A\+?",([^\n]+)', block)
            return [float(v) for v in match.group(1).split(',')] if match else [0, 0, 0]

        def header_axes(text):
            return {name: int(re.search(r'"' + name + r'", "int", "Integer", "",(-?\d+)', text).group(1))
                    for name in ("UpAxis", "UpAxisSign", "FrontAxis", "FrontAxisSign",
                                 "CoordAxis", "CoordAxisSign")}

        self.empty("Root").rotation_euler.z = math.radians(30)
        # Same values as the Python exporter's RIGHT_HAND_AXES table.
        text = self.export(ascii=True)
        self.assertEqual(header_axes(text), {"UpAxis": 1, "UpAxisSign": 1, "FrontAxis": 2,
                                             "FrontAxisSign": 1, "CoordAxis": 0, "CoordAxisSign": 1})
        for value, expected in zip(model_rotation(text, "Root"), (-90, 30, 0)):
            self.assertAlmostEqual(value, expected, places=4)
        text = self.export(ascii=True, forward_axis='Y', up_axis='Z')
        self.assertEqual(header_axes(text), {"UpAxis": 2, "UpAxisSign": 1, "FrontAxis": 1,
                                             "FrontAxisSign": -1, "CoordAxis": 0, "CoordAxisSign": 1})
        # Baked: rotation around Blender's up axis becomes rotation around the FBX up axis.
        text = self.export(ascii=True, bake_axis_conversion=True)
        for value, expected in zip(model_rotation(text, "Root"), (0, 30, 0)):
            self.assertAlmostEqual(value, expected, places=4)

    def test_attributeless_nodes_are_null_models(self):
        # Python's FBX importer only uses "Null" or "Root" models as armature objects.
        armature = bpy.data.armatures.new("Rig")
        rig = bpy.data.objects.new("Rig", armature)
        bpy.context.scene.collection.objects.link(rig)
        bpy.context.view_layer.objects.active = rig
        bpy.ops.object.mode_set(mode='EDIT')
        armature.edit_bones.new("Bone").tail = (0, 1, 0)
        bpy.ops.object.mode_set(mode='OBJECT')
        self.empty("Empty")
        text = self.export(ascii=True)
        models = dict(re.findall(r'Model: \d+, "Model::(\w+)", "(\w*)"', text))
        self.assertEqual(models, {"Rig": "Null", "Empty": "Null", "Bone": "LimbNode"})

    def test_leaf_bones_deform_only_and_bone_properties(self):
        armature = bpy.data.armatures.new("Rig")
        rig = bpy.data.objects.new("Rig", armature)
        bpy.context.scene.collection.objects.link(rig)
        bpy.context.view_layer.objects.active = rig
        bpy.ops.object.mode_set(mode='EDIT')
        # Root (no deform) -> Arm (deform) -> Hand (deform), Root -> Control (no deform).
        bones = {}
        for name, parent, head, tail, deform in (("Root", None, (0, 0, 0), (0, 1, 0), False),
                                                 ("Arm", "Root", (0, 1, 0), (0, 3, 0), True),
                                                 ("Hand", "Arm", (0, 3, 0), (0, 3.5, 0), True),
                                                 ("Control", "Root", (1, 0, 0), (1, 0, 2), False)):
            bone = armature.edit_bones.new(name)
            bone.head, bone.tail, bone.use_deform = head, tail, deform
            bone.parent = bones.get(parent)
            bones[name] = bone
        bpy.ops.object.mode_set(mode='OBJECT')
        rig.pose.bones["Arm"]["weight"] = 2.5
        rig.pose.bones["Arm"]["tag"] = "left"

        model = r'Model: \d+, "Model::([^"]*)", "LimbNode"'
        for deform_only, leaves, expected in (
                (False, False, {"Root", "Arm", "Hand", "Control"}),
                (False, True, {"Root", "Arm", "Hand", "Control", "Hand_end", "Control_end"}),
                (True, False, {"Root", "Arm", "Hand"}),
                (True, True, {"Root", "Arm", "Hand", "Hand_end"})):
            with self.subTest(only_deform_bones=deform_only, add_leaf_bones=leaves):
                text = self.export(ascii=True, only_deform_bones=deform_only, add_leaf_bones=leaves)
                self.assertEqual(set(re.findall(model, text)), expected)

        self.export(add_leaf_bones=True)
        self.import_exported()
        bones = bpy.data.objects["Rig"].data.bones
        # Leaf bones are placed at the bone tails, so the last bones keep their length.
        self.assertAlmostEqual((bones["Hand_end"].head_local - Vector((0, 3.5, 0))).length, 0, places=4)
        self.assertAlmostEqual((bones["Control_end"].head_local - Vector((1, 0, 2))).length, 0, places=4)
        pose_bone = bpy.data.objects["Rig"].pose.bones["Arm"]
        self.assertAlmostEqual(pose_bone["weight"], 2.5)
        self.assertEqual(pose_bone["tag"], "left")
        self.import_exported(ignore_leaf_bones=True)
        self.assertEqual({bone.name for bone in bpy.data.objects["Rig"].data.bones},
                         {"Root", "Arm", "Hand", "Control"})

    def test_mesh_skinned_to_two_armatures(self):
        obj = self.mesh_object("Skin")
        obj.parent = self.empty("Parent")
        obj.parent.location = (3, -2, 1)
        bindings = (("RigA", "BoneA", 0, 0.25), ("RigB", "BoneB", 1, 0.75))
        for rig_name, bone_name, vertex, blend_weight in bindings:
            armature = bpy.data.armatures.new(rig_name)
            rig = bpy.data.objects.new(rig_name, armature)
            bpy.context.scene.collection.objects.link(rig)
            bpy.context.view_layer.objects.active = rig
            bpy.ops.object.mode_set(mode='EDIT')
            armature.edit_bones.new(bone_name).tail = (0, 1, 0)
            bpy.ops.object.mode_set(mode='OBJECT')

            group = obj.vertex_groups.new(name=bone_name)
            group.add([vertex], 1.0, 'REPLACE')
            group.add([2], blend_weight, 'REPLACE')
            obj.modifiers.new(name=rig_name, type='ARMATURE').object = rig

        bpy.context.view_layer.update()
        expected_matrix = obj.matrix_world.copy()
        text = self.export(ascii=True)
        # Blender's importer reparents skinned meshes to a rig, so check the FBX connection.
        models = re.findall(r'(?m)^\s*Model: (\d+), "Model::([^"]+)"', text)
        model_ids = {name: model_id for model_id, name in models}
        self.assertRegex(text, rf'(?m)^\s*C: "OO",\s*{model_ids["Skin"]},\s*{model_ids["Parent"]}\s*$')
        self.import_exported()

        obj = bpy.data.objects["Skin"]
        self.assert_matrix_equal(obj.matrix_world, expected_matrix)
        self.assertCountEqual(
            [(modifier.type, modifier.object) for modifier in obj.modifiers],
            [('ARMATURE', bpy.data.objects[rig_name]) for rig_name, _, _, _ in bindings],
        )
        self.assertEqual(
            [{obj.vertex_groups[g.group].name: g.weight for g in v.groups} for v in obj.data.vertices],
            [{"BoneA": 1.0}, {"BoneB": 1.0}, {"BoneA": 0.25, "BoneB": 0.75}],
        )

    def test_collection_instances_share_geometry(self):
        collection = bpy.data.collections.new("Prototype")
        self.mesh_object("Source", collection=collection)
        for i in range(2):
            obj = self.empty("Instance" + str(i))
            obj.instance_type = 'COLLECTION'
            obj.instance_collection = collection
            obj.location = (i * 4 + 1, 2, 3)
        text = self.export(ascii=True)
        self.assertEqual(len(re.findall(r'(?m)^\s*Geometry: \d+,', text)), 1)
        self.import_exported()
        meshes = [obj for obj in bpy.data.objects if obj.type == 'MESH']
        self.assertEqual(len(meshes), 2)
        # Instances follow the instancer visibility, not the one of the unlinked prototype.
        self.assertFalse(any(obj.hide_viewport for obj in meshes))
        positions = sorted(tuple(round(v, 4) for v in obj.matrix_world.translation) for obj in meshes)
        self.assertEqual(positions, [(1, 2, 3), (5, 2, 3)])

    def test_baked_collection_instance_animation(self):
        # Scenes with instances sample their transforms through the hierarchy iterator.
        collection = bpy.data.collections.new("Prototype")
        self.mesh_object("Source", collection=collection)
        instancer = self.empty("Instancer")
        instancer.instance_type = 'COLLECTION'
        instancer.instance_collection = collection
        scene = bpy.context.scene
        scene.frame_start, scene.frame_end = 1, 3
        for frame, x in ((1, 0), (3, 4)):
            instancer.location.x = x
            instancer.keyframe_insert(data_path='location', index=0, frame=frame)
        scene.frame_set(1)
        self.export()
        self.import_exported(anim_offset=0)
        instance = next(obj for obj in bpy.data.objects if obj.type == 'MESH')
        for frame, x in ((1, 0), (2, 2), (3, 4)):
            with self.subTest(frame=frame):
                bpy.context.scene.frame_set(frame)
                self.assertAlmostEqual(instance.matrix_world.translation.x, x, places=4)

    def test_geometry_nodes_instances(self):
        obj = self.mesh_object("Scatter", mesh=bpy.data.meshes.new("ScatterMesh"))
        cone_material = bpy.data.materials.new("ConeMaterial")
        group = bpy.data.node_groups.new("Scatter", 'GeometryNodeTree')
        group.interface.new_socket(name="Geometry", in_out='OUTPUT', socket_type='NodeSocketGeometry')
        nodes, links = group.nodes, group.links
        join = nodes.new('GeometryNodeJoinGeometry')
        links.new(join.outputs['Geometry'], nodes.new('NodeGroupOutput').inputs['Geometry'])
        cone = nodes.new('GeometryNodeSetMaterial')
        cone.inputs['Material'].default_value = cone_material
        links.new(nodes.new('GeometryNodeMeshCone').outputs['Mesh'], cone.inputs['Geometry'])
        for count, y, instance in ((3, 0, nodes.new('GeometryNodeMeshCube').outputs['Mesh']),
                                   (2, 5, cone.outputs['Geometry'])):
            points = nodes.new('GeometryNodeMeshLine')
            points.inputs['Count'].default_value = count
            points.inputs['Start Location'].default_value = (0, y, 0)
            instance_on_points = nodes.new('GeometryNodeInstanceOnPoints')
            links.new(points.outputs['Mesh'], instance_on_points.inputs['Points'])
            links.new(instance, instance_on_points.inputs['Instance'])
            links.new(instance_on_points.outputs['Instances'], join.inputs['Geometry'])
        obj.modifiers.new("Scatter", 'NODES').node_group = group

        text = self.export(ascii=True)
        # One geometry per instanced mesh, none for the instancer which has only instances.
        self.assertEqual(
            sorted(int(n) // 3 for n in re.findall(
                r'Geometry: \d+, "Geometry::[^"]*", "Mesh" \{\s*Vertices: \*(\d+)', text)),
            [8, 33])
        self.import_exported()
        self.assertEqual(bpy.data.objects["Scatter"].type, 'EMPTY')
        instances = sorted(
            (tuple(round(v, 4) for v in obj.matrix_world.translation), len(obj.data.vertices),
             obj.data.name, 'ConeMaterial' in obj.data.materials)
            for obj in bpy.data.objects if obj.type == 'MESH')
        cube, cone = instances[0][2], instances[3][2]
        self.assertNotEqual(cube, cone)
        self.assertEqual(instances, [
            ((0, 0, 0), 8, cube, False), ((0, 0, 1), 8, cube, False), ((0, 0, 2), 8, cube, False),
            ((0, 5, 0), 33, cone, True), ((0, 5, 1), 33, cone, True),
        ])

    def build_other_object_types(self):
        link = bpy.context.scene.collection.objects.link
        bevel = bpy.data.curves.new("BevelCurve", 'CURVE')
        bevel.bevel_depth = 0.1
        bevel.materials.append(bpy.data.materials.new("CurveMaterial"))
        for name, curve in (("BevelCurve", bevel), ("WireCurve", bpy.data.curves.new("WireCurve", 'CURVE'))):
            spline = curve.splines.new('POLY')
            spline.points.add(1)
            spline.points[1].co = (1, 0, 0, 1)
            link(bpy.data.objects.new(name, curve))
        link(bpy.data.objects.new("Text", bpy.data.curves.new("Text", 'FONT')))
        bpy.ops.surface.primitive_nurbs_surface_sphere_add(location=(5, 0, 0))
        bpy.context.object.name = "Surface"
        # One meta-ball family, only the basis object "Ball" has a mesh.
        for i, name in enumerate(("Ball", "Ball.001")):
            bpy.ops.object.metaball_add(location=(0, 5, i))
            bpy.context.object.name = name
            bpy.context.object.data.name = name
        link(bpy.data.objects.new("PointCloud", bpy.data.pointclouds.new("PointCloud")))

        def node_group(name, build):
            group = bpy.data.node_groups.new(name, 'GeometryNodeTree')
            group.interface.new_socket(name="Geometry", in_out='INPUT', socket_type='NodeSocketGeometry')
            group.interface.new_socket(name="Geometry", in_out='OUTPUT', socket_type='NodeSocketGeometry')
            nodes = group.nodes
            output = build(nodes, group.links, nodes.new('NodeGroupInput').outputs['Geometry'])
            group.links.new(output, nodes.new('NodeGroupOutput').inputs['Geometry'])
            return group

        def curve_to_mesh(nodes, links, geometry):
            node = nodes.new('GeometryNodeCurveToMesh')
            links.new(geometry, node.inputs['Curve'])
            links.new(nodes.new('GeometryNodeCurvePrimitiveCircle').outputs['Curve'], node.inputs['Profile Curve'])
            return node.outputs['Mesh']

        def instance_cubes(nodes, links, geometry):
            node = nodes.new('GeometryNodeInstanceOnPoints')
            links.new(nodes.new('GeometryNodePoints').outputs['Points'], node.inputs['Points'])
            links.new(nodes.new('GeometryNodeMeshCube').outputs['Mesh'], node.inputs['Instance'])
            return node.outputs['Instances']

        hair = bpy.data.objects.new("Hair", bpy.data.hair_curves.new("Hair"))
        hair.data.add_curves([2])
        hair.data.position_data.foreach_set("vector", [0, 0, 0, 0, 0, 1])
        hair.modifiers.new("CurveToMesh", 'NODES').node_group = node_group("CurveToMesh", curve_to_mesh)
        link(hair)
        scatter = bpy.data.objects.new("Scatter", bpy.data.pointclouds.new("Scatter"))
        scatter.modifiers.new("Cubes", 'NODES').node_group = node_group("Cubes", instance_cubes)
        link(scatter)

        # Evaluated mesh vertex counts. Non-mesh objects expose their mesh as an instance of themselves.
        depsgraph = bpy.context.evaluated_depsgraph_get()
        return {instance.object.name: len(instance.object.data.vertices)
                for instance in depsgraph.object_instances
                if instance.object.name in {"BevelCurve", "Text", "Surface", "Ball", "Hair"} and
                isinstance(instance.object.data, bpy.types.Mesh)}

    def test_other_object_types(self):
        vertex_counts = self.build_other_object_types()
        model = r'Model: \d+, "Model::([^"]*)", "(\w*)"'
        geometry = r'Geometry: \d+, "Geometry::([^"]*)", "Mesh" \{\s*Vertices: \*(\d+)'
        for apply, loose_edges in ((True, False), (True, True), (False, False)):
            with self.subTest(apply_modifiers=apply, export_loose_edges=loose_edges):
                text = self.export(ascii=True, apply_modifiers=apply, export_loose_edges=loose_edges)
                expected = {"BevelCurve": "Mesh", "Text": "Mesh", "Surface": "Mesh", "Ball": "Mesh"}
                if apply:
                    expected.update({"Hair": "Mesh", "Scatter": "Null", "Scatter-0-0": "Mesh"})
                if loose_edges:
                    expected["WireCurve"] = "Mesh"
                self.assertEqual(dict(re.findall(model, text)), expected)
                geometries = {name: int(n) // 3 for name, n in re.findall(geometry, text)}
                self.assertEqual({name: geometries[name] for name in ("BevelCurve", "Text", "SurfSphere")},
                                 {name: vertex_counts[obj] for name, obj in
                                  (("BevelCurve", "BevelCurve"), ("Text", "Text"), ("SurfSphere", "Surface"))})
                self.assertEqual(geometries["Ball"], vertex_counts["Ball"])
                self.assertIn('"Material::CurveMaterial"', text)
                if apply:
                    self.assertEqual(geometries["Hair"], vertex_counts["Hair"])
                    self.assertEqual(geometries["Mesh"], 8)
                if loose_edges:
                    self.assertEqual(geometries["WireCurve"], 2)
                    self.assertRegex(text, r'Edges: \*1 \{\s*a: 0\s*\}')

        self.export()
        self.import_exported()
        self.assertEqual({obj.name: len(obj.data.vertices) for obj in bpy.data.objects if obj.name in vertex_counts},
                         vertex_counts)
        self.assertEqual(bpy.data.objects["BevelCurve"].data.materials[0].name, "CurveMaterial")
        self.assertEqual(bpy.data.objects["Scatter"].type, 'EMPTY')
        self.assertEqual(len(bpy.data.objects["Scatter-0-0"].data.vertices), 8)

    def test_object_types_filter(self):
        def build():
            link = bpy.context.scene.collection.objects.link
            armature = bpy.data.armatures.new("Rig")
            rig = bpy.data.objects.new("Rig", armature)
            link(rig)
            bpy.context.view_layer.objects.active = rig
            bpy.ops.object.mode_set(mode='EDIT')
            bone = armature.edit_bones.new("Bone")
            bone.tail = (0, 1, 0)
            bpy.ops.object.mode_set(mode='OBJECT')
            rig.pose.bones["Bone"].location = (0, 0, 1)
            skin = self.mesh_object("Skin")
            skin.parent = rig
            skin.vertex_groups.new(name="Bone").add([0, 1, 2], 1.0, 'REPLACE')
            skin.modifiers.new(name="Armature", type='ARMATURE').object = rig
            link(bpy.data.objects.new("Light", bpy.data.lights.new("Light", 'POINT')))
            link(bpy.data.objects.new("Camera", bpy.data.cameras.new("Camera")))
            self.empty("Empty")
            curve = bpy.data.curves.new("Curve", 'CURVE')
            curve.extrude = 0.5
            spline = curve.splines.new('POLY')
            spline.points.add(1)
            link(bpy.data.objects.new("Curve", curve))
            collection = bpy.data.collections.new("Prototype")
            self.mesh_object("Proto", collection=collection)
            instancer = self.empty("Instancer")
            instancer.instance_type = 'COLLECTION'
            instancer.instance_collection = collection

        build()
        model = r'Model: \d+, "Model::([^"]*)", "(\w*)"'
        everything = {"Rig": "Null", "Bone": "LimbNode", "Skin": "Mesh", "Light": "Light", "Camera": "Camera",
                      "Empty": "Null", "Curve": "Mesh", "Instancer": "Null", "Proto-0": "Mesh"}
        cases = (
            ({'MESH', 'ARMATURE', 'LIGHT', 'CAMERA', 'EMPTY', 'OTHER'}, everything),
            # Excluded parents and instancers of exported objects are kept as transforms.
            ({'MESH'}, {"Rig": "Null", "Skin": "Mesh", "Instancer": "Null", "Proto-0": "Mesh"}),
            ({'EMPTY'}, {"Empty": "Null", "Instancer": "Null"}),
            ({'LIGHT', 'CAMERA', 'OTHER'}, {"Light": "Light", "Camera": "Camera", "Curve": "Mesh"}),
            ({'ARMATURE'}, {"Rig": "Null", "Bone": "LimbNode"}),
        )
        for object_types, expected in cases:
            with self.subTest(object_types=object_types):
                text = self.export(ascii=True, object_types=object_types)
                self.assertEqual(dict(re.findall(model, text)), expected)
                self.assertEqual('Deformer: ' in text, 'ARMATURE' in object_types and 'MESH' in object_types)

        # Without the armature, its deformation is applied to the mesh.
        for object_types, z in (({'MESH', 'ARMATURE'}, 0.0), ({'MESH'}, 1.0)):
            with self.subTest(object_types=object_types):
                bpy.ops.wm.read_factory_settings(use_empty=True)
                build()
                self.export(object_types=object_types)
                self.import_exported()
                obj = bpy.data.objects["Skin"]
                self.assertEqual([round((obj.matrix_world @ v.co).z, 4) for v in obj.data.vertices], [z] * 3)

    def test_apply_modifiers_and_linked_meshes(self):
        mesh = bpy.data.meshes.new("Mesh")
        mesh.from_pydata([(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)], [], [(0, 1, 2, 3)])
        mesh.uv_layers.new().data.foreach_set('uv', [0, 0, 1, 0, 1, 1, 0, 1])
        first = self.mesh_object("First", mesh)
        second = self.mesh_object("Second", first.data)
        second.modifiers.new("Array", 'ARRAY').count = 2
        second.location = (3, 2, 1)
        second.rotation_euler = (0.2, 0.3, 0.4)
        second.constraints.new('COPY_LOCATION').target = first
        mesh.materials.append(bpy.data.materials.new("FirstMaterial"))
        second.material_slots[0].link = 'OBJECT'
        second.material_slots[0].material = bpy.data.materials.new("SecondMaterial")
        bpy.context.view_layer.update()
        expected_matrix = second.matrix_world.copy()
        # Applying modifiers remains the default, and prevents geometry sharing here.
        text = self.export(ascii=True)
        self.assertEqual(len(re.findall(r'(?m)^\s*Geometry: \d+,', text)), 2)
        self.assertRegex(text, r'PolygonVertexIndex: \*8 \{')
        text = self.export(ascii=True, apply_modifiers=False, triangulate_meshes=True)
        self.assertEqual(len(re.findall(r'(?m)^\s*Geometry: \d+,', text)), 1)
        self.assertRegex(text, r'PolygonVertexIndex: \*6 \{')
        self.assertEqual(len(mesh.polygons), 1)
        self.assertEqual(len(second.modifiers), 1)
        self.export(apply_modifiers=False, triangulate_meshes=True)
        self.import_exported()
        self.assert_matrix_equal(bpy.data.objects['Second'].matrix_world, expected_matrix)
        for name in ('First', 'Second'):
            result = bpy.data.objects[name].data
            self.assertEqual(len(result.polygons), 2)
            self.assertEqual(len(result.vertices), 4)
            self.assertEqual(len(result.uv_layers), 1)
            self.assertEqual(bpy.data.objects[name].material_slots[0].material.name, name + 'Material')

    def test_apply_modifiers_materials(self):
        obj = self.mesh_object("Mesh")
        obj.data.materials.append(bpy.data.materials.new("OriginalMaterial"))
        generated_material = bpy.data.materials.new("GeneratedMaterial")
        group = bpy.data.node_groups.new("ReplacementMesh", 'GeometryNodeTree')
        group.interface.new_socket(name="Geometry", in_out='OUTPUT', socket_type='NodeSocketGeometry')
        cube = group.nodes.new('GeometryNodeMeshCube')
        material = group.nodes.new('GeometryNodeSetMaterial')
        material.inputs['Material'].default_value = generated_material
        output = group.nodes.new('NodeGroupOutput')
        group.links.new(cube.outputs['Mesh'], material.inputs['Geometry'])
        group.links.new(material.outputs['Geometry'], output.inputs['Geometry'])
        obj.modifiers.new("ReplacementMesh", 'NODES').node_group = group
        for apply, expected, unexpected, corners in ((True, 'GeneratedMaterial', 'OriginalMaterial', 24),
                                                     (False, 'OriginalMaterial', 'GeneratedMaterial', 3)):
            with self.subTest(apply_modifiers=apply):
                text = self.export(ascii=True, apply_modifiers=apply)
                self.assertIn('"Material::' + expected + '"', text)
                self.assertNotIn('"Material::' + unexpected + '"', text)
                self.assertRegex(text, r'PolygonVertexIndex: \*' + str(corners) + r' \{')

    def test_mesh_visibility(self):
        def build():
            self.mesh_object('ViewportHidden').hide_viewport = True
            self.mesh_object('RenderHidden').hide_render = True
            self.mesh_object('EyeHidden').hide_set(True)
            collection = bpy.data.collections.new('HiddenCollection')
            bpy.context.scene.collection.children.link(collection)
            collection.hide_render = True
            self.mesh_object('InHiddenCollection', collection=collection)

        # Hidden objects are exported by default, with visibility of the evaluation mode.
        for mode, hidden in (('VIEWPORT', {'ViewportHidden', 'EyeHidden'}),
                             ('RENDER', {'RenderHidden', 'InHiddenCollection'})):
            with self.subTest(evaluation_mode=mode):
                bpy.ops.wm.read_factory_settings(use_empty=True)
                build()
                self.export(evaluation_mode=mode)
                self.import_exported()
                names = {'ViewportHidden', 'RenderHidden', 'EyeHidden', 'InHiddenCollection'}
                self.assertEqual({name for name in names if bpy.data.objects[name].hide_viewport},
                                 hidden)
                self.assertEqual(len(bpy.data.objects['ViewportHidden'].data.polygons), 1)

    def test_visible_child_keeps_hidden_parent(self):
        parent = self.mesh_object("Parent")
        parent.hide_render = True
        child = self.mesh_object("Child")
        child.parent = parent
        self.assertEqual(
            bpy.ops.wm.fbx_export(filepath=str(self.filepath), visible_objects_only=True,
                                  evaluation_mode='RENDER', ascii_format=True),
            {'FINISHED'},
        )
        self.import_exported()
        self.assertEqual(bpy.data.objects["Parent"].type, 'EMPTY')
        self.assertEqual(bpy.data.objects["Child"].parent.name, "Parent")

    def test_mesh_edges_and_smoothing(self):
        mesh = bpy.data.meshes.new("Mesh")
        mesh.from_pydata([(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)], [],
                         [(0, 1, 2), (0, 2, 3)])
        self.mesh_object("Mesh", mesh)
        for face in mesh.polygons:
            face.use_smooth = True
        mesh.edges[next(edge.index for edge in mesh.edges if set(edge.vertices) == {0, 2})].use_edge_sharp = True
        for mode, mapping in [('NORMALS', None), ('FACE', 'ByPolygon'),
                              ('EDGE', 'ByEdge'), ('SMOOTH_GROUP', 'ByPolygon')]:
            with self.subTest(smoothing=mode):
                text = self.export(ascii=True, smoothing=mode)
                edges = re.search(r'Edges: \*5 \{\s*a: ([^}]+)', text)
                self.assertIsNotNone(edges)
                corners = [int(value) for value in edges[1].strip().split(',')]
                loop_vertices = [loop.vertex_index for loop in mesh.loops]
                edge_vertices = [tuple(sorted((loop_vertices[corner],
                                              loop_vertices[(corner // 3) * 3 + (corner + 1) % 3])))
                                 for corner in corners]
                self.assertEqual(len(set(edge_vertices)), 5)
                if mode == 'NORMALS':
                    self.assertNotIn('LayerElementSmoothing:', text)
                    continue
                self.assertIn('MappingInformationType: "' + mapping + '"', text)
                values = [
                    int(value) for value in re.search(
                        r'Smoothing: \*\d+ \{\s*a: ([^}]+)',
                        text)[1].strip().split(',')]
                if mode == 'FACE':
                    self.assertEqual(values, [1, 1])
                elif mode == 'EDGE':
                    self.assertEqual(values, [0 if edge == (0, 2) else 1 for edge in edge_vertices])
                else:
                    self.assertEqual(values[0] & values[1], 0)
                    self.assertTrue(all(value > 0 for value in values))

    def test_indexed_normals(self):
        mesh = bpy.data.meshes.new("Mesh")
        mesh.from_pydata([(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)], [],
                         [(0, 1, 2), (0, 2, 3)])
        self.mesh_object("Mesh", mesh)
        text = self.export(ascii=True)
        self.assertIn('MappingInformationType: "ByPolygonVertex"', text)
        self.assertRegex(text, r'Normals: \*3 \{')
        self.assertRegex(text, r'NormalsIndex: \*6 \{\s*a: 0,0,0,0,0,0\s*\}')
        self.assertNotIn('MappingInformationType: "ByPolygon"', text)
        for face in mesh.polygons:
            face.use_smooth = True
        text = self.export(ascii=True)
        self.assertIn('MappingInformationType: "ByVertice"', text)
        self.assertRegex(text, r'Normals: \*12 \{')
        self.assertRegex(text, r'NormalsIndex: \*4 \{\s*a: 0,1,2,3\s*\}')

    def test_uv_names_and_indices(self):
        mesh = bpy.data.meshes.new("Mesh")
        mesh.from_pydata([(0, 0, 0), (1, 0, 0), (0, 1, 0),
                          (2, 0, 0), (3, 0, 0), (2, 1, 0)], [], [(0, 1, 2), (3, 4, 5)])
        self.mesh_object("Mesh", mesh)
        for name in ('UVMap', 'Detail UV'):
            uv = mesh.uv_layers.new(name=name)
            uv.data.foreach_set('uv', [0, 0, 1, 0, 0, 1] * 2)
        text = self.export(ascii=True)
        for name in ('UVMap', 'Detail UV'):
            self.assertIn('Name: "' + name + '"', text)
        # Overlapping islands on distinct vertices must keep separate indices (#57308).
        indices = re.findall(r'UVIndex: \*6 \{\s*a: ([^}]+)', text)
        self.assertEqual(len(indices), 2)
        for data in indices:
            self.assertEqual(len(set(int(value) for value in data.strip().split(','))), 6)
        self.import_exported()
        self.assertEqual(list(bpy.data.objects['Mesh'].data.uv_layers.keys()), ['UVMap', 'Detail UV'])

    def test_material_indices(self):
        mesh = bpy.data.meshes.new("Mesh")
        mesh.from_pydata([(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)], [],
                         [(0, 1, 2), (0, 2, 3)])
        self.mesh_object("Mesh", mesh)
        for name in ('First', 'Second'):
            mesh.materials.append(bpy.data.materials.new(name))
        material = mesh.attributes.new('material_index', 'INT', 'FACE')
        for indices, expected in [([1, 1], [1]), ([0, 1], [0, 1]), ([-1, 5], [0])]:
            with self.subTest(indices=indices):
                material.data.foreach_set('value', indices)
                text = self.export(ascii=True)
                values = re.search(r'Materials: \*\d+ \{\s*a: ([^}]+)', text)
                self.assertIsNotNone(values)
                self.assertEqual([int(value) for value in values[1].strip().split(',')], expected)
                self.assertIn('MappingInformationType: "' +
                              ('AllSame' if len(expected) == 1 else 'ByPolygon') + '"', text)
        mesh.materials.pop(index=1)
        text = self.export(ascii=True)
        self.assertRegex(text, r'Materials: \*1 \{\s*a: 0\s*\}')

    def test_tangent_space(self):
        obj = self.mesh_object("Mesh")
        for name, coordinates in [('UVMap', [0, 0, 1, 0, 0, 1]),
                                  ('Mirrored', [0, 0, -1, 0, 0, 1])]:
            obj.data.uv_layers.new(name=name).data.foreach_set('uv', coordinates)
        self.assertNotIn('LayerElementTangent:', self.export(ascii=True))
        text = self.export(ascii=True, export_tangents=True, triangulate_meshes=True)
        tangents = re.findall(r'(?s)Tangents: \*9 \{\s*a: ([^}]+)', text)
        binormals = re.findall(r'(?s)Binormals: \*9 \{\s*a: ([^}]+)', text)
        self.assertEqual(len(tangents), 2)
        self.assertEqual(len(binormals), 2)
        for data, sign in zip(tangents, (1, -1)):
            self.assertEqual([float(value) for value in data.strip().split(',')], [sign, 0, 0] * 3)
        for data in binormals:
            self.assertEqual([float(value) for value in data.strip().split(',')], [0, 1, 0] * 3)
        # Requesting tangent space on a mesh without UVs must still export the mesh.
        for uv in list(obj.data.uv_layers):
            obj.data.uv_layers.remove(uv)
        self.assertNotIn('LayerElementTangent:', self.export(ascii=True, export_tangents=True))

    def test_loose_edges_with_faces(self):
        mesh = bpy.data.meshes.new("Mesh")
        mesh.from_pydata([(0, 0, 0), (1, 0, 0), (0, 1, 0), (2, 1, 0), (3, 1, 0)],
                         [(2, 3), (3, 4)], [(0, 1, 2)])
        self.mesh_object("Mesh", mesh)
        mesh.uv_layers.new().data.foreach_set('uv', [0, 0, 1, 0, 0, 1])
        mesh.color_attributes.new(name="Color", type='FLOAT_COLOR', domain='CORNER')
        for name in ('First', 'Second'):
            mesh.materials.append(bpy.data.materials.new(name))
        mesh.polygons[0].material_index = 1
        self.assertRegex(self.export(ascii=True), r'PolygonVertexIndex: \*3 \{')
        for mode in ('NORMALS', 'FACE', 'EDGE', 'SMOOTH_GROUP'):
            with self.subTest(smoothing=mode):
                text = self.export(ascii=True, export_loose_edges=True,
                                   export_tangents=True, export_colors='LINEAR', smoothing=mode)
                self.assertRegex(text, r'PolygonVertexIndex: \*7 \{\s*a: 0,1,-3,2,-4,3,-5\s*\}')
                self.assertRegex(text, r'Edges: \*5 \{\s*a: 0,1,2,3,5\s*\}')
                self.assertRegex(text, r'NormalsIndex: \*7 \{')
                self.assertRegex(text, r'UVIndex: \*7 \{')
                self.assertRegex(text, r'ColorIndex: \*7 \{\s*a: 0,0,0,1,1,1,1\s*\}')
                self.assertRegex(text, r'Colors: \*8 \{\s*a: 1,1,1,1,0,0,0,0\s*\}')
                for attribute in ('Tangents', 'Binormals'):
                    values = re.search(attribute + r': \*21 \{\s*a: ([^}]+)', text)
                    self.assertIsNotNone(values)
                    self.assertEqual([float(v) for v in values[1].strip().split(',')][-12:], [0] * 12)
                self.assertRegex(text, r'Materials: \*3 \{\s*a: 1,0,0\s*\}')
                if mode != 'NORMALS':
                    values = re.search(r'Smoothing: \*\d+ \{\s*a: ([^}]+)', text)
                    self.assertEqual([int(v) for v in values[1].strip().split(',')][-2:], [0, 0])
        self.assertEqual(len(mesh.loops), 3)
        self.assertEqual(len(mesh.polygons), 1)
        # The binary writer and importer must also preserve loose edges.
        self.export(export_loose_edges=True)
        self.import_exported()
        result = bpy.data.objects['Mesh'].data
        self.assertEqual(len(result.polygons), 1)
        self.assertEqual({tuple(sorted(edge.vertices)) for edge in result.edges},
                         {(0, 1), (1, 2), (0, 2), (2, 3), (3, 4)})

    def test_wire_mesh(self):
        mesh = bpy.data.meshes.new("Wire")
        mesh.from_pydata([(0, 0, 0), (1, 0, 0), (2, 0, 0)], [(0, 1), (1, 2)], [])
        self.mesh_object("Wire", mesh)
        mesh.uv_layers.new()
        colors = mesh.color_attributes.new(name="Color", type='FLOAT_COLOR', domain='POINT')
        colors.data.foreach_set('color', [1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1])
        for mode in ('NORMALS', 'FACE', 'EDGE', 'SMOOTH_GROUP'):
            with self.subTest(smoothing=mode):
                text = self.export(ascii=True, export_loose_edges=True, export_tangents=True,
                                   export_colors='LINEAR', smoothing=mode, triangulate_meshes=True)
                self.assertRegex(text, r'PolygonVertexIndex: \*4 \{\s*a: 0,-2,1,-3\s*\}')
                self.assertRegex(text, r'Edges: \*2 \{\s*a: 0,2\s*\}')
                self.assertRegex(text, r'UVIndex: \*4 \{')
                self.assertRegex(text, r'Colors: \*12 \{\s*a: 1,0,0,1,0,1,0,1,0,0,1,1\s*\}')
                self.assertRegex(text, r'ColorIndex: \*4 \{\s*a: 0,1,1,2\s*\}')
                self.assertNotIn('LayerElementTangent:', text)
        self.export(export_loose_edges=True)
        self.import_exported()
        result = bpy.data.objects['Wire'].data
        self.assertEqual(len(result.polygons), 0)
        self.assertEqual({tuple(sorted(edge.vertices)) for edge in result.edges}, {(0, 1), (1, 2)})

    def test_static_shape_keys(self):
        mesh = bpy.data.meshes.new('Mesh')
        mesh.from_pydata([(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)], [], [(0, 1, 2, 3)])
        obj = self.mesh_object('Mesh', mesh)
        self.mesh_object('Linked', mesh).location.x = 2
        obj.shape_key_add(name='Basis')
        lift = obj.shape_key_add(name='Lift')
        lift.data[1].co.z = 1
        lift.value = 0.5
        masked = obj.shape_key_add(name='Masked', from_mix=False)
        masked.relative_key = lift
        masked.data[1].co.z = 3
        masked.value = 0.25
        group = obj.vertex_groups.new(name='Mask')
        group.add([1], 0.4, 'REPLACE')
        masked.vertex_group = group.name
        obj.shape_key_add(name='Empty', from_mix=False)
        muted = obj.shape_key_add(name='Muted', from_mix=False)
        muted.data[1].co.z = 4
        muted.value = 0.8
        muted.mute = True
        modifier = obj.modifiers.new('Array', 'ARRAY')
        modifier.count = 2
        modifier.show_render = False

        text = self.export(ascii=True)
        self.assertRegex(text, r'Vertices: \*24 \{')
        # Only the linked object keeps its channels when the Array modifier runs.
        self.assertEqual(len(re.findall(r'(?m)^\s*Deformer: \d+, [^\n]*"BlendShapeChannel"', text)), 4)
        text = self.export(ascii=True, triangulate_meshes=True, evaluation_mode='RENDER')
        self.assertEqual(len(re.findall(r'(?m)^\s*Pose: \d+, [^\n]*"BindPose"', text)), 2)
        self.export(triangulate_meshes=True, evaluation_mode='RENDER')
        self.import_exported()

        obj = bpy.data.objects['Mesh']
        mesh = obj.data
        self.assertEqual(mesh, bpy.data.objects['Linked'].data)
        self.assertEqual(len(mesh.polygons), 2)
        self.assertEqual(mesh.vertices[1].co.z, 0)
        keys = mesh.shape_keys.key_blocks
        self.assertEqual(list(keys.keys()), ['Basis', 'Lift', 'Masked', 'Empty', 'Muted'])
        self.assertEqual(keys['Lift'].data[1].co.z, 1)
        self.assertEqual(keys['Lift'].value, 0.5)
        self.assertEqual(keys['Masked'].data[1].co.z, 2)
        self.assertEqual(keys['Masked'].value, 0.25)
        self.assertAlmostEqual(obj.vertex_groups[keys['Masked'].vertex_group].weight(1), 0.4)
        self.assertEqual(keys['Empty'].data[1].co.z, 0)
        self.assertEqual(keys['Muted'].value, 0)
        evaluated = obj.evaluated_get(bpy.context.evaluated_depsgraph_get())
        self.assertAlmostEqual(evaluated.data.vertices[1].co.z, 0.7)

    def test_baked_shape_key_animation(self):
        relative = self.mesh_object('Relative')
        relative.shape_key_add(name='Basis')
        lift = relative.shape_key_add(name='Lift', from_mix=False)
        lift.data[1].co.z = 2
        lift.slider_min = -1
        lift.value = -0.25
        lift.keyframe_insert(data_path='value', frame=1)
        lift.value = 0.75
        lift.keyframe_insert(data_path='value', frame=5)
        self.mesh_object('Linked', relative.data)

        absolute = self.mesh_object('Absolute')
        absolute.shape_key_add(name='Basis')
        keys = absolute.data.shape_keys
        keys.use_relative = False
        first = absolute.shape_key_add(name='First', from_mix=False)
        first.data[1].co.z = 2
        second = absolute.shape_key_add(name='Second', from_mix=False)
        second.data[1].co.y = 2
        for block in keys.key_blocks:
            block.interpolation = 'KEY_LINEAR'
        keys.eval_time = 0
        keys.keyframe_insert(data_path='eval_time', frame=1)
        keys.eval_time = second.frame
        keys.keyframe_insert(data_path='eval_time', frame=5)

        scene = bpy.context.scene
        scene.frame_start, scene.frame_end = 1, 5
        expected = {}
        for frame in range(1, 6):
            scene.frame_set(frame)
            depsgraph = bpy.context.evaluated_depsgraph_get()
            expected[frame] = (
                lift.value,
                tuple(relative.evaluated_get(depsgraph).data.vertices[1].co),
                tuple(absolute.evaluated_get(depsgraph).data.vertices[1].co),
            )
        self.assertAlmostEqual(expected[1][0], -0.25)
        self.assertAlmostEqual(expected[1][1][2], -0.5)

        scene.frame_set(3)
        self.export()
        self.assertEqual(scene.frame_current, 3)
        self.import_exported(anim_offset=0)
        relative = bpy.data.objects['Relative']
        absolute = bpy.data.objects['Absolute']
        self.assertEqual(relative.data, bpy.data.objects['Linked'].data)
        for frame, (lift_weight, relative_co, absolute_co) in expected.items():
            with self.subTest(frame=frame):
                bpy.context.scene.frame_set(frame)
                depsgraph = bpy.context.evaluated_depsgraph_get()
                self.assertAlmostEqual(relative.data.shape_keys.key_blocks['Lift'].value, lift_weight)
                blocks = absolute.data.shape_keys.key_blocks
                self.assertAlmostEqual(blocks['First'].value, absolute_co[2] / 2)
                self.assertAlmostEqual(blocks['Second'].value, absolute_co[1] / 2)
                for obj, expected_co in ((relative, relative_co), (absolute, absolute_co)):
                    actual_co = obj.evaluated_get(depsgraph).data.vertices[1].co
                    for actual, coordinate in zip(actual_co, expected_co):
                        self.assertAlmostEqual(actual, coordinate, places=6)

    def test_static_absolute_shape_keys(self):
        obj = self.mesh_object('Mesh')
        obj.shape_key_add(name='Basis')
        obj.data.shape_keys.use_relative = False
        first = obj.shape_key_add(name='First', from_mix=False)
        first.data[1].co.z = 2
        second = obj.shape_key_add(name='Second', from_mix=False)
        second.data[1].co.y = 2
        obj.data.shape_keys.eval_time = (first.frame + second.frame) / 2
        evaluated = obj.evaluated_get(bpy.context.evaluated_depsgraph_get())
        expected = tuple(evaluated.data.vertices[1].co)
        self.assertGreater(expected[1], 0)
        self.assertGreater(expected[2], 0)

        self.export(apply_modifiers=False)
        self.import_exported()
        obj = bpy.data.objects['Mesh']
        self.assertEqual(list(obj.data.shape_keys.key_blocks.keys()), ['Basis', 'First', 'Second'])
        evaluated = obj.evaluated_get(bpy.context.evaluated_depsgraph_get())
        for actual, coordinate in zip(evaluated.data.vertices[1].co, expected):
            self.assertAlmostEqual(actual, coordinate)

    def test_render_hidden_meshes(self):
        scene = bpy.context.scene
        hidden = bpy.data.collections.new('Hidden')
        scene.collection.children.link(hidden)
        hidden.hide_render = True
        self.mesh_object('Widget', collection=hidden)
        modified = self.mesh_object('Modified', collection=hidden)
        modified.modifiers.new('Array', 'ARRAY').count = 2
        self.mesh_object('Visible')

        self.export(evaluation_mode='RENDER')
        self.import_exported()
        for name, vertices in (('Widget', 3), ('Modified', 6), ('Visible', 3)):
            with self.subTest(name=name):
                self.assertEqual(len(bpy.data.objects[name].data.vertices), vertices)

    def test_triangulation(self):
        mesh = bpy.data.meshes.new("Mesh")
        mesh.from_pydata([(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0),
                          (3, 0, 0), (3, 2, 0), (2, 1, 0), (4, 2, 0)],
                         [(5, 7)], [(0, 1, 2, 3), (1, 4, 5, 6, 2)])
        self.mesh_object("Mesh", mesh)
        self.mesh_object("Linked", mesh).location.x = 5
        for name in ('First', 'Second'):
            mesh.materials.append(bpy.data.materials.new(name))
        mesh.polygons[1].material_index = 1
        uv = mesh.uv_layers.new(name="UVMap")
        color = mesh.color_attributes.new(name="Color", type='FLOAT_COLOR', domain='CORNER')
        normals = []
        expected = {}
        for face in mesh.polygons:
            face.use_smooth = True
            normal = (0, 0.6, 0.8) if face.index == 0 else (0.6, 0, 0.8)
            for corner in face.loop_indices:
                uv.data[corner].uv = (corner / 10, 0.25)
                color.data[corner].color = (corner / 10, 0.25, 0.5, 1)
                normals.append(normal)
                expected[(face.material_index, mesh.loops[corner].vertex_index)] = (
                    tuple(uv.data[corner].uv), tuple(color.data[corner].color), normal)
        mesh.normals_split_custom_set(normals)
        self.assertRegex(self.export(ascii=True), r'PolygonVertexIndex: \*9 \{')
        text = self.export(ascii=True, triangulate_meshes=True, export_loose_edges=True,
                           export_tangents=True)
        self.assertEqual(len(re.findall(r'(?m)^\s*Geometry: \d+,', text)), 1)
        self.assertRegex(text, r'PolygonVertexIndex: \*17 \{')
        self.assertRegex(text, r'UVIndex: \*17 \{')
        self.assertRegex(text, r'NormalsIndex: \*17 \{')
        self.assertRegex(text, r'Tangents: \*51 \{')
        self.assertRegex(text, r'Materials: \*6 \{')
        # Preparing export geometry must not modify the shared source mesh.
        self.assertEqual([len(face.vertices) for face in mesh.polygons], [4, 5])
        self.assertEqual(len(mesh.loops), 9)
        self.export(triangulate_meshes=True, export_loose_edges=True, export_colors='LINEAR')
        self.import_exported(import_colors='LINEAR')
        result = bpy.data.objects['Mesh'].data
        self.assertEqual(len(result.polygons), 5)
        self.assertEqual(sorted(face.material_index for face in result.polygons), [0, 0, 1, 1, 1])
        self.assertIn((5, 7), {tuple(sorted(edge.vertices)) for edge in result.edges})
        for face in result.polygons:
            self.assertEqual(len(face.vertices), 3)
            for corner in face.loop_indices:
                uv, color, normal = expected[(face.material_index, result.loops[corner].vertex_index)]
                # Custom normals use a quantized representation in Blender meshes.
                for actual, reference, places in ((result.uv_layers['UVMap'].data[corner].uv, uv, 5),
                                                  (result.color_attributes['Color'].data[corner].color, color, 5),
                                                  (result.corner_normals[corner].vector, normal, 3)):
                    for a, b in zip(actual, reference):
                        self.assertAlmostEqual(a, b, places=places)

    def test_cameras(self):
        for name, projection in [('Perspective', 'PERSP'), ('Orthographic', 'ORTHO')]:
            camera = bpy.data.cameras.new(name + 'Data')
            obj = bpy.data.objects.new(name, camera)
            bpy.context.scene.collection.objects.link(obj)
            camera.type = projection
            camera.lens = 73
            camera.sensor_width = 32
            camera.sensor_height = 18
            camera.shift_x = 0.125
            camera.shift_y = -0.25
            camera.clip_start = 0.25
            camera.clip_end = 750
            camera.ortho_scale = 8
            camera.dof.use_dof = True
            camera.dof.focus_distance = 12
        render = bpy.context.scene.render
        render.resolution_x, render.resolution_y = 2048, 858
        render.pixel_aspect_x, render.pixel_aspect_y = 1.5, 1
        text = self.export(ascii=True)
        self.assertRegex(text, r'P: "AspectWidth",[^\n]*,2048\s')
        self.assertRegex(text, r'P: "PixelAspectRatio",[^\n]*,1.5\s')
        self.export()
        self.import_exported()
        for name, projection in [('Perspective', 'PERSP'), ('Orthographic', 'ORTHO')]:
            camera = bpy.data.objects[name].data
            self.assertEqual(camera.type, projection)
            for prop, expected in [('lens', 73), ('sensor_width', 32), ('sensor_height', 18),
                                   ('shift_x', 0.125), ('shift_y', -0.25), ('clip_start', 0.25),
                                   ('clip_end', 750), ('ortho_scale', 8)]:
                self.assertAlmostEqual(getattr(camera, prop), expected, places=4)
            self.assertTrue(camera.dof.use_dof)
            self.assertAlmostEqual(camera.dof.focus_distance, 12, places=4)

    def test_baked_camera_animation(self):
        camera = bpy.data.cameras.new('Camera')
        obj = bpy.data.objects.new('Camera', camera)
        scene = bpy.context.scene
        scene.collection.objects.link(obj)
        scene.frame_start, scene.frame_end = 1, 5
        scene.unit_settings.scale_length = 0.25
        camera.dof.use_dof = True
        for frame, lens, focus_distance in ((1, 35, 8), (5, 70, 20)):
            camera.lens = lens
            camera.dof.focus_distance = focus_distance
            camera.keyframe_insert(data_path='lens', frame=frame)
            camera.keyframe_insert(data_path='dof.focus_distance', frame=frame)

        expected = {}
        for frame in range(1, 6):
            scene.frame_set(frame)
            expected[frame] = (camera.lens, camera.dof.focus_distance * scene.unit_settings.scale_length)

        scene.frame_set(3)
        self.export()
        self.import_exported(anim_offset=0)
        camera = bpy.data.objects['Camera'].data
        for frame, (lens, focus_distance) in expected.items():
            with self.subTest(frame=frame):
                bpy.context.scene.frame_set(frame)
                self.assertAlmostEqual(camera.lens, lens, places=4)
                self.assertAlmostEqual(camera.dof.focus_distance, focus_distance, places=4)

    def test_camera_light_hierarchy_and_instances(self):
        parent = self.empty('Parent')
        parent.location = (1, 2, 3)
        parent.rotation_euler = (0.2, 0.3, 0.4)
        parent.scale = (2, 2, 2)
        camera = bpy.data.cameras.new('SharedCamera')
        light = bpy.data.lights.new('SharedLight', 'SPOT')
        objects = [parent]
        for name, data in [('Camera', camera), ('CameraCopy', camera),
                           ('Light', light), ('LightCopy', light)]:
            obj = bpy.data.objects.new(name, data)
            bpy.context.scene.collection.objects.link(obj)
            obj.parent = parent
            obj.location = (len(objects), -2, 1)
            obj.rotation_euler = (0.3, -0.4, 0.5)
            obj.scale = (1, 2, 3)
            objects.append(obj)
        # Children must not inherit the FBX camera/light axis correction.
        child = self.mesh_object('CameraChild')
        child.parent = objects[1]
        child.location = (1, 2, 3)
        objects.append(child)
        child = self.empty('LightChild')
        child.parent = objects[3]
        child.location = (-1, 2, 3)
        objects.append(child)
        bpy.context.view_layer.update()
        expected = {obj.name: (obj.type, obj.parent.name if obj.parent else None,
                               obj.matrix_world.copy()) for obj in objects}
        self.export()
        self.import_exported()
        self.assertEqual(set(bpy.data.objects.keys()), set(expected))
        for name, (kind, parent_name, matrix) in expected.items():
            obj = bpy.data.objects[name]
            self.assertEqual(obj.type, kind)
            self.assertEqual(obj.parent.name if obj.parent else None, parent_name)
            with self.subTest(object=name):
                self.assert_matrix_equal(obj.matrix_world, matrix)

    def test_camera_focus_target_and_units(self):
        bpy.context.scene.unit_settings.scale_length = 0.01
        camera = bpy.data.cameras.new('Camera')
        obj = bpy.data.objects.new('Camera', camera)
        bpy.context.scene.collection.objects.link(obj)
        target = self.empty('Focus')
        target.location.z = -500
        camera.dof.use_dof = True
        camera.dof.focus_object = target
        camera.clip_start = 1
        camera.clip_end = 10000
        self.export()
        self.import_exported()
        camera = bpy.data.objects['Camera'].data
        self.assertAlmostEqual(camera.dof.focus_distance, 5, places=4)
        self.assertAlmostEqual(camera.clip_start, 0.01, places=4)
        self.assertAlmostEqual(camera.clip_end, 100, places=4)

    def test_lights(self):
        expected_colors = {}
        for index, kind in enumerate(('POINT', 'SUN', 'SPOT', 'AREA')):
            light = bpy.data.lights.new(kind, kind)
            obj = bpy.data.objects.new(kind, light)
            bpy.context.scene.collection.objects.link(obj)
            light.color = (0.2, 0.4, 0.8)
            light.energy = 123
            light.exposure = 2
            light.use_shadow = False
            light.use_temperature = index % 2 == 0
            light.temperature = 3200
            expected_colors[kind] = tuple(a * b for a, b in zip(light.color, light.temperature_color))
            if kind == 'SPOT':
                light.spot_size = 1.1
                light.spot_blend = 0.35
        text = self.export(ascii=True)
        self.assertRegex(text, r'P: "LightType",[^\n]*,3\s')
        self.export()
        self.import_exported()
        for kind, expected_color in expected_colors.items():
            light = bpy.data.objects[kind].data
            # Area type is exported, but the current importer falls back to a point light.
            self.assertEqual(light.type, kind if kind != 'AREA' else 'POINT')
            self.assertAlmostEqual(light.energy, 123, places=4)
            self.assertAlmostEqual(light.exposure, 2, places=4)
            self.assertFalse(light.use_shadow)
            for actual, expected in zip(light.color, expected_color):
                self.assertAlmostEqual(actual, expected, places=4)
            if kind == 'SPOT':
                self.assertAlmostEqual(light.spot_size, 1.1, places=4)
                self.assertAlmostEqual(light.spot_blend, 0.35, places=4)

    def test_custom_properties(self):
        material, _ = self.material_object('Mesh')
        mesh_obj = bpy.data.objects['Mesh']
        mesh_obj.modifiers.new('Array', 'ARRAY').count = 2
        empty = self.empty('Empty')
        camera = bpy.data.cameras.new('CameraData')
        light = bpy.data.lights.new('LightData', 'POINT')
        for name, data in [('Camera', camera), ('Light', light)]:
            bpy.context.scene.collection.objects.link(bpy.data.objects.new(name, data))
        for owner in (mesh_obj, mesh_obj.data, empty, material, camera, light):
            owner['label'] = owner.name
        mesh_obj.location.x = 3
        mesh_obj['Lcl Translation'] = 'collision'
        mesh_obj['integer'] = -42
        mesh_obj['boolean'] = True
        mesh_obj['number'] = 1.25
        mesh_obj['vector'] = [1.25, 2.5, 3.75]
        mesh_obj['list'] = [1, 2]
        mesh_obj['group'] = {'enabled': [True, False]}
        mesh_obj['bytes'] = b'\x00\xff'

        default_filepath = self.filepath
        self.export()
        self.filepath = default_filepath.with_stem('no_custom_properties')
        self.export(export_custom_properties=False)

        for enabled, filepath in [(True, default_filepath), (False, self.filepath)]:
            with self.subTest(export_custom_properties=enabled):
                self.filepath = filepath
                self.import_exported()
                mesh_obj = bpy.data.objects['Mesh']
                owners = (mesh_obj, mesh_obj.data, bpy.data.objects['Empty'],
                          mesh_obj.data.materials[0], bpy.data.objects['Camera'].data,
                          bpy.data.objects['Light'].data)
                for owner, label in zip(owners, ('Mesh', 'MeshMesh', 'Empty', 'MeshMaterial',
                                                 'CameraData', 'LightData')):
                    self.assertEqual(owner.get('label'), label if enabled else None)
                self.assertEqual(mesh_obj.location.x, 3)
                self.assertNotIn('Lcl Translation', mesh_obj.keys())
                if enabled:
                    self.assertEqual(mesh_obj['integer'], -42)
                    self.assertIs(type(mesh_obj['boolean']), int)
                    self.assertEqual(mesh_obj['boolean'], 1)
                    self.assertEqual(mesh_obj['number'], 1.25)
                    self.assertEqual(mesh_obj['vector'].to_list(), [1.25, 2.5, 3.75])
                    self.assertEqual(mesh_obj['list'], '[1, 2]')
                    self.assertEqual(mesh_obj['group'], '{"enabled": [True, False]}')
                    self.assertEqual(mesh_obj['bytes'], r"b'\x00\xff'")

    def test_material_values(self):
        _, shader = self.material_object('Mesh')
        values = {'Base Color': (0.2, 0.4, 0.6, 1), 'Roughness': 0.3, 'Metallic': 0.75,
                  'Specular IOR Level': 0.7, 'Alpha': 0.4,
                  'Emission Color': (0.6, 0.3, 0.1, 1), 'Emission Strength': 2.5}
        for name, value in values.items():
            shader.inputs[name].default_value = value
        text = self.export(ascii=True)
        specular = re.search(r'P: "SpecularFactor",[^\n]*,([0-9.eE+-]+)\s', text.split('Objects:', 1)[1])
        self.assertIsNotNone(specular)
        self.assertAlmostEqual(float(specular[1]), 0.35, places=4)
        self.export()
        self.import_exported()
        material = bpy.data.objects['Mesh'].data.materials[0]
        shader = next(node for node in material.node_tree.nodes if node.type == 'BSDF_PRINCIPLED')
        for name, expected in values.items():
            actual = shader.inputs[name].default_value
            if isinstance(expected, tuple):
                for a, b in zip(actual, expected):
                    self.assertAlmostEqual(a, b, places=4)
            else:
                self.assertAlmostEqual(actual, expected, places=4)

    def test_material_fallback(self):
        material, shader = self.material_object('Mesh')
        material.diffuse_color = (0.15, 0.3, 0.45, 1)
        material.roughness = 0.6
        material.metallic = 0.2
        material.specular_intensity = 0.4
        # An unconnected Principled node must not replace the unsupported output shader.
        shader.inputs['Base Color'].default_value = (1, 0, 0, 1)
        tree = material.node_tree
        output = next(node for node in tree.nodes if node.type == 'OUTPUT_MATERIAL')
        diffuse = tree.nodes.new('ShaderNodeBsdfDiffuse')
        tree.links.new(diffuse.outputs[0], output.inputs['Surface'])
        self.export()
        self.import_exported()
        shader = next(node for node in bpy.data.objects['Mesh'].data.materials[0].node_tree.nodes
                      if node.type == 'BSDF_PRINCIPLED')
        for a, b in zip(shader.inputs['Base Color'].default_value[:3], (0.15, 0.3, 0.45)):
            self.assertAlmostEqual(a, b, places=4)
        self.assertAlmostEqual(shader.inputs['Roughness'].default_value, 0.6, places=4)
        self.assertAlmostEqual(shader.inputs['Metallic'].default_value, 0.2, places=4)
        self.assertAlmostEqual(shader.inputs['Specular IOR Level'].default_value, 0.4, places=4)

    def test_material_textures(self):
        material, shader = self.material_object('Mesh')
        tree = material.node_tree
        image = self.texture_image('SharedImage')
        image['image_label'] = 'Shared texture'
        texture = tree.nodes.new('ShaderNodeTexImage')
        texture.image = image
        texture.extension = 'EXTEND'
        uv = tree.nodes.new('ShaderNodeUVMap')
        uv.uv_map = 'Detail UV'
        mapping = tree.nodes.new('ShaderNodeMapping')
        mapping.vector_type = 'TEXTURE'
        transform = {'Location': (0.2, 0.3, 0), 'Rotation': (0, 0, 0.4), 'Scale': (2, 3, 1)}
        for name, value in transform.items():
            mapping.inputs[name].default_value = value
        tree.links.new(uv.outputs['UV'], mapping.inputs['Vector'])
        tree.links.new(mapping.outputs['Vector'], texture.inputs['Vector'])
        sockets = ('Base Color', 'Roughness', 'Metallic', 'Specular IOR Level', 'Alpha',
                   'Emission Color', 'Emission Strength')
        for name in sockets:
            tree.links.new(texture.outputs['Color'], shader.inputs[name])
        normal = tree.nodes.new('ShaderNodeNormalMap')
        normal.inputs['Strength'].default_value = 2
        tree.links.new(texture.outputs['Color'], normal.inputs['Color'])
        tree.links.new(normal.outputs['Normal'], shader.inputs['Normal'])
        text = self.export(ascii=True, texture_mode='RELATIVE')
        self.assertEqual(len(re.findall(r'(?m)^\s*Video: \d+,', text)), 1)
        self.assertIn('P: "image_label", "KString", "", "A+U", "Shared texture"', text)
        self.assertEqual(len(re.findall(r'(?m)^\s*Texture: \d+,', text)), 8)
        self.assertIn('"Detail UV"', text)
        self.assertIn('RelativeFilename: "source/SharedImage.png"', text)
        self.assertRegex(text, r'C: "OP",\s*\d+,\s*\d+,\s*"SpecularFactor"')
        self.export(texture_mode='RELATIVE')
        self.import_exported()
        tree = bpy.data.objects['Mesh'].data.materials[0].node_tree
        shader = next(node for node in tree.nodes if node.type == 'BSDF_PRINCIPLED')
        for name in sockets:
            self.assertTrue(shader.inputs[name].is_linked, name)
            self.assertEqual(shader.inputs[name].links[0].from_node.type, 'TEX_IMAGE')
        normal = shader.inputs['Normal'].links[0].from_node
        self.assertEqual(normal.type, 'NORMAL_MAP')
        self.assertAlmostEqual(normal.inputs['Strength'].default_value, 2, places=4)
        images = [node for node in tree.nodes if node.type == 'TEX_IMAGE']
        self.assertEqual(len(images), 8)
        for node in images:
            self.assertEqual(pathlib.Path(bpy.path.abspath(node.image.filepath)).resolve(),
                             (pathlib.Path(self.tempdir.name) / 'source/SharedImage.png').resolve())
            self.assertEqual(node.extension, 'EXTEND')
            mapping = node.inputs['Vector'].links[0].from_node
            self.assertEqual(mapping.vector_type, 'TEXTURE')
            for name, expected in transform.items():
                for a, b in zip(mapping.inputs[name].default_value, expected):
                    self.assertAlmostEqual(a, b, places=4)

    def test_texture_paths_and_copy(self):
        self.filepath = pathlib.Path(self.tempdir.name) / 'export' / 'scene.fbx'
        self.filepath.parent.mkdir()
        material, shader = self.material_object('Mesh')
        image = self.texture_image('Image')
        texture = material.node_tree.nodes.new('ShaderNodeTexImage')
        texture.image = image
        material.node_tree.links.new(texture.outputs['Color'], shader.inputs['Base Color'])
        text = self.export(ascii=True)
        self.assertIn('RelativeFilename: "../source/Image.png"', text)
        for mode, expected in [('RELATIVE', '../source/Image.png'), ('ABSOLUTE', image.filepath),
                               ('COPY', 'Image.png')]:
            with self.subTest(texture_mode=mode):
                text = self.export(ascii=True, texture_mode=mode)
                self.assertIn('RelativeFilename: "' + expected.replace('\\', '/') + '"', text)
        copy = self.filepath.parent / 'Image.png'
        original = pathlib.Path(image.filepath).read_bytes()
        self.assertEqual(copy.read_bytes(), original)
        same_size_different_bytes = original[:-1] + bytes([original[-1] ^ 1])
        copy.write_bytes(same_size_different_bytes)
        text = self.export(ascii=True, texture_mode='COPY')
        self.assertIn('RelativeFilename: "Image_1.png"', text)
        self.assertEqual(copy.read_bytes(), same_size_different_bytes)
        self.assertEqual((self.filepath.parent / 'Image_1.png').read_bytes(), original)

    def test_copy_texture_filename_collisions(self):
        material, shader = self.material_object('Mesh')
        tree = material.node_tree
        first = self.texture_image('Image')
        second = self.texture_image('Other')
        second.pixels[0] = 1.0
        second.save()
        source = pathlib.Path(second.filepath)
        nested = source.parent / 'nested'
        nested.mkdir()
        second.filepath = str(source.rename(nested / 'Image.png'))

        third = self.texture_image('Conflicting')
        third.filepath = str(pathlib.Path(third.filepath).rename(source.parent / self.filepath.name))
        for name, image in [('Base Color', first), ('Emission Color', second), ('Roughness', third)]:
            texture = tree.nodes.new('ShaderNodeTexImage')
            texture.image = image
            tree.links.new(texture.outputs['Color'], shader.inputs[name])

        text = self.export(ascii=True, texture_mode='COPY')
        self.assertIn('FBXHeaderExtension:', text)
        source_images = [pathlib.Path(image.filepath).read_bytes() for image in (first, second)]
        self.assertNotEqual(*source_images)
        self.assertCountEqual([path.read_bytes() for path in self.filepath.parent.glob('Image*.png')],
                              source_images)
        self.assertEqual((self.filepath.parent / 'scene_1.fbx').read_bytes(),
                         pathlib.Path(third.filepath).read_bytes())
        for name in ('Image.png', 'Image_1.png', 'scene_1.fbx'):
            self.assertIn(f'RelativeFilename: "{name}"', text)

        texture_names = {path.name for path in self.filepath.parent.iterdir()}
        text = self.export(ascii=True, texture_mode='COPY')
        for name in ('Image.png', 'Image_1.png', 'scene_1.fbx'):
            self.assertIn(f'RelativeFilename: "{name}"', text)
        self.assertEqual({path.name for path in self.filepath.parent.iterdir()}, texture_names)

    def test_embedded_textures(self):
        for packed in (False, True):
            with self.subTest(packed=packed):
                bpy.ops.wm.read_factory_settings(use_empty=True)
                material, shader = self.material_object('Mesh')
                image = self.texture_image('Image')
                source = pathlib.Path(image.filepath)
                expected = source.read_bytes()
                if packed:
                    image.pack()
                    source.unlink()
                texture = material.node_tree.nodes.new('ShaderNodeTexImage')
                texture.image = image
                material.node_tree.links.new(texture.outputs['Color'], shader.inputs['Base Color'])
                self.export(texture_mode='EMBED')
                self.assertFalse((self.filepath.parent / source.name).exists())
                if source.exists():
                    source.unlink()
                self.import_exported()
                tree = bpy.data.objects['Mesh'].data.materials[0].node_tree
                image = next(node.image for node in tree.nodes if node.type == 'TEX_IMAGE')
                self.assertIsNotNone(image.packed_file)
                self.assertEqual(image.packed_file.data, expected)

    def test_write_failure_is_reported(self):
        self.mesh_object("Mesh")
        with self.assertRaises(RuntimeError):
            bpy.ops.wm.fbx_export(filepath=str(self.filepath / "missing" / "scene.fbx"))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + (sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []))
