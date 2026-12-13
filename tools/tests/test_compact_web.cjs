// Run with node tools/tests/test_compact_web.cjs EMSCRIPTEN_ROOT.
'use strict';
const assert = require('node:assert/strict');
const {execFileSync} = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const vm = require('node:vm');
const {createHash} = require('node:crypto');
const emscripten = process.argv[2];
assert(emscripten, 'An Emscripten installation with MiniLZ4 is required');
const packer = path.resolve(__dirname,'../../cmake/jce_compact_web.cjs');
const header = Buffer.from([0,97,115,109,1,0,0,0]);
const slot = '<!--JCE_WASM_BLOCKS-->';
const stride = 524256;
function customSection(body) {
    const preamble = [0];
    let size = body.length + 1;
    while (size >= 128) {
        preamble.push((size & 127) | 128);
        size >>>= 7;
    }
    preamble.push(size,0);
    return Buffer.concat([header,Buffer.from(preamble),body]);
}
// A valid module spanning compressed, raw and short final blocks.
const body = Buffer.concat([Buffer.alloc(stride*2),createHash('shake256',{outputLength:stride*2+71}).update('jce compact web test').digest()]);
const moduleBytes = customSection(body);
assert(WebAssembly.validate(moduleBytes));
const dir = fs.mkdtempSync(path.join(os.tmpdir(),'jce-web-pack-'));
const input = path.join(dir,'input.html'), output = path.join(dir,'output.html');
function run(bytes,marker,linked=false) {
    let script = 'function load(){return base64Decode("'+bytes.toString('base64')+'")}';
    if (linked) {
        script += 'var wasmBinary,wasmBinaryFile;const findWasmBinary=load;'+
            'const receiveInstantiationResult=r=>r.instance;'+
            'const instantiateAsync=(unused,file,imports)=>WebAssembly.instantiate(file,imports);'+
            'const err=()=>{};const abort=error=>{throw error};'+
            'async function boot(info){wasmBinaryFile??=findWasmBinary();'+
            'var result=await instantiateAsync(wasmBinary,wasmBinaryFile,info);'+
            'var exports=receiveInstantiationResult(result);wasmBinaryFile=undefined;return exports}';
    }
    fs.writeFileSync(input,'<!doctype html>'+marker+'<script>'+script+'</script>');
    execFileSync(process.execPath,[packer,input,output,emscripten],{stdio:'pipe'});
    return fs.readFileSync(output,'utf8');
}
try {
    for (const marker of ['',slot]) {
        const html = run(moduleBytes,marker);
        const data = html.match(/<script type="application\/octet-stream" id="([^"]+)"[^>]*>([^<]*)<\/script>/);
        assert.equal(Boolean(data),Boolean(marker));
        const script = html.match(/<script>([^]*?)<\/script>/)[1];
        const bindings = {base64Decode:text=>Uint8Array.from(Buffer.from(text,'base64'))};
        if (data) {
            assert(data[2].includes('"!') && data[2].split(',').some(s=>s[1]!=='!'));
            assert(!script.includes(data[2].split(',')[0]));
            bindings.document = {getElementById:id=>id===data[1] ? {textContent:data[2]} : null};
        }
        const load = vm.runInNewContext(script+'; load',bindings);
        for (let i=0;i<2;i++) assert.deepEqual(Buffer.from(load()),moduleBytes);
        if (data) {
            const writes = [];
            class DirectBytes extends Uint8Array {
                setFromBase64(encoded) {
                    const bytes = Buffer.from(encoded,'base64');
                    const written = Math.min(bytes.length,this.length);
                    this.set(bytes.subarray(0,written));
                    writes.push(this.buffer);
                    return {read:written === bytes.length ? encoded.length : 0,written};
                }
            }
            const direct = vm.runInNewContext(script+'; load',{...bindings,Uint8Array:DirectBytes,
                base64Decode:()=>{ throw Error('Unexpected temporary block allocation'); }});
            assert.deepEqual(Buffer.from(direct()),moduleBytes);
            assert.equal(new Set(writes).size,2,'One module buffer and one reusable compressed-block buffer');
            bindings.document.getElementById = () => ({textContent:data[2]+','});
            assert.throws(load,/separator/);
        }
    }
    // Several distinct records share their first four bytes. Looking beyond the
    // most recent candidate should beat the stock encoder on this valid module.
    const records = createHash('shake256',{outputLength:32766}).update('repeat prefix').digest();
    const recordSize = 13;
    for (let i = 2048; i + recordSize < records.length; i += recordSize) {
        const source = 32 + ((i * 7 + (i >> 8)) % 11) * recordSize;
        records.copy(records,i,source,source+recordSize);
        records.writeUInt32LE(12345,i);
        records[i+recordSize-2] = i >> 8;
    }
    const sectionLength = records.length - 12;
    records.set([...header,0,(sectionLength & 127) | 128,
        ((sectionLength >> 7) & 127) | 128,sectionLength >> 14,0]);
    assert(WebAssembly.validate(records));
    const packed = run(records,slot).match(/data-stride="524256">"!(.*?)"<\/script>/)[1];
    globalThis.assert = assert.ok;
    const codec = require(path.resolve(emscripten,'third_party/mini-lz4.js'));
    const scratch = Buffer.alloc(codec.compressBound(records.length));
    const fastSize = codec.compress(records,scratch);
    assert(fastSize > 0 && packed.length < 4 * Math.ceil(fastSize / 3));
    assert.equal(codec.uncompress(Buffer.from(packed,'base64'),scratch),records.length);
    assert.deepEqual(scratch.subarray(0,records.length),records);
    // Reuse an incompressible prefix at a distance beyond the signed offset
    // range. The writer and the shipped decoder must agree on all 16 bits.
    const distant = createHash('shake256',{outputLength:65532}).update('long offset').digest();
    distant.set([...header,0,0xf0,0xff,0x03,0]); // section size = stride - 12
    distant.copy(distant,48000,1024,16024);
    assert(WebAssembly.validate(distant));
    const wideBlock = run(distant,slot).match(/data-stride="524256">"!(.*?)"<\/script>/)[1];
    const wideBytes = Buffer.from(wideBlock,'base64');
    assert(wideBytes.length < distant.length - 14000);
    const unpacked = Buffer.alloc(distant.length);
    assert.equal(codec.uncompress(wideBytes,unpacked),distant.length);
    assert.deepEqual(unpacked,distant);
    // A candidate outside the unsigned 16-bit window must be skipped.
    const oldBytes = createHash('shake256',{outputLength:100000}).update('expired match').digest();
    oldBytes.copy(oldBytes,80000,300,11000);
    oldBytes.fill(0,30000,40000); // Ensure the packer exercises its compressed output.
    const expired = customSection(oldBytes);
    const expiredHtml = run(expired,slot);
    const expiredData = expiredHtml.match(/data-stride="524256">([^<]+)<\/script>/)[1];
    const expiredLoad = vm.runInNewContext(
        expiredHtml.match(/<script>([^]*?)<\/script>/)[1]+'; load',
        {document:{getElementById:()=>({textContent:expiredData})},base64Decode:v=>Uint8Array.from(Buffer.from(v,'base64'))},
    );
    assert.deepEqual(Buffer.from(expiredLoad()),expired);
    const tiny = run(header,slot);
    assert.equal(tiny,fs.readFileSync(input,'utf8'),'Keep the smaller original HTML');
    const old = fs.readFileSync(output);
    assert.throws(()=>run(moduleBytes,slot+slot));
    assert.deepEqual(fs.readFileSync(output),old,'Failed packing must preserve the destination');
    async function testStreaming() {
        const linked=run(moduleBytes,slot,true);
        const data=linked.match(/data-stride="524256">([^<]+)<\/script>/)[1];
        let textContent=data;
        const script=linked.match(/<script>([^]*?)<\/script>/)[1];
        for (const streaming of [true,false]) {
            const counts={stream:0,module:0,bytes:0};
            const WebAssemblyApi={
                instantiate(input,imports) {
                    if(input instanceof WebAssembly.Module) counts.module++;
                    else counts.bytes+=input.byteLength;
                    return WebAssembly.instantiate(input,imports);
                },
            };
            if(streaming) WebAssemblyApi.compileStreaming=async response=>{
                counts.stream++;
                assert.equal(response.headers.get('Content-Type'),'application/wasm');
                return WebAssembly.compileStreaming(response);
            };
            const boot=vm.runInNewContext(script+'; boot',{
                WebAssembly:WebAssemblyApi,Response,ReadableStream,
                document:{getElementById:()=>({textContent})},
                base64Decode:v=>Uint8Array.from(Buffer.from(v,'base64')),
            });
            for(let i=0;i<2;i++) assert(await boot({}) instanceof WebAssembly.Instance);
            assert.deepEqual(counts,streaming?{stream:2,module:2,bytes:0}:
                {stream:0,module:0,bytes:2*moduleBytes.length});
            if(streaming) {
                textContent=data+',';
                await assert.rejects(boot({}),/separator/);
                textContent=data;
            }
        }
        console.log('Compact Web legacy, document, streaming, repeat, malformed and size-fallback checks passed.');
    }
    testStreaming().catch(error=>{console.error(error);process.exitCode=1;});
} finally {
    for (const file of [input,output]) if (fs.existsSync(file)) fs.unlinkSync(file);
    fs.rmdirSync(dir);
}
