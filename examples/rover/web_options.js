// Let a normal browser tab select the same drawing options as the native command line.
if (typeof window !== 'undefined') {
    const query = new URLSearchParams(window.location.search);
    const args = [...(Module['arguments'] || [])];
    if (query.get('dogeos') === 'offline') args.push('--dogeos-offline');
    if (query.get('multiplayer') === '1') args.push('--multiplayer');
    if (query.get('join') === '1') args.push('--join');
    if (query.get('rewind') === '1') args.push('--rewind');
    if (query.get('camera_motion') === '1') args.push('--camera-motion');
    if (query.get('meshlets') === '1') args.push('--meshlets');
    const vehicle = query.get('vehicle');
    if (vehicle === 'classic' || vehicle === 'cybertruck') args.push('--vehicle=' + vehicle);
    if (query.get('grayscale') === '1') args.push('--grayscale');
    if (query.get('probe-bounce') === '1') args.push('--probe-bounce');
    if (query.get('baked-bounce') === '1') args.push('--baked-bounce');
    if (query.get('live-bounce') === '1') args.push('--live-bounce');
    if (query.get('local-reflections') === '1') args.push('--local-reflections');
    const planar = query.get('planar');
    if (planar === '1') args.push('--planar');
    else if (planar && /^[a-z]+$/.test(planar)) args.push('--planar=' + planar);
    if (query.get('ibl') === '1') args.push('--ibl');
    if (query.get('hybrid-reflections') === '1') args.push('--hybrid-reflections');
    if (query.get('wet-track') === '1') args.push('--wet-track');
    if (query.get('warm-detail') === '1') args.push('--warm-detail');
    if (query.get('grain') === '1') args.push('--grain');
    const preset = query.get('lod');
    if (['lean', 'full', 'predict'].includes(preset)) args.push('--lod=' + preset);
    if (query.get('lod-run') === '1') args.push('--lod-run');
    if (query.has('lod-frame')) args.push('--lod-frame=' + query.get('lod-frame').slice(0, 4));
    const quality = query.get('quality');
    if (['auto120', 'auto60', 'low', 'high'].includes(quality)) args.push('--quality=' + quality);
    Module['arguments'] = args;
}
