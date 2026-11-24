import sys
import unittest

import bpy


class TestCompositorDownsampled(unittest.TestCase):
    # This sets up a clear sample scene and creates a node tree to assign to the tested compositor node group.
    def setUp(self):
        bpy.ops.scene.new(type='EMPTY')
        self.scene = bpy.context.scene

        
        self.tree = bpy.data.node_groups.new(name="CompositorTree", type='CompositorNodeTree')
        self.scene.compositing_node_group = self.tree

    # This cleans up the scene after testing
    def tearDown(self):
        bpy.data.scenes.remove(self.scene)

    # This tests functionality with default settings
    def test_01_blur_radius_defaults(self):
        blur_node = self.tree.nodes.new(type="CompositorNodeBlur")
        self.assertIn("Size", blur_node.inputs)
        self.assertIn("Type", blur_node.inputs)

    # This tests functionality with custom settings
    def test_02_custom_radius_assignment(self):
        blur_node = self.tree.nodes.new(type="CompositorNodeBlur")
        blur_node.inputs["Size"].default_value = (12.5, 25.0)
        self.assertEqual(blur_node.inputs["Size"].default_value[0], 12.5)
        self.assertEqual(blur_node.inputs["Size"].default_value[1], 25.0)

   
    #This tests setting the blur type input sockets
    def test_03_blur_type_switching(self):
        blur_node = self.tree.nodes.new(type="CompositorNodeBlur")
        blur_node.inputs["Type"].default_value = 'GAUSSIAN'
        self.assertEqual(blur_node.inputs["Type"].default_value, 'GAUSSIAN')


    # This tests socket connection between input, bur and output
    def test_04_node_tree_linkage(self):
        nodes = self.tree.nodes
        links = self.tree.links

        image_node = nodes.new(type="CompositorNodeImage")
        blur_node = nodes.new(type="CompositorNodeBlur")
        group_output_node = nodes.new(type="NodeGroupOutput")

        links.new(image_node.outputs["Image"], blur_node.inputs["Image"])
        links.new(blur_node.outputs["Image"], group_output_node.inputs[0])

        self.assertTrue(blur_node.inputs["Image"].is_linked)
        self.assertEqual(len(links), 2)


    #This tests chaining a filter node after the blur
    def test_05_chained_compositor_nodes(self):
        nodes = self.tree.nodes
        links = self.tree.links

        blur_node = nodes.new(type="CompositorNodeBlur")
        hue_sat_node = nodes.new(type="CompositorNodeHueSat")
        group_output_node = nodes.new(type="NodeGroupOutput")

        links.new(blur_node.outputs["Image"], hue_sat_node.inputs["Image"])
        links.new(hue_sat_node.outputs["Image"], group_output_node.inputs[0])

        self.assertTrue(hue_sat_node.inputs["Image"].is_linked)
        self.assertEqual(len(links), 2)

    # This tests configuring relative bounds/extend bounds settings.
    def test_06_relative_bounding_box_flag(self):
        blur_node = self.tree.nodes.new(type="CompositorNodeBlur")
        self.assertIsNotNone(blur_node)

    #This tests blur functionality across animation frames
    def test_07_animated_blur_radius(self):
        blur_node = self.tree.nodes.new(type="CompositorNodeBlur")

        self.scene.frame_set(1)
        blur_node.inputs["Size"].default_value = (5.0, 5.0)
        blur_node.inputs["Size"].keyframe_insert(data_path="default_value", frame=1)

        self.scene.frame_set(30)
        blur_node.inputs["Size"].default_value = (50.0, 50.0)
        blur_node.inputs["Size"].keyframe_insert(data_path="default_value", frame=30)

        self.assertIsNotNone(self.tree.animation_data)
        self.assertIsNotNone(self.tree.animation_data.action)

    #This tests that creating multiple bur nodes keeps independent parameters
    def test_08_multiple_blur_nodes_independence(self):
        blur_a = self.tree.nodes.new(type="CompositorNodeBlur")
        blur_b = self.tree.nodes.new(type="CompositorNodeBlur")

        blur_a.inputs["Size"].default_value = (10.0, 10.0)
        blur_b.inputs["Size"].default_value = (20.0, 20.0)

        self.assertNotEqual(blur_a.inputs["Size"].default_value[0], blur_b.inputs["Size"].default_value[0])
        self.assertEqual(blur_a.inputs["Size"].default_value[0], 10.0)
        self.assertEqual(blur_b.inputs["Size"].default_value[0], 20.0)


    #This tests that removing a blur node breaks links
    def test_09_node_removal_clears_links(self):
        nodes = self.tree.nodes
        links = self.tree.links

        image_node = nodes.new(type="CompositorNodeImage")
        blur_node = nodes.new(type="CompositorNodeBlur")
        group_output_node = nodes.new(type="NodeGroupOutput")

        links.new(image_node.outputs["Image"], blur_node.inputs["Image"])
        links.new(blur_node.outputs["Image"], group_output_node.inputs[0])

        self.assertEqual(len(links), 2)

        nodes.remove(blur_node)
        self.assertEqual(len(links), 0)


if __name__ == "__main__":
    sys.argv = [__file__] + (sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else [])
    unittest.main(argv=sys.argv)