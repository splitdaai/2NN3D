import { Buffer } from '@babylonjs/core/Buffers/buffer.pure.js'
import { Camera } from '@babylonjs/core/Cameras/camera.pure.js'
import { Engine } from '@babylonjs/core/Engines/engine.pure.js'
import { Constants } from '@babylonjs/core/Engines/constants.js'
import '@babylonjs/core/Engines/Extensions/engine.alpha.js'
import '@babylonjs/core/Engines/Extensions/engine.rawTexture.js'
import '@babylonjs/core/Engines/Extensions/engine.uniformBuffer.js'
import '@babylonjs/core/Engines/AbstractEngine/abstractEngine.states.js'
import '@babylonjs/core/Engines/AbstractEngine/abstractEngine.stencil.js'
import { ShaderMaterial } from '@babylonjs/core/Materials/shaderMaterial.pure.js'
import { RawTexture } from '@babylonjs/core/Materials/Textures/rawTexture.js'
import { Color4 } from '@babylonjs/core/Maths/math.color.pure.js'
import { Matrix, Vector3 } from '@babylonjs/core/Maths/math.vector.pure.js'
import { Mesh } from '@babylonjs/core/Meshes/mesh.pure.js'
import { Scene } from '@babylonjs/core/scene.pure.js'
import { prepareFaces } from './faces.mjs'
import { vertex, fragment, faceVertex, faceFragment } from './build/shaders.mjs'
import { renderBatches } from './rigid.mjs'
import { GRIT_SIZE, gritUV } from './grit.mjs'

export async function setup(canvas, gl, workload) {
    const { width, height } = canvas
    const engine = new Engine(gl, false, { doNotHandleContextLost: true })
    engine.setSize(width, height)
    engine.setDepthFunctionToLessOrEqual()
    const scene = new Scene(engine)
    scene.clearColor = new Color4(...workload.clear, 1)
    scene.activeCamera = new Camera('view', Vector3.Zero(), scene)

    // Keep the GLSL ES 3.00 sources intact. Babylon uses the position semantic for bounds.
    const { batches, faceted } = prepareFaces(workload.batches, faceVertex)
    const clip = Matrix.Identity()
    const eye = Vector3.Zero()
    function surface(pixels, size) {
        const attributes = ['position', 'a_normal', 'a_root_yaw', 'a_scale_tint']
        const albedo = BENCH_TEXTURED
            ? RawTexture.CreateRGBATexture(pixels, size, size, scene, true, false,
                Constants.TEXTURE_TRILINEAR_SAMPLINGMODE, Constants.TEXTURETYPE_UNSIGNED_BYTE, 0, true)
            : RawTexture.CreateRGBATexture(pixels, size, size, scene, false)
        if (BENCH_TEXTURED) {
            attributes.push('a_uv')
            albedo.wrapU = albedo.wrapV = Constants.TEXTURE_WRAP_ADDRESSMODE
            albedo.anisotropicFilteringLevel = 1
        }
        const material = new ShaderMaterial('instances', scene, {
            vertexSource: '#version 300 es\n#define a_position position\n' + (faceted ? faceVertex : vertex),
            fragmentSource: '#version 300 es\n' + (faceted ? faceFragment : fragment),
        }, {
            attributes,
            uniforms: [],
        }, false)
        material.setTexture('u_albedo', albedo)
        material.setVector3('u_tint', Vector3.One())
        material.setVector3('u_sun', Vector3.FromArray(workload.sun))
        material.setVector3('u_light_dir', Vector3.FromArray(workload.light))
        material.setVector3('u_fog_color', Vector3.FromArray(workload.clear))
        material.setFloat('u_ambient', workload.ambient)
        material.setFloat('u_fog_density', workload.fog)
        material.setMatrix('u_view_proj', clip)
        material.setVector3('u_eye', eye)
        return material
    }
    const white = surface(new Uint8Array([255, 255, 255, 255]), 1)
    const terrain = BENCH_TEXTURED ? surface(workload.grit, GRIT_SIZE) : white

    const updates = []
    for (const batch of renderBatches(batches)) {
        const mesh = new Mesh('batch', scene)
        mesh.material = batch.dynamic ? white : terrain
        mesh.alwaysSelectAsActiveMesh = true
        const geometry = new Buffer(engine, batch.vertices, false, 6)
        mesh.setVerticesBuffer(geometry.createVertexBuffer('position', 0, 3))
        mesh.setVerticesBuffer(geometry.createVertexBuffer('a_normal', 3, 3))
        if (BENCH_TEXTURED) {
            const uv = new Buffer(engine, gritUV(batch.vertices), false, 2)
            mesh.setVerticesBuffer(uv.createVertexBuffer('a_uv', 0, 2))
        }
        mesh.setIndices(batch.indices)

        // Use Babylon's thin-instance draw path with compact transforms instead of matrices.
        const pose = batch.root || batch
        const instances = new Buffer(engine, pose.data, batch.dynamic, 8, false, true)
        mesh.setVerticesBuffer(instances.createVertexBuffer('a_root_yaw', 0, 4))
        const colors = batch.tints ? new Buffer(engine, batch.tints, false, 4) : instances
        mesh.setVerticesBuffer(colors.createVertexBuffer('a_scale_tint', batch.tints ? 0 : 4, 4))
        mesh.forcedInstanceCount = pose.data.length / 8
        if (batch.dynamic) updates.push({ instances, batch:pose })
    }

    // Check both surfaces with their actual mesh before freezing the draw list.
    const materials = BENCH_TEXTURED ? [white, terrain] : [white]
    for (const material of materials) {
        const mesh = scene.meshes.find(m => m.material === material)
        await new Promise((resolve, reject) => {
            material.onError = (_, message) => reject(new Error(message))
            material.onCompiled = resolve
            if (material.isReady(mesh, true)) resolve()
        })
    }
    // Batch membership never changes. Only instance data and camera uniforms move.
    await new Promise((resolve, reject) => {
        scene.freezeActiveMeshes(true, resolve, reject)
    })
    for (const material of materials) material.freeze()

    return function draw(refresh = true, side = 0) {
        if (BENCH_FULL_SCENE) {
            // Babylon reapplies the camera viewport relative to the canvas at each render.
            scene.activeCamera.viewport.width = side ? side / width : 1
            scene.activeCamera.viewport.height = side ? side / height : 1
        }
        Matrix.FromArrayToRef(workload.clip, 0, clip)
        Vector3.FromArrayToRef(workload.eye, 0, eye)
        if (refresh) for (const { instances, batch } of updates) {
            const { data, first, end } = batch
            if (end <= first) continue
            const span = !first && end*8 === data.length ? data : data.subarray(first*8, end*8)
            instances.updateDirectly(span, first*8)
        }
        scene.render(false, true)
    }
}
