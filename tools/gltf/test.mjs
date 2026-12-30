// Exercise both codecs on the public truck, then drive the output through the C loader.
import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {mkdtemp, readFile, rm, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {GLB_BUFFER, NodeIO} from '@gltf-transform/core';
import {
    EXTMeshoptCompression, KHRDracoMeshCompression, KHRMeshQuantization,
} from '@gltf-transform/extensions';
import draco from 'draco3dgltf';
import {MeshoptDecoder, MeshoptEncoder} from 'meshoptimizer';

const meshes = fileURLToPath(new URL('../../examples/rover/assets/meshes/', import.meta.url));
const tool = fileURLToPath(new URL('import.mjs', import.meta.url));
const truck = join(meshes, 'public-truck.glb');
const scenery = ['fir', 'boulder', 'trail-post'].map(name => join(meshes, name + '.glb'));
assert(process.argv[2], 'Supply the path to the native rover_truck_core_test executable');
const reader = resolve(process.argv[2]);
await Promise.all([MeshoptEncoder.ready, MeshoptDecoder.ready]);
const io = new NodeIO()
    .registerExtensions([EXTMeshoptCompression, KHRDracoMeshCompression, KHRMeshQuantization])
    .registerDependencies({
        'draco3d.encoder': await draco.createEncoderModule(),
        'draco3d.decoder': await draco.createDecoderModule(),
        'meshopt.encoder': MeshoptEncoder,
        'meshopt.decoder': MeshoptDecoder,
    });

function primitives(document) {
    return document.getRoot().listMeshes().flatMap(mesh => mesh.listPrimitives());
}

// Draco can rearrange vertices and quantize coordinates. Compare to the source
// decoder's actual output, including every index, attribute and material assignment.
function geometry(document) {
    return primitives(document).map(part => ({
        material: part.getMaterial()?.getBaseColorFactor(),
        baseTexture: Uint8Array.from(part.getMaterial()?.getBaseColorTexture()?.getImage() ?? []),
        indices: part.getIndices()?.getArray(),
        attributes: Object.fromEntries(part.listSemantics().map(key =>
            [key, part.getAttribute(key).getArray()])),
    }));
}

async function exercise(folder, codec) {
    const document = await io.read(truck);
    if (codec === KHRDracoMeshCompression) {
        // The truck is triangle soup. Draco's encoder requires indexed primitives.
        for (const part of primitives(document)) {
            const count = part.getAttribute('POSITION').getCount();
            const indices = Uint16Array.from({length: count}, (_, i) => i);
            part.setIndices(document.createAccessor().setType('SCALAR')
                .setBuffer(document.getRoot().listBuffers()[0]).setArray(indices));
        }
    }
    document.createExtension(codec).setRequired(true);
    const bytes = await io.writeBinary(document);
    const {json} = await io.binaryToJSON(bytes);
    assert.deepEqual(json.extensionsRequired, [codec.EXTENSION_NAME]);
    const input = join(folder, codec.EXTENSION_NAME + '.glb');
    const output = input + '.decoded.glb';
    await writeFile(input, bytes);
    assert.equal(spawnSync(reader, [input, ...scenery]).status, 1);
    execFileSync(process.execPath, [tool, input, output]);
    const result = await io.readAsJSON(output);
    assert.equal(result.json.extensionsUsed, undefined);
    assert.deepEqual(geometry(await io.readJSON(result)), geometry(await io.read(input)));
    execFileSync(reader, [output, ...scenery]);
    const original = await readFile(output);
    assert.equal(spawnSync(process.execPath, [tool, input, output]).status, 1);
    assert.deepEqual(await readFile(output), original);
}

async function quantizedTexture(folder) {
    const path = new URL('../../tests/assets/gltf/pair.gltf', import.meta.url);
    const document = await io.read(fileURLToPath(path));
    // Meshopt accepts only 16-bit or 32-bit indices.
    const index = primitives(document)[0].getIndices();
    index.setArray(Uint16Array.from(index.getArray()));
    const expected = geometry(document);
    // The fixture positions are all zero or one, exactly representable in SNORM16.
    const position = primitives(document)[0].getAttribute('POSITION');
    position.setArray(Int16Array.from(position.getArray(), x => x * 32767)).setNormalized(true);
    document.createExtension(KHRMeshQuantization).setRequired(true);
    document.createExtension(EXTMeshoptCompression).setRequired(true);
    const input = join(folder, 'mapped.glb');
    const output = join(folder, 'expanded.glb');
    await writeFile(input, await io.writeBinary(document));
    execFileSync(process.execPath, [tool, input, output]);
    assert.deepEqual(geometry(await io.read(output)), expected);
}

async function externalMeshopt(folder) {
    const ext = 'EXT_meshopt_compression';
    const khr = 'KHR_meshopt_compression';
    const document = await io.read(truck);
    document.createExtension(EXTMeshoptCompression).setRequired(true);
    io.registerDependencies({'meshopt.encoder': {
        ...MeshoptEncoder,
        encodeGltfBuffer: (...args) => MeshoptEncoder.encodeGltfBuffer(...args, 1),
    }});
    const {json, resources} = await io.binaryToJSON(await io.writeBinary(document));
    const bin = resources[GLB_BUFFER];
    assert.equal(bin[json.bufferViews[0].extensions[ext].byteOffset], 0xa1);
    json.buffers[0].uri = 'truck.bin';
    await writeFile(join(folder, 'truck.bin'), bin);
    const input = join(folder, 'truck.gltf');
    const output = join(folder, 'truck.glb');
    await writeFile(input, JSON.stringify(json).replaceAll(ext, khr));
    execFileSync(process.execPath, [tool, input, output]);
    assert.deepEqual(geometry(await io.read(output)), geometry(await io.read(truck)));
    execFileSync(reader, [output, ...scenery]);

    json.extensionsUsed.push('KHR_materials_clearcoat');
    await rejectInput(input, json, /Unsupported glTF extension/);
    json.extensionsUsed.pop();
    json.bufferViews[0].extensions[ext].filter = 'INVALID';
    await rejectInput(input, json, /attribute layout/);
    delete json.bufferViews[0].extensions[ext].filter;
    json.bufferViews[0].extensions[ext].count++;
    await rejectInput(input, json, /Meshopt buffer view/);
}

async function rejectInput(input, json, message) {
    await writeFile(input, JSON.stringify(json));
    const bad = input + '.bad.glb';
    const result = spawnSync(process.execPath, [tool, input, bad], {encoding: 'utf8'});
    assert.equal(result.status, 1);
    assert.match(result.stderr, message);
    await assert.rejects(readFile(bad), {code: 'ENOENT'});
}

const folder = await mkdtemp(join(tmpdir(), 'nn3d-gltf-'));
try {
    await exercise(folder, EXTMeshoptCompression);
    await exercise(folder, KHRDracoMeshCompression);
    await quantizedTexture(folder);
    await externalMeshopt(folder);
    console.log('EXT and KHR Meshopt and Draco imports passed the truck replay.');
} finally {
    await rm(folder, {recursive: true, force: true});
}
