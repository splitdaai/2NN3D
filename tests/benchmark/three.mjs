import {
    WebGLRenderer, LinearSRGBColorSpace, RawShaderMaterial, GLSL3, DataTexture, Scene, Camera, Mesh, Color,
    InstancedBufferGeometry, BufferAttribute, InterleavedBuffer, InterleavedBufferAttribute,
    InstancedInterleavedBuffer, DynamicDrawUsage
} from 'three';
import { prepareFaces } from './faces.mjs';
import { vertex, fragment, faceVertex, faceFragment } from './build/shaders.mjs';
import { renderBatches } from './rigid.mjs';

export async function setup(canvas, gl, w) {
    const renderer = new WebGLRenderer({canvas, context: gl});
    renderer.outputColorSpace = LinearSRGBColorSpace;
    renderer.sortObjects = false;
    renderer.setClearColor(new Color(...w.clear));
    const scene = new Scene(), camera = new Camera();
    scene.matrixWorldAutoUpdate = camera.matrixWorldAutoUpdate = false;
    const white = new DataTexture(new Uint8Array([255,255,255,255]), 1, 1);
    white.needsUpdate = true;
    const { batches, faceted } = prepareFaces(w.batches, faceVertex);
    const material = new RawShaderMaterial({
        glslVersion: GLSL3,
        vertexShader: 'precision highp float;\n' + (faceted ? faceVertex : vertex),
        fragmentShader: 'precision highp float;\n' + (faceted ? faceFragment : fragment),
        uniforms: {
            u_view_proj:{value:w.clip}, u_eye:{value:w.eye}, u_albedo:{value:white},
            u_tint:{value:[1,1,1]}, u_sun:{value:w.sun}, u_light_dir:{value:w.light},
            u_ambient:{value:w.ambient}, u_fog_color:{value:w.clear}, u_fog_density:{value:w.fog}
        }
    });
    const streams = [];
    for (const b of renderBatches(batches)) {
        const geometry = new InstancedBufferGeometry();
        const mesh = new InterleavedBuffer(b.vertices, 6);
        const pose = b.root || b;
        const instances = new InstancedInterleavedBuffer(pose.data, 8);
        if (b.dynamic) {
            instances.setUsage(DynamicDrawUsage);
            streams.push({instances, b:pose});
        }
        geometry.setIndex(new BufferAttribute(b.indices, 1));
        geometry.setAttribute('a_position', new InterleavedBufferAttribute(mesh, 3, 0));
        geometry.setAttribute('a_normal', new InterleavedBufferAttribute(mesh, 3, 3));
        geometry.setAttribute('a_root_yaw', new InterleavedBufferAttribute(instances, 4, 0));
        geometry.setAttribute('a_scale_tint', b.tints ? new BufferAttribute(b.tints, 4)
            : new InterleavedBufferAttribute(instances, 4, 4));
        geometry.instanceCount = instances.count;
        const obj = new Mesh(geometry, material);
        obj.frustumCulled = obj.matrixAutoUpdate = false;
        scene.add(obj);
    }
    return () => {
        for (const {instances,b} of streams) {
            if (b.end <= b.first) continue;
            if (b.first || b.end < instances.count)
                instances.addUpdateRange(b.first*8, (b.end-b.first)*8);
            instances.needsUpdate = true;
        }
        renderer.render(scene, camera);
    };
}
