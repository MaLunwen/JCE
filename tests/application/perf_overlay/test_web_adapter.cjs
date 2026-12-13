/* Execute the production EM_JS bodies against counted DOM/canvas boundaries.
 * This checks adapter behavior, not browser painting or font rasterization. */
'use strict';
const fs = require('node:fs');
const vm = require('node:vm');

let checks = 0;
let failures = 0;
const failedChecks = new Set();
function check(value, description) {
    checks++;
    if (!value) {
        failures++;
        failedChecks.add(description);
        process.stderr.write('FAIL web adapter: ' + description + '\n');
    }
}
function near(a, b) {
    return Number.isFinite(a) && Math.abs(a - b) <= 0.0001 * Math.max(1, Math.abs(b));
}

async function main() {
    if (process.argv.length < 3 || process.argv.length > 4 ||
        (process.argv[3] && process.argv[3] !== '--double-dpr')) {
        throw new Error('usage: node test_web_adapter.cjs owner.h [--double-dpr]');
    }
    let source = fs.readFileSync(process.argv[2], 'utf8');
    const mutant = process.argv[3] === '--double-dpr';
    if (mutant) {
        const anchor = "el.style.width=(352*scale)+'px';";
        if (source.split(anchor).length !== 2) throw new Error('Expected one actual CSS width wire');
        source = source.replace(anchor, "el.style.width=(352*scale*dpr)+'px';");
    }

    let rect = {left: 12.25, top: 17.5, width: 1920, height: 1080};
    let contextFailure = false;
    let createdFonts = 0;
    let attachedFonts = 0;
    const contexts = [];
    function parent() {
        return {children: [], appendChild(el) {
            if (el.parentNode) el.remove();
            this.children.push(el);
            el.parentNode = this;
        }};
    }
    function canvas() {
        const c = {calls: []};
        for (const name of ['setTransform', 'clearRect', 'beginPath', 'moveTo',
            'arcTo', 'closePath', 'fill', 'drawImage', 'lineTo', 'stroke', 'fillText']) {
            c[name] = (...args) => c.calls.push({name, args, font: c.font});
        }
        c.measureText = text => ({width: text.length * 12});
        contexts.push(c);
        return {
            width: 300, height: 150, style: {}, attributes: {}, hidden: false,
            parentNode: null, context: c,
            setAttribute(name, value) { this.attributes[name] = value; },
            getContext(kind) { check(kind === '2d', '2D context request'); return contextFailure ? null : c; },
            remove() {
                if (this.parentNode) {
                    this.parentNode.children = this.parentNode.children.filter(child => child !== this);
                    this.parentNode = null;
                }
            }
        };
    }
    const game = {getBoundingClientRect: () => ({...rect})};
    const listeners = new Map();
    const windowPort = {
        devicePixelRatio: 1,
        addEventListener(name, callback, capture) {
            check(name === 'keydown' && capture === true, 'capture only keydown');
            listeners.set(callback, name);
        },
        removeEventListener(name, callback, capture) {
            check(name === 'keydown' && capture === true, 'remove same keydown listener');
            listeners.delete(callback);
        }
    };
    const documentPort = {
        body: parent(), fullscreenElement: null,
        createElement(name) { check(name === 'canvas', 'only canvas created'); return canvas(); },
        fonts: {add() { attachedFonts++; }}
    };
    const strings = new Map([[1000, '37'], [1100, '%']]);
    const sandbox = {
        Module: {canvas: game}, document: documentPort, window: windowPort,
        HEAPF32: new Float32Array(512), HEAPU8: new Uint8Array(2048),
        UTF8ToString: ptr => strings.get(ptr),
        FontFace: class {
            constructor(name, bytes) {
                createdFonts++;
                check(name === 'JCEUnispace' && bytes.byteLength === 4, 'embedded font bytes forwarded');
            }
            load() { return Promise.resolve(this); }
        }
    };
    const context = vm.createContext(sandbox);
    const parameters = {
        perf_overlay_web_keys: 'enabled', perf_overlay_web_close: '',
        perf_web_measure: 'extent', perf_web_begin: 'refresh,font,length,extent,scale',
        perf_web_text: 'x,y,size,rgb,value,unit', perf_web_graph: 'xy,count'
    };
    for (const [name, args] of Object.entries(parameters)) {
        const pattern = new RegExp('EM_JS\\([^,]+,\\s*' + name +
            ',\\s*\\([\\s\\S]*?\\),\\s*\\{([\\s\\S]*?)^\\}\\);', 'm');
        const match = source.match(pattern);
        if (!match) throw new Error('Missing production adapter: ' + name);
        vm.runInContext('globalThis.' + name + '=function(' + args + '){' + match[1] + '\n};',
            context, {filename: name + '.production.js'});
    }
    const extent = 32;
    const at = extent >> 2;
    const measure = () => sandbox.perf_web_measure(extent);
    const begin = (refresh, scale) => sandbox.perf_web_begin(refresh, 0, 4, extent, scale);
    const overlay = () => sandbox.Module.jcePerfCanvas;

    // The C fixture checks selection of scale. Here it is an explicit input:
    // changing CSS resolution must never apply a second layout or DPR policy.
    for (const [width, height] of [[320, 240], [1920, 1080], [3840, 2160], [7680, 4320]]) {
        rect = {...rect, width, height};
        for (const dpr of [1, 1.25, 1.5, 2, 3]) {
            windowPort.devicePixelRatio = dpr;
            for (const scale of [0.5, 0.62, 0.9, 1.2, 1.8, 3.6]) {
                check(measure() === 1, 'valid CSS extent accepted');
                check(sandbox.HEAPF32[at + 2] === width && sandbox.HEAPF32[at + 3] === height,
                    'measured CSS dimensions preserved');
                check(sandbox.HEAPF32[at + 4] === dpr, 'DPR forwarded once');
                check(begin(1, scale) === 2, 'requested cache refresh');
                const el = overlay();
                check(near(parseFloat(el.style.width), 352 * scale), 'CSS width independent of DPR and viewport');
                check(near(parseFloat(el.style.height), 236 * scale), 'CSS height independent of DPR and viewport');
                check(el.width === Math.round(352 * scale * dpr) && el.height === Math.round(236 * scale * dpr),
                    'backing store applies DPR exactly once');
                check(near(parseFloat(el.style.left), rect.left + 8 * scale) &&
                    near(parseFloat(el.style.top), rect.top + 8 * scale), 'position follows measured CSS origin');
                check(el.labels.width === el.width && el.labels.height === el.height, 'label cache dimensions match');
                check(el.hidden === false && el.parentNode === documentPort.body, 'visible overlay attached');
                check(el.style.cssText.includes('pointer-events:none'), 'overlay does not capture pointer input');
            }
        }
    }
    check(begin(1, 0.9) === 2, 'explicit refresh after large proportional scale');
    check(begin(0, 0.9) === 1, 'same scale and DPR reuse labels');
    windowPort.devicePixelRatio = 2;
    measure();
    check(begin(0, 0.9) === 2, 'DPR change invalidates labels');
    check(begin(0, 0.9) === 1, 'DPR cache stabilizes');
    check(begin(0, 0.62) === 2, 'scale change invalidates labels');
    check(begin(0, 0.62) === 1, 'scale cache stabilizes');
    rect = {...rect, left: 31.5, top: 45.25};
    measure();
    check(begin(0, 0.62) === 1, 'moving origin preserves label cache');
    check(near(parseFloat(overlay().style.left), 31.5 + 8 * 0.62), 'moved CSS origin used');
    await Promise.resolve();
    check(createdFonts === 1 && attachedFonts === 1, 'font is loaded and attached once');

    const layer = overlay().labels.context;
    layer.calls.length = 0;
    sandbox.perf_web_text(11, 8, 24, 0x2e9762, 1000, 1100);
    const text = layer.calls.filter(call => call.name === 'fillText');
    check(text.length === 2 && text[0].args.join(',') === '37,11,8', 'value forwarded in design coordinates');
    check(text[1].args.join(',') === '%,36,9' && near(parseFloat(text[1].font), 13.2),
        'unit uses measured width and existing relative font size');
    const xy = 256;
    sandbox.HEAPF32.set([14, 210, 30, 190, 258, 177], xy >> 2);
    const front = overlay().context;
    front.calls.length = 0;
    sandbox.perf_web_graph(xy, 3);
    check(front.calls.filter(call => call.name === 'drawImage').length === 1, 'graph composites labels');
    check(front.calls.filter(call => call.name === 'lineTo').length === 2, 'complete submitted graph read');
    check(front.calls.find(call => call.name === 'moveTo').args.join(',') === '14,210', 'graph starts at C design point');
    check(front.calls.filter(call => call.name === 'lineTo')[1].args.join(',') === '258,177', 'graph ends at C design point');
    front.calls.length = 0;
    sandbox.perf_web_graph(xy, 1);
    check(!front.calls.some(call => call.name === 'stroke'), 'short graph only composites labels');

    const fullscreenParent = parent();
    documentPort.fullscreenElement = fullscreenParent;
    check(measure() === 1 && begin(0, 0.62) > 0 && overlay().parentNode === fullscreenParent,
        'fullscreen wrapper keeps DOM path');
    documentPort.fullscreenElement = game;
    check(measure() === 0 && overlay().hidden, 'fullscreen game canvas hides DOM path for native fallback');
    documentPort.fullscreenElement = null;
    for (const invalid of [0, -1, NaN, Infinity]) {
        rect = {...rect, width: invalid};
        overlay().hidden = false;
        check(measure() === -1 && overlay().hidden, 'invalid CSS width hides obsolete canvas');
    }
    rect = {...rect, width: 1920, height: 1080};
    for (const invalid of [0, -1, NaN, Infinity, undefined]) {
        windowPort.devicePixelRatio = invalid;
        check(measure() === 1 && sandbox.HEAPF32[at + 4] === 1, 'invalid DPR falls back to one');
    }
    contextFailure = true;
    check(begin(1, 0.9) === 0 && overlay().hidden, 'missing canvas context hides DOM path before native fallback');
    contextFailure = false;
    sandbox.Module.canvas = null;
    check(measure() === 0 && overlay().hidden, 'missing game canvas uses native fallback');
    sandbox.Module.canvas = game;
    delete sandbox.document;
    check(measure() === 0, 'worker without document uses native fallback');
    sandbox.document = documentPort;
    delete sandbox.window;
    check(measure() === 0, 'missing window uses native fallback');
    sandbox.window = windowPort;

    sandbox.perf_overlay_web_keys(1);
    sandbox.perf_overlay_web_keys(1);
    check(listeners.size === 1, 'key enable is idempotent');
    const key = sandbox.Module.jcePerfKey;
    let prevented = 0;
    key({code: 'F3', preventDefault() { prevented++; }});
    for (const modifier of ['altKey', 'ctrlKey', 'metaKey', 'shiftKey']) {
        key({code: 'F3', [modifier]: true, preventDefault() { prevented++; }});
    }
    key({code: 'F2', preventDefault() { prevented++; }});
    check(prevented === 1, 'only unmodified F3 prevents browser default');
    sandbox.perf_overlay_web_keys(0);
    check(listeners.size === 0 && !sandbox.Module.jcePerfKey, 'key disable releases listener');
    const old = overlay();
    sandbox.perf_overlay_web_close();
    check(!sandbox.Module.jcePerfCanvas && old.parentNode === null, 'close removes overlay');
    // A negative control succeeds only for its intended assertion failures.
    // Setup/extraction exceptions remain errors, never expected test failures.
    const accepted = mutant ? failures > 0 && failedChecks.size === 1 &&
        failedChecks.has('CSS width independent of DPR and viewport') : failures === 0;
    process.stdout.write('PERF_OVERLAY_WEB_ADAPTER: ' + (accepted ? 'PASS' : 'FAIL') +
        ' checks=' + checks + ' failures=' + failures + ' double_dpr=' + (mutant ? 1 : 0) + '\n');
    process.exitCode = accepted ? 0 : 1;
}
main().catch(error => {
    process.stderr.write(String(error.stack || error) + '\n');
    process.exitCode = 2;
});
