// Drive the actual Wasm imports, retaining old closures across retries and storage reuse.
addToLibrary({
  test_install() {
    Module.dogeos = {
      attach(begin) { this.begin = begin; },
      detach() { this.oldBegin = this.begin; }
    };
  },
  test_cancel() {
    const host = Module.dogeos;
    const first = host.begin();
    host.old = first;
    return Number(first && !host.begin() && first.finish('cancelled') && !host.begin());
  },
  test_finish__deps: ['$UTF8ToString'],
  test_finish(reason, signedIn) {
    const ticket = Module.dogeos.begin();
    if (!ticket || (signedIn && !ticket.signedIn('player_7'))) return 0;
    return Number(ticket.finish(UTF8ToString(reason)));
  },
  test_sign_in() {
    const host = Module.dogeos;
    const next = host.begin();
    const address = '0x' + 'a'.repeat(40);
    const valid = next && !host.old.signedIn('late') &&
      !next.connected(address, 4294967297) && !next.connected(address, 0) &&
      !next.connected('0x' + 'a'.repeat(39) + '\0', 1) && next.connected(address, 1) &&
      !next.signedIn('a'.repeat(65)) && !next.signedIn('x\0y') &&
      !next.item('before') && next.signedIn('player_7') && !next.finish('cancelled') &&
      !host.old.item('stale') && !next.item('a'.repeat(33)) && !next.item('x\0y') &&
      next.item('') && next.item('item_1');
    host.old = next;
    return Number(valid);
  },
  test_reuse() {
    const host = Module.dogeos;
    return Number(!host.oldBegin() && !host.old.finish('logout') && !host.old.item('late') &&
                  host.begin() !== null);
  }
});
