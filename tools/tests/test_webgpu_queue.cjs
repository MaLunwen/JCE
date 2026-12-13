// Unit checks for the same browser callbacks compiled into the bgfx provider.
// A manual clock lets a hidden tab outlive the stall deadline without sleeping.
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const patch = fs.readFileSync(path.resolve(__dirname, '../build/webgpu/bgfx-browser.patch'), 'utf8')
    .replace(/^\+/gm, '');

function extract(name) {
    const signature = patch.indexOf(', ' + name + ', (');
    assert.ok(signature >= 0);
    const start = patch.indexOf('{', signature);
    const end = patch.indexOf('\n});', start);
    assert.ok(end > start);
    return patch.slice(start, end + 2);
}

function fixture(hasPage = true) {
    const listeners = new Set(), timers = new Set();
    const page = {
        hidden: false,
        addEventListener(type, fn) {
            assert.equal(type, 'visibilitychange');
            listeners.add(fn);
        },
        removeEventListener(type, fn) {
            assert.equal(type, 'visibilitychange');
            assert.ok(listeners.delete(fn));
        },
    };
    function schedule(fn, ms) {
        assert.ok(ms === 5000 || ms === 30000);
        fn.deadline = ms;
        timers.add(fn);
        return fn;
    }
    const create = new Function('Module','document','setTimeout','clearTimeout',
        'return { wait: async function(limit, compiling = 0)' + extract('jce_wait_webgpu_queue') +
        ', signal: function(pending, compiling = 0)' + extract('jce_notify_webgpu_queue') + ' };');
    const queue = create({},hasPage ? page : undefined,schedule,fn => timers.delete(fn));
    return Object.assign(queue, {
        hide(value) {
            page.hidden = value;
            for (const fn of listeners) fn();
        },
        deadlines(...values) {
            assert.deepEqual([...timers].map(fn => fn.deadline), values);
        },
        expire() {
            for (const fn of [...timers]) fn();
        },
        check(active, armed) {
            assert.equal(listeners.size, hasPage ? active : 0);
            assert.equal(timers.size, armed);
        },
    });
}

async function test() {
    const q = fixture();
    q.signal(0);
    const drain = q.wait(0), frame = q.wait(2);
    q.signal(3);
    q.check(2,2);
    q.hide(true);
    q.check(2,0);
    q.expire();
    q.signal(2);
    assert.equal(await frame,1);
    q.check(1,0);
    q.hide(false);
    q.check(1,1);
    q.signal(0);
    assert.equal(await drain,1);
    q.check(0,0);

    q.hide(true);
    const hidden = q.wait(0);
    q.check(1,0);
    q.hide(false);
    q.expire();
    assert.equal(await hidden,0);
    q.signal(0);
    q.check(0,0);

    const cold = q.wait(0, 2);
    q.deadlines(30000);
    q.signal(2, 1);
    q.deadlines(30000);
    q.hide(true);
    q.expire();
    q.hide(false);
    q.deadlines(30000);
    q.signal(1, 0);
    q.deadlines(5000);
    q.signal(0, 0);
    assert.equal(await cold, 1);
    q.check(0, 0);
    const coldStall = q.wait(0, 1);
    q.expire();
    assert.equal(await coldStall, 0);
    q.check(0, 0);

    const worker = fixture(false);
    const stalled = worker.wait(1);
    worker.check(1,1);
    worker.expire();
    assert.equal(await stalled,0);
    worker.check(0,0);
    console.log('Queue thresholds, cold pipeline progress, hidden/resume, drain, timeout and worker cleanup passed.');
}

const watchdog = setTimeout(() => { throw Error('Queue test did not resolve'); }, 2000);
test().catch(error => { console.error(error); process.exitCode = 1; }).finally(() => clearTimeout(watchdog));
