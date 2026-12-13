// Pack the standalone Emscripten HTML without changing the decoded WebAssembly.
// Usage: node jce_compact_web.cjs INPUT.html OUTPUT.html EMSCRIPTEN_ROOT
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const assert = require('node:assert/strict');

// MiniLZ4's fast encoder stores positions in a signed 16-bit table. The
// offline encoder can use larger base64-aligned blocks while retaining
// the decoder's unsigned 16-bit maximum match distance.
const fastBlockLimit = 32766;
const blockSize = 16 * fastBlockLimit;
const matchWindow = 65535;

function makeBlockDecoder(decode64, inflate, length, stride) {
    let scratch;
    return function decode(text, target) {
        if (!target.length) throw Error('Unexpected embedded module block');
        const compressed = text[0] === '!';
        const encoded = compressed ? text.slice(1) : text;
        let bytes;
        if (typeof target.setFromBase64 === 'function') {
            if (compressed && !scratch) scratch = new Uint8Array(Math.min(length, stride));
            const destination = compressed ? scratch : target;
            const result = destination.setFromBase64(encoded);
            if (result.read !== encoded.length || (!compressed && result.written !== target.length))
                throw Error('Incomplete embedded module block');
            if (compressed) bytes = destination.subarray(0, result.written);
        } else {
            bytes = decode64(encoded);
            if (!compressed) {
                if (bytes.length !== target.length) throw Error('Invalid embedded module block');
                target.set(bytes);
            }
        }
        if (compressed && inflate(bytes, target) !== target.length)
            throw Error('Invalid compressed module block');
    };
}

function unpack(decode, length, stride, blocks) {
    const moduleBytes = new Uint8Array(length);
    let offset = 0;
    for (const text of blocks) {
        const target = moduleBytes.subarray(offset, offset + stride);
        decode(text, target);
        offset += target.length;
    }
    if (offset !== length) throw Error('Incomplete embedded module');
    return moduleBytes;
}

function instantiatePacked(decode, length, stride, blocks, imports) {
    let offset = 0;
    const stream = new ReadableStream({
        pull(controller) {
            const block = blocks.next();
            if (block.done) {
                if (offset !== length) throw Error('Incomplete embedded module');
                controller.close();
                return;
            }
            const bytes = new Uint8Array(Math.min(length - offset, stride));
            decode(block.value, bytes);
            offset += bytes.length;
            controller.enqueue(bytes);
        },
    });
    const response = new Response(stream, {headers: {'Content-Type': 'application/wasm'}});
    return WebAssembly.compileStreaming(response).then(async module => ({
        module, instance: await WebAssembly.instantiate(module, imports),
    }));
}

// The shell opts into document ownership by placing <!--JCE_WASM_BLOCKS-->
// before its executable script. Leave the data readable for repeated module
// initialization. Each block is decoded on demand, outside the script constants.
function* documentBlocks(id) {
    const element = document.getElementById(id);
    if (!element) throw Error('Missing embedded module data');
    const data = element.textContent;
    let pos = 0;
    while (pos < data.length) {
        if (data[pos++] !== '"') throw Error('Invalid embedded module block');
        const end = data.indexOf('"',pos);
        if (end < pos) throw Error('Unterminated embedded module block');
        yield data.slice(pos,end);
        pos = end+1;
        if (pos < data.length && (data[pos++] !== ',' || pos === data.length))
            throw Error('Invalid module block separator');
    }
}

// Offline bounded-chain LZ4 encoder. The standalone player keeps the stock decoder.
function makeBlockEncoder(stride) {
    const head = new Int32Array(1 << 15);
    const prev = new Int32Array(stride);
    return function encode(bytes, out) {
        head.fill(-1);
        const matchLimit = bytes.length - 5;
        const lastStart = bytes.length - 12;
        let input = 0, anchor = 0, written = 0;
        function insert(pos) {
            const key = Math.imul(bytes.readUInt32LE(pos), 0x9e3779b1) >>> 17;
            const previous = head[key];
            prev[pos] = previous;
            head[key] = pos;
            return previous;
        }
        function lengthExtension(n) {
            while (n >= 255) {
                out[written++] = 255;
                n -= 255;
            }
            out[written++] = n;
        }
        function literals(end, matchCode) {
            const n = end - anchor;
            out[written++] = (Math.min(n, 15) << 4) | Math.min(matchCode, 15);
            if (n >= 15) lengthExtension(n - 15);
            bytes.copy(out, written, anchor, end);
            written += n;
        }
        while (input <= lastStart) {
            let best = 3, distance = 0, candidate = insert(input);
            const word = bytes.readUInt32LE(input);
            for (let probes = 0; candidate >= 0 && input - candidate <= matchWindow && probes < 64; ++probes) {
                if (bytes[candidate + best] === bytes[input + best] &&
                    bytes.readUInt32LE(candidate) === word) {
                    let n = 4;
                    while (input + n < matchLimit && bytes[candidate + n] === bytes[input + n]) ++n;
                    if (n > best) {
                        best = n;
                        distance = input - candidate;
                        if (input + n === matchLimit) break;
                    }
                }
                candidate = prev[candidate];
            }
            if (!distance) {
                ++input;
                continue;
            }
            literals(input, best - 4);
            out.writeUInt16LE(distance, written);
            written += 2;
            if (best >= 19) lengthExtension(best - 19);
            const next = input + best;
            for (++input; input < next && input <= lastStart; ++input) insert(input);
            input = anchor = next;
        }
        literals(bytes.length, 0);
        return written;
    };
}

