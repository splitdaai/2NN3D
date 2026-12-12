"""Rebuild the original beveled tile with Blender in background mode."""
import bpy, os
base=os.path.dirname(os.path.abspath(__file__))
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.mesh.primitive_cube_add()
obj=bpy.context.object
obj.name='Signal'
edge=obj.modifiers.new('Rounds','BEVEL')
edge.width=.16
edge.segments=6
mat=bpy.data.materials.new('Jade')
mat.use_nodes=True
bs=mat.node_tree.nodes.get('Principled BSDF')
bs.inputs['Metallic'].default_value=.25
bs.inputs['Roughness'].default_value=.32
tex=mat.node_tree.nodes.new('ShaderNodeTexChecker')
tex.inputs[1].default_value=(.02,.45,.46,1)
tex.inputs[2].default_value=(1,.45,.06,1)
tex.inputs[3].default_value=4
mat.node_tree.links.new(tex.outputs[0],bs.inputs[0])
obj.data.materials.append(mat)
bpy.context.scene.render.engine='CYCLES'
bpy.context.scene.cycles.samples=1
img=bpy.data.images.new('Signal',width=128,height=128)
target=mat.node_tree.nodes.new('ShaderNodeTexImage')
target.image=img
mat.node_tree.nodes.active=target
bpy.ops.object.bake(type='DIFFUSE',pass_filter={'COLOR'},margin=1)
img.pack()
mat.node_tree.links.new(target.outputs[0],bs.inputs[0])
for screen in bpy.data.screens:
    for area in screen.areas:
        for space in area.spaces:
            if space.type=='FILE_BROWSER' and space.params:
                space.params.directory=b'//'
bpy.context.preferences.filepaths.save_version=0
bpy.ops.wm.save_as_mainfile(filepath=os.path.join(base,'Signal.blend'))
bpy.ops.export_scene.gltf(filepath=os.path.join(base,'Signal.glb'),export_apply=True,export_format='GLB',export_tangents=True)
