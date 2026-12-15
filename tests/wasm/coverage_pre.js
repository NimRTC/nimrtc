// tests/wasm/coverage_pre.js -- Emscripten pre-js for wasm coverage.
//
// The LLVM profile runtime writes its `.profraw` file at process exit, but
// in a wasm build that happens inside Emscripten's MEMFS -- an in-memory
// filesystem that disappears with the process.  This pre-js mounts the host
// directory given by NIMRTC_COV_DIR (a real directory, passed through the
// environment by tools/wasm_coverage.*) at /cov inside the wasm FS and points
// LLVM_PROFILE_FILE there, so the profile lands on the host disk.
//
// It needs -lnodefs.js (NODEFS is not part of the default library set); the
// wasm test targets link it when NIMRTC_WASM_COVERAGE is on.
Module.preRun = Module.preRun || [];
Module.preRun.push(function () {
  try {
    // Emscripten only copies a whitelist of host variables into ENV, so
    // read the host process environment directly when it exists.
    var dir =
      (typeof process !== 'undefined' && process.env && process.env.NIMRTC_COV_DIR) ||
      ENV['NIMRTC_COV_DIR'];
    if (!dir) {
      console.error('coverage_pre: NIMRTC_COV_DIR is not set');
      return;
    }
    var path = require('path');
    FS.mkdir('/cov');
    FS.mount(NODEFS, { root: path.resolve(dir) }, '/cov');
    ENV['LLVM_PROFILE_FILE'] = '/cov/nimrtc-%p.profraw';
  } catch (e) {
    console.error('coverage_pre: cannot mount the coverage directory:', e);
  }
});