function writeBootstrap(write, tail, deviceDecoder, length, id) {
    // Only replace the known non-modular Emscripten bootstrap. The shell slot
    // and the unmodified receive step also preserve other loader shapes.
    const prepare = 'wasmBinaryFile??=findWasmBinary();var result=await instantiateAsync(wasmBinary,wasmBinaryFile,info);';
    const marker = prepare + 'var exports=receiveInstantiationResult(result);';
    const at = id ? tail.indexOf(marker) : -1;
    if (at < 0 || tail.indexOf(marker, at + 1) >= 0) {
        write(tail);
        return;
    }
    const blocks = '('+documentBlocks.toString()+')("'+id+'")';
    const call = '('+instantiatePacked.toString()+')('+deviceDecoder+','+length+','+blockSize+','+blocks+',info)';
    write(tail.subarray(0, at));
    write('var result;if(!wasmBinary&&wasmBinaryFile==null&&typeof WebAssembly.compileStreaming==="function"'+
        '&&typeof ReadableStream==="function"&&typeof Response==="function"){try{result=await '+call+
        '}catch(reason){err("failed to asynchronously prepare wasm: "+reason);abort(reason)}}else{'+
        prepare.replace('var result','result')+'}');
    write(tail.subarray(at+prepare.length));
}

function compact(input, output, emscripten) {
    const codecPath = path.resolve(emscripten, 'third_party/mini-lz4.js');
    globalThis.assert = assert.ok; // Emscripten's host-side codec assertion hook.
    const codec = require(codecPath);
    const license = fs.readFileSync(codecPath, 'utf8').match(/^\/\*[\s\S]*?\*\//)?.[0];
    assert(license && license.includes('Permission is hereby granted'));
    const html = fs.readFileSync(input);
    const call = 'base64Decode("';
    const marker = call + 'AGFzbQEAAA';
    const start = html.indexOf(marker);
    assert(start >= 0 && html.indexOf(marker, start + 1) < 0,
           'Expected one Emscripten single-file base64Decode module');
    const payload = start + call.length;
    const end = html.indexOf('"', payload);
    assert(end > payload && html[end+1] === 41 && (end-payload)%4 === 0);
    const length = (end-payload)/4*3 - Number(html[end-1] === 61) - Number(html[end-2] === 61);
    const slot = '<!--JCE_WASM_BLOCKS-->';
    const slotAt = html.indexOf(slot);
    const id = 'jce-embedded-wasm-blocks';
    if (slotAt >= 0) {
        assert(slotAt < start && html.indexOf(slot,slotAt+slot.length)<0 && !html.includes(id),
               'Expected one unambiguous embedded module slot before the runtime');
    }
    const work = Buffer.alloc(codec.compressBound(blockSize));
    const denseWork = Buffer.alloc(work.length);
    const encodeDense = makeBlockEncoder(blockSize);
    const check = Buffer.alloc(blockSize);
    const tmp = output + '.' + crypto.randomUUID() + '.tmp';
    const fd = fs.openSync(tmp, 'wx');
    let count = 0;
    try {
        try {
            const write = data => fs.writeFileSync(fd, data);
            const deviceDecoder = '('+makeBlockDecoder.toString()+')(base64Decode,('+codec.uncompress.toString()+'),'+
                length+','+blockSize+')';
            const decoder = '('+license+'\n('+unpack.toString()+')('+deviceDecoder+','+length+','+blockSize+',';
            if (slotAt >= 0) {
                write(html.subarray(0,slotAt));
                write('<script type="application/octet-stream" id="'+id+'" data-length="'+length+'" data-stride="'+blockSize+'">');
            } else {
                write(html.subarray(0,start));
                write(decoder+'[');
            }
            for (let at = payload; at < end; at += blockSize/3*4) {
                const text = html.toString('ascii', at, Math.min(at+blockSize/3*4,end));
                const bytes = Buffer.from(text,'base64');
                assert.equal(bytes.toString('base64'), text, 'Invalid embedded module encoding');
                const fastSize = bytes.length <= fastBlockLimit ? codec.compress(bytes,work) : 0;
                const denseSize = encodeDense(bytes,denseWork);
                const useDense = fastSize <= 0 || denseSize < fastSize;
                const size = useDense ? denseSize : fastSize;
                if (1 + 4 * Math.ceil(size / 3) < text.length) {
                    const packed = (useDense ? denseWork : work).subarray(0,size);
                    assert.equal(codec.uncompress(packed,check), bytes.length);
                    assert(bytes.equals(check.subarray(0,bytes.length)), 'Module failed block round-trip');
                    write((count ? ',' : '')+'"!'+packed.toString('base64')+'"');
                } else write((count ? ',' : '')+'"'+text+'"');
                count++;
            }
            if (slotAt >= 0) {
                write('</script>');
                write(html.subarray(slotAt+slot.length,start));
                write(decoder+'('+documentBlocks.toString()+')("'+id+'")))');
            } else {
                write(']))');
            }
            writeBootstrap(write, html.subarray(end+2), deviceDecoder, length, slotAt >= 0 ? id : null);
        } finally { fs.closeSync(fd); }
        if (fs.statSync(tmp).size >= html.length) {
            if (path.resolve(input) !== path.resolve(output)) fs.copyFileSync(input, tmp);
            else return;
        }
        fs.renameSync(tmp,output);
    } finally { fs.rmSync(tmp,{force:true}); }
    console.log(JSON.stringify({inputBytes:html.length,outputBytes:fs.statSync(output).size,wasmBytes:length,blocks:count}));
}

if (require.main === module) {
    const [input, output, emscripten] = process.argv.slice(2);
    if (!emscripten) throw Error('Usage: node jce_compact_web.cjs INPUT.html OUTPUT.html EMSCRIPTEN_ROOT');
    compact(input,output,emscripten);
}
