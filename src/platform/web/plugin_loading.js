// Loading compiled plugins in the browser build (docs/web.md "Plugins"), for Emscripten's --js-library. Written against
// Emscripten 7.0.5's src/lib/libdylink.js, whose _dlopen_js and _emscripten_dlopen_js it replaces. Each
// thread loads each plugin: the one that called dlopen first, the others when they catch up, the page's own thread with
// the second function.
addToLibrary({
  // With JSPI Emscripten makes this call one that suspends. A thread that starts after a plugin was loaded makes it from
  // plain JavaScript, which may not suspend, and ended with a SuspendError. The program and all its threads run in
  // workers, where a module can be compiled without suspending.
  _dlopen_js__async: false,
  _dlopen_js__deps: ['$dlopenInternal', '$LDSO', '$dlSetError', '$hailstoneMissingSymbols', '$hailstoneReachTable'],
  _dlopen_js: (handle) => {
    const firstLoad = !{{{ makeGetValue('handle', C_STRUCTS.dso.mem_allocated, 'i8') }}};
    if (firstLoad) {
      let missing;
      try {
        missing = hailstoneMissingSymbols(handle);
      } catch (e) {
        missing = String(e);
      }
      if (missing) {
        dlSetError(missing);
        return 0;
      }
    }
    hailstoneReachTable(handle);
    const loaded = dlopenInternal(handle, { loadAsync: false });
    if (!loaded) {
      // Emscripten keeps a library that failed as one being loaded. The next try would then "succeed" without loading
      // it, and every other thread would end the program when it could not catch up.
      const dso = LDSO.loadedLibsByHandle[handle];
      delete LDSO.loadedLibsByHandle[handle];
      if (dso) delete LDSO.loadedLibsByName[dso.name];
    }
    return loaded;
  },

  // Emscripten's own, after hailstoneReachTable.
  _emscripten_dlopen_js__deps: ['$dlopenInternal', '$callUserCallback', '$dlSetError', '$hailstoneReachTable'],
  _emscripten_dlopen_js: (handle, onsuccess, onerror, user_data) => {
    const failed = (e) => {
      dlSetError(`could not load ${UTF8ToString(handle + {{{ C_STRUCTS.dso.name }}})}: ${e}`);
      {{{ runtimeKeepalivePop() }}}
      callUserCallback({{{ makeDynCall('vpp', 'onerror') }}}, handle, user_data);
    };
    const loaded = () => {
      {{{ runtimeKeepalivePop() }}}
      callUserCallback({{{ makeDynCall('vpp', 'onsuccess') }}}, handle, user_data);
    };
    {{{ runtimeKeepalivePush() }}}
    hailstoneReachTable(handle);
    dlopenInternal(handle, { loadAsync: true }).then(loaded, failed);
  },

  // Each thread has a function table of its own, and a library's functions go to the same place in all of them. One that
  // failed after its place was made has left the first thread's table longer than the others', so a thread that catches
  // up brings its table to where the library starts.
  $hailstoneReachTable__deps: ['$wasmTable'],
  $hailstoneReachTable: (handle) => {
    if (!{{{ makeGetValue('handle', C_STRUCTS.dso.mem_allocated, 'i8') }}}) return; // the first to load it
    if (!{{{ makeGetValue('handle', C_STRUCTS.dso.table_size, 'i32') }}}) return;
    const base = {{{ makeGetValue('handle', C_STRUCTS.dso.table_addr, '*') }}};
    if (wasmTable.length < base) wasmTable.grow(base - wasmTable.length);
  },

  // What the plugin needs and the client does not have, as text ('' when nothing). Emscripten would load it and throw at
  // the first call, or read address 0.
  $hailstoneMissingSymbols__deps: ['$getDylinkMetadata', '$isSymbolDefined'],
  $hailstoneMissingSymbols: (handle) => {
    const data = {{{ makeGetValue('handle', C_STRUCTS.dso.file_data, '*') }}};
    const size = {{{ makeGetValue('handle', C_STRUCTS.dso.file_data_size, '*') }}};
    const binary = HEAPU8.slice(data, data + size);
    const module = new WebAssembly.Module(binary);
    const own = new Set(WebAssembly.Module.exports(module).map((e) => e.name));
    const { weakImports } = getDylinkMetadata(binary);
    const missing = WebAssembly.Module.imports(module)
      .filter((i) => i.module.startsWith('GOT.') || i.kind === 'function' || i.kind === 'tag')
      .map((i) => i.name)
      .filter((name) => !own.has(name) && !weakImports.has(name) && !isSymbolDefined(name));
    return missing.length ? `undefined symbol: ${[...new Set(missing)].slice(0, 5).join(', ')}` : '';
  },
});
