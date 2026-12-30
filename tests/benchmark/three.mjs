import {
    WebGLRenderer, LinearSRGBColorSpace, RawShaderMaterial, GLSL3, DataTexture, Scene, Camera, Mesh, Color,
    InstancedBufferGeometry, BufferAttribute, InterleavedBuffer, InterleavedBufferAttribute,
    InstancedInterleavedBuffer, DynamicDrawUsage,
    SRGBColorSpace, RepeatWrapping, LinearMipmapLinearFilter, LinearFilter
} from 'three';
import { prepareFaces } from './faces.mjs';
import { vertex, fragment, faceVertex, faceFragment } from './build/shaders.mjs';
import { renderBatches } from './rigid.mjs';
import { GRIT_SIZE, gritUV } from './grit.mjs';

export async function setup(canvas, gl, w) {
    const renderer = new WebGLRenderer({canvas, context: gl});
    renderer.outputColorSpace = LinearSRGBColorSpace;
    renderer.sortObjects = false;
    renderer.setClearColor(new Color(...w.clear));
    const scene = new Scene(), camera = new Camera();
    scene.matrixWorldAutoUpdate = camera.matrixWorldAutoUpdate = false;
    const { batches, faceted } = prepareFaces(w.batches, faceVertex);
    function surface(pixels, size) {
        const albedo = new DataTexture(pixels, size, size);
        if (BENCH_TEXTURED) {
            albedo.colorSpace = SRGBColorSpace;
            albedo.flipY = false;
            albedo.generateMipmaps = true;
            albedo.minFilter = LinearMipmapLinearFilter;
            albedo.magFilter = LinearFilter;
            albedo.wrapS = albedo.wrapT = RepeatWrapping;
            albedo.anisotropy = 1;
        }
        albedo.needsUpdate = true;
        return new RawShaderMaterial({
            glslVersion: GLSL3,
            vertexShader: 'precision highp float;\n' + (faceted ? faceVertex : vertex),
            fragmentShader: 'precision highp float;\n' + (faceted ? faceFragment : fragment),
            uniforms: {
                u_view_proj:{value:w.clip}, u_eye:{value:w.eye}, u_albedo:{value:albedo},
                u_tint:{value:[1,1,1]}, u_sun:{value:w.sun}, u_light_dir:{value:w.light},
                u_ambient:{value:w.ambient}, u_fog_color:{value:w.clear}, u_fog_density:{value:w.fog}
            }
        });
    }
    const white = surface(new Uint8Array([255,255,255,255]), 1);
    const terrain = BENCH_TEXTURED ? surface(w.grit, GRIT_SIZE) : white;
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
        if (BENCH_TEXTURED)
            geometry.setAttribute('a_uv', new BufferAttribute(gritUV(b.vertices), 2));
        geometry.setAttribute('a_root_yaw', new InterleavedBufferAttribute(instances, 4, 0));
        geometry.setAttribute('a_scale_tint', b.tints ? new BufferAttribute(b.tints, 4)
            : new InterleavedBufferAttribute(instances, 4, 4));
        geometry.instanceCount = instances.count;
        const obj = new Mesh(geometry, b.dynamic ? white : terrain);
        obj.frustumCulled = obj.matrixAutoUpdate = false;
        scene.add(obj);
    }
    return (refresh = true) => {
        if (refresh) for (const {instances,b} of streams) {
            if (b.end <= b.first) continue;
            if (b.first || b.end < instances.count)
                instances.addUpdateRange(b.first*8, (b.end-b.first)*8);
            instances.needsUpdate = true;
        }
        renderer.render(scene, camera);
    };
}
