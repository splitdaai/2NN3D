// Linked only with nn3d_dogeos_web. The page gets closures, never a Wasm pointer or heap view.
addToLibrary({
  $dogeosBinding: null,
  dogeos_web_attach__deps: ['$dogeosBinding', '$withStackSave', '$stringToUTF8OnStack',
                            'dogeos_web_begin', 'dogeos_web_progress', 'dogeos_web_finish',
                            'dogeos_set_item'],
  dogeos_web_attach(session, playerLimit, addressLength, itemLimit) {
    const host = Module['dogeos'];
    if (!host || dogeosBinding || typeof host.attach !== 'function' ||
        typeof host.detach !== 'function') return 0;
    const binding = { session, host };
    function begin() {
      if (dogeosBinding !== binding) return null;
      const id = _dogeos_web_begin(session);
      if (!id) return null;
      function progress(chain, value) {
        if (dogeosBinding !== binding) return false;
        return withStackSave(() =>
          _dogeos_web_progress(session, id, chain, stringToUTF8OnStack(value)) === 0);
      }
      return {
        connected(address, chain) {
          return Number.isInteger(chain) && chain > 0 && chain <= 0xffffffff &&
            typeof address === 'string' && address.length === addressLength &&
            /^0x[0-9a-fA-F]+$/.test(address) && progress(chain, address);
        },
        signedIn(player) {
          return typeof player === 'string' && player.length <= playerLimit &&
            /^[a-zA-Z0-9_-]+$/.test(player) && progress(0, player);
        },
        item(value) {
          if (dogeosBinding !== binding || typeof value !== 'string' ||
              value.length > itemLimit || !/^[a-zA-Z0-9_-]*$/.test(value)) return false;
          return withStackSave(() =>
            _dogeos_set_item(session, id, stringToUTF8OnStack(value)) === 0);
        },
        finish(reason) {
          if (dogeosBinding !== binding || typeof reason !== 'string' ||
              reason.length > 16 || !/^[a-z]+$/.test(reason)) return false;
          return withStackSave(() =>
            _dogeos_web_finish(session, id, stringToUTF8OnStack(reason)) === 0);
        }
      };
    }
    // No callbacks can begin until attach returns and C initializes the session.
    host.attach(begin);
    dogeosBinding = binding;
    return 1;
  },
  dogeos_web_detach__deps: ['$dogeosBinding'],
  dogeos_web_detach(session) {
    if (dogeosBinding?.session !== session) return;
    const host = dogeosBinding.host;
    dogeosBinding = null;
    host.detach();
  }
});
