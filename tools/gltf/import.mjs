// Decode a trusted local asset before packaging. Games only need the ordinary GLB loader.
import {writeFile} from 'node:fs/promises';
import {NodeIO} from '@gltf-transform/core';
import {
    EXTMeshoptCompression, KHRDracoMeshCompression, KHRMeshQuantization,
} from '@gltf-transform/extensions';
import draco from 'draco3dgltf';
import {MeshoptDecoder} from 'meshoptimizer';

const EXT = EXTMeshoptCompression.EXTENSION_NAME;
const KHR = 'KHR_meshopt_compression';
const DRACO = KHRDracoMeshCompression.EXTENSION_NAME;
const codecs = [EXTMeshoptCompression, KHRDracoMeshCompression, KHRMeshQuantization];
const maxBytes = 64 * 1024 * 1024;

// Reject an unknown filter instead of treating it as an unfiltered stream.
function checkMeshopt(data, size) {
    const {mode, count, byteStride: stride, filter = 'NONE'} = data;
    if (!Number.isSafeInteger(count) || count < 1 || !Number.isSafeInteger(stride)
        || stride < 1 || count * stride !== size) {
        throw Error('Invalid Meshopt buffer view size');
    }
    if (mode === 'ATTRIBUTES') {
        const filters = ['NONE', 'OCTAHEDRAL', 'QUATERNION', 'EXPONENTIAL', 'COLOR'];
        if (stride > 256 || stride % 4 || !filters.includes(filter)
            || (filter === 'QUATERNION' && stride !== 8)
            || (['COLOR', 'OCTAHEDRAL'].includes(filter) && stride > 8)) {
            throw Error('Invalid Meshopt attribute layout');
        }
    } else if (!['INDICES', 'TRIANGLES'].includes(mode) || ![2, 4].includes(stride)
        || filter !== 'NONE' || (mode === 'TRIANGLES' && count % 3)) {
        throw Error('Invalid Meshopt index layout');
    }
}

// Both Meshopt revisions share the buffer view layout. The decoder reads the
// bitstream version. glTF Transform dispatches these views under the EXT key.
function prepare(json) {
    const supported = new Set(codecs.map(type => type.EXTENSION_NAME));
    for (const field of ['extensionsUsed', 'extensionsRequired']) {
        const keys = new Set((json[field] ?? []).map(key => key === KHR ? EXT : key));
        for (const key of keys) {
            if (!supported.has(key)) throw Error('Unsupported glTF extension ' + key);
        }
        json[field] = [...keys];
    }
    if (!json.extensionsUsed.some(key => key === EXT || key === DRACO)) {
        throw Error('Expected a Meshopt or Draco compressed asset');
    }
    for (const item of [...json.buffers, ...json.bufferViews]) {
        const ext = item.extensions;
        if (ext?.[KHR]) {
            if (ext[EXT]) throw Error('Conflicting Meshopt declarations');
            ext[EXT] = ext[KHR];
            delete ext[KHR];
        }
    }
    let total = 0;
    for (const view of json.bufferViews) {
        const data = view.extensions?.[EXT];
        if (!data) continue;
        checkMeshopt(data, view.byteLength);
        total += view.byteLength;
        if (total > maxBytes) throw Error('Oversized Meshopt buffer views');
    }
}

// Normalized integer attributes must be expanded before dropping KHR_mesh_quantization.
// The scale and translation that restore object coordinates stay on the original nodes.
function expand(primitive) {
    for (const name of primitive.listSemantics()) {
        if (!/^(POSITION|NORMAL|TANGENT|TEXCOORD_\d+)$/.test(name)) continue;
        const accessor = primitive.getAttribute(name);
        if (accessor.getArray() instanceof Float32Array) continue;
        const width = accessor.getElementSize();
        const values = new Float32Array(accessor.getCount() * width);
        const element = [];
        for (let i = 0; i < accessor.getCount(); i++) {
            values.set(accessor.getElement(i, element), i * width);
        }
        accessor.setNormalized(false).setArray(values);
    }
}

async function convert(source, destination) {
    await MeshoptDecoder.ready;
    const io = new NodeIO().registerExtensions(codecs).registerDependencies({
        'meshopt.decoder': MeshoptDecoder,
        'draco3d.decoder': await draco.createDecoderModule(),
    });
    const input = await io.readAsJSON(source);
    prepare(input.json);
    const document = await io.readJSON(input);
    const root = document.getRoot();
    if (input.json.extensionsUsed.includes(KHRMeshQuantization.EXTENSION_NAME)) {
        for (const mesh of root.listMeshes()) {
            for (const primitive of mesh.listPrimitives()) {
                expand(primitive);
                for (const target of primitive.listTargets()) expand(target);
            }
        }
    }
    for (const ext of root.listExtensionsUsed()) ext.dispose();
    const [buffer, ...others] = root.listBuffers();
    for (const accessor of root.listAccessors()) accessor.setBuffer(buffer);
    for (const other of others) other.dispose();
    const bytes = await io.writeBinary(document);
    if (bytes.length > maxBytes) throw Error('Decoded GLB exceeds the engine limit');
    await writeFile(destination, bytes, {flag: 'wx'});
}

const [source, destination, extra] = process.argv.slice(2);
if (!source || !destination?.endsWith('.glb') || extra !== undefined) {
    console.error('Usage: node tools/gltf/import.mjs input.gltf output.glb');
    process.exitCode = 2;
} else {
    try {
        await convert(source, destination);
    } catch (error) {
        console.error(source + ': ' + error.message);
        process.exitCode = 1;
    }
}
