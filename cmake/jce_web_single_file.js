// Link-time Emscripten hook for the standalone HTML loader. A split module
// retains its locator for subsequent loads. Other locator types stay intact.
if (SINGLE_FILE && !SPLIT_MODULE && !MINIMAL_RUNTIME && !SOURCE_PHASE_IMPORTS && !WASM_ESM_INTEGRATION && !WASM2JS) {
  addAtInit(`if (ArrayBuffer.isView(wasmBinaryFile)) wasmBinaryFile = undefined;`);
}
