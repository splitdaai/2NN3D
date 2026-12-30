// Opt-in host for the C web_instances API. Acquire a WebGPU canvas only after
// the adapter, device and all pipelines are ready so WebGL 2 remains available.
export async function attachInstanceDevice(module, canvas, {webgpu = false} = {}) {
    if (module.instanceDevice) throw Error('Instance device already attached');
    let host;
    let fallback;
    if (webgpu) {
        try {
            host = await createGPU(canvas);
        } catch (err) {
            fallback = err.message;
        }
    }
    if (!host) {
        const gl = canvas.getContext('webgl2', {
            antialias:false, alpha:false, depth:true, stencil:false
        });
        if (!gl) throw Error('WebGL 2 unavailable');
        const context = module.GL.registerContext(gl, {majorVersion:2, enableExtensionsByDefault:false});
        if (!context || !module.GL.makeContextCurrent(context)) throw Error('WebGL 2 registration');
        host = {
            backend:'webgl2', fallback,
            mode() {
                if (gl.isContextLost() || !canvas.width || !canvas.height) return 0;
                if (gl.drawingBufferWidth !== canvas.width || gl.drawingBufferHeight !== canvas.height)
                    return 0;
                gl.viewport(0, 0, canvas.width, canvas.height);
                return 1;
            },
            close() { module.GL.deleteContext(context); }
        };
    }
    module.instanceDevice = host;
    return {
        backend:host.backend, fallback, selection:host.selection,
        close() {
            if (module.instanceDevice === host) {
                host.close();
                delete module.instanceDevice;
            }
        }
    };
}

export async function createGPU(canvas) {
    const adapter = await navigator.gpu?.requestAdapter();
    if (!adapter) throw Error('WebGPU adapter unavailable');
    const device = await adapter.requestDevice();
    try {
        const response = await fetch(new URL('web_instances.wgsl', import.meta.url));
        if (!response.ok) throw Error('Instance shader unavailable');
        const module = device.createShaderModule({code:await response.text()});
        const layout = device.createBindGroupLayout({
            entries:['uniform','read-only-storage','storage','storage','storage','storage']
                .map((type,binding) => ({binding, visibility:GPUShaderStage.COMPUTE, buffer:{type}}))
        });
        const pipelineLayout = device.createPipelineLayout({bindGroupLayouts:[layout]});
        const compute = await Promise.all(['classify','offsets','compact'].map(entryPoint =>
            device.createComputePipelineAsync({layout:pipelineLayout, compute:{module,entryPoint}})));
        const format = navigator.gpu.getPreferredCanvasFormat();
        const render = await device.createRenderPipelineAsync({
            layout:'auto',
            vertex:{module, entryPoint:'vertex', buffers:[{arrayStride:48, attributes:[
                {shaderLocation:0, offset:0, format:'float32x3'},
                {shaderLocation:1, offset:12, format:'float32x3'}]}]},
            fragment:{module, entryPoint:'fragment', targets:[{format}]},
            primitive:{topology:'triangle-list', frontFace:'cw', cullMode:'back'},
            depthStencil:{format:'depth24plus', depthWriteEnabled:true, depthCompare:'less-equal'}
        });
        const present = await device.createRenderPipelineAsync({
            layout:'auto',
            vertex:{module, entryPoint:'screen'},
            fragment:{module, entryPoint:'present', targets:[{format}]}
        });
        const context = canvas.getContext('webgpu');
        if (!context) throw Error('WebGPU canvas unavailable');
        context.configure({device, format, alphaMode:'opaque'});
        return gpuHost(context, device, layout, compute, render, present, format);
    } catch (err) {
        device.destroy();
        throw err;
    }
}

function gpuHost(context, device, layout, compute, render, present, format) {
    const usage = GPUBufferUsage;
    const batches = new Map();
    // All batches use the same view. The final vec3 occupies one padded 16-byte slot.
    const view = device.createBuffer({size:112, usage:usage.UNIFORM | usage.COPY_DST});
    let depth, color, source, plan, failed = false;
    device.lost.then(() => { failed = true; });
    device.addEventListener('uncapturederror', event => {
        failed = true;
        console.error(event.error.message);
    });

    function upload(owner, vertices, indices, records, radius) {
        const buffers = [];
        function buffer(size, flags, data) {
            if (size > device.limits.maxBufferSize) throw Error('Device buffer limit');
            const b = device.createBuffer({size, usage:flags | usage.COPY_DST});
            buffers.push(b);
            if (data) device.queue.writeBuffer(b, 0, data);
            return b;
        }
        const count = records.byteLength / 32;
        const groups = Math.ceil(count / 64);
        try {
            const vertex = buffer(vertices.byteLength, usage.VERTEX, vertices);
            const index = buffer(indices.byteLength, usage.INDEX, indices);
            const items = buffer(records.byteLength, usage.STORAGE, records);
            const ranks = buffer(count * 4, usage.STORAGE);
            const blocks = buffer(groups * 4, usage.STORAGE);
            const command = new Uint32Array([indices.byteLength / 4,0,0,0,0,0]);
            new Float32Array(command.buffer)[5] = radius;
            const indirect = buffer(command.byteLength,
                usage.STORAGE | usage.INDIRECT | usage.COPY_SRC, command);
            const visible = buffer(count * 4, usage.STORAGE | usage.COPY_SRC);
            const entry = (buffer,binding) => ({binding, resource:{buffer}});
            const input = device.createBindGroup({layout,
                entries:[view,items,ranks,blocks,indirect,visible].map(entry)});
            const output = device.createBindGroup({layout:render.getBindGroupLayout(0),
                entries:[entry(view,0),entry(items,1),entry(visible,6)]});
            batches.set(owner, {owner,buffers,groups,vertex,index,items,indirect,visible,input,output});
            return true;
        } catch (err) {
            for (const b of buffers) b.destroy();
            return false;
        }
    }

    // Reuse the ordered indirect draws across camera and instance edits. Only the
    // list of mesh bindings is static. The GPU rewrites counts and IDs every frame.
    function prepare(owners) {
        if (plan && plan.list.length === owners.length &&
            plan.list.every((batch, i) => batch.owner === owners[i])) return true;
        const list = Array.from(owners, owner => batches.get(owner));
        if (list.includes(undefined)) return false;
        const bundle = device.createRenderBundleEncoder({
            colorFormats:[format], depthStencilFormat:'depth24plus'
        });
        bundle.setPipeline(render);
        for (const b of list) {
            bundle.setBindGroup(0, b.output);
            bundle.setVertexBuffer(0, b.vertex);
            bundle.setIndexBuffer(b.index, 'uint32');
            bundle.drawIndexedIndirect(b.indirect, 0);
        }
        // Dispatch each owner once even if the caller draws it more than once.
        plan = {list, unique:[...new Set(list)], bundles:[bundle.finish()]};
        return true;
    }

    function draw(owners, uniforms) {
        if (failed) return false;
        const {width,height} = context.canvas;
        if (!width || !height || Math.max(width,height) > device.limits.maxTextureDimension2D)
            return false;
        if (!prepare(owners)) return false;
        if (!depth || depth.width !== width || depth.height !== height) {
            depth?.destroy();
            color?.destroy();
            color = device.createTexture({size:[width,height], format,
                usage:GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING});
            source = device.createBindGroup({layout:present.getBindGroupLayout(0),
                entries:[{binding:7,resource:color.createView()}]});
            depth = device.createTexture({size:[width,height], format:'depth24plus',
                                          usage:GPUTextureUsage.RENDER_ATTACHMENT});
        }
        device.queue.writeBuffer(view, 0, uniforms);
        const encoder = device.createCommandEncoder();
        const pass = encoder.beginComputePass();
        for (const pipeline of compute) {
            pass.setPipeline(pipeline);
            for (const b of plan.unique) {
                pass.setBindGroup(0, b.input);
                pass.dispatchWorkgroups(pipeline === compute[1] ? 1 : b.groups);
            }
        }
        pass.end();
        const raster = encoder.beginRenderPass({
            colorAttachments:[{view:color.createView(), loadOp:'clear', storeOp:'store',
                clearValue:[uniforms[16],uniforms[17],uniforms[18],1]}],
            depthStencilAttachment:{view:depth.createView(), depthLoadOp:'clear',
                                    depthClearValue:1, depthStoreOp:'discard'}
        });
        raster.executeBundles(plan.bundles);
        raster.end();
        const display = encoder.beginRenderPass({colorAttachments:[{
            view:context.getCurrentTexture().createView(), loadOp:'clear', storeOp:'store',
            clearValue:[0,0,0,1]
        }]});
        display.setPipeline(present);
        display.setBindGroup(0, source);
        display.draw(3);
        display.end();
        device.queue.submit([encoder.finish()]);
        return true;
    }

    function release(owner) {
        const batch = batches.get(owner);
        if (plan?.list.includes(batch)) plan = null;
        if (batch) for (const b of batch.buffers) b.destroy();
        batches.delete(owner);
    }

    // Explicit diagnostic. No readbacks or CPU copies of selected IDs on the draw path.
    async function selection(index = 0) {
        const last = Number.isInteger(index) && plan?.list[index];
        if (!last || failed) throw Error('No submitted batch at this index');
        const size = 4 + last.visible.size;
        const staging = device.createBuffer({size, usage:usage.COPY_DST | usage.MAP_READ});
        try {
            const encoder = device.createCommandEncoder();
            encoder.copyBufferToBuffer(last.indirect, 4, staging, 0, 4);
            encoder.copyBufferToBuffer(last.visible, 0, staging, 4, last.visible.size);
            device.queue.submit([encoder.finish()]);
            await staging.mapAsync(GPUMapMode.READ);
            const data = new Uint32Array(staging.getMappedRange());
            if (data[0] >= data.length) throw Error('Invalid GPU instance count');
            return data.slice(1, data[0]+1);
        } finally {
            staging.destroy();
        }
    }

    return {
        backend:'webgpu', upload, draw, release, selection,
        mode:() => failed ? 0 : 2,
        update(owner, first, records) {
            const batch = batches.get(owner);
            if (!batch || failed) return false;
            device.queue.writeBuffer(batch.items, first * 32, records);
            return true;
        },
        close() {
            for (const key of batches.keys()) release(key);
            view.destroy();
            depth?.destroy();
            color?.destroy();
            context.unconfigure();
            device.destroy();
        }
    };
}
