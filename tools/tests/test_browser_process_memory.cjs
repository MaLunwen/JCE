// Windows host controls for the isolated Chromium process memory sampler.
'use strict';
const assert = require('node:assert/strict');
const {sampleWindowsBrowserMemory, observeWindowsBrowserExit} = require('../browser_process_memory.cjs');

async function main() {
    if (process.platform !== 'win32') {
        console.log('Windows process counters unavailable on this host');
        return;
    }
    const profile = 'isolated test';
    const root = {id:process.pid, type:'browser'};
    const missing = {id:2147483600, type:'renderer'};
    function connection(snapshots) {
        return {send:async method => {
            if (method === 'Browser.getBrowserCommandLine') return {arguments:['--user-data-dir=' + profile]};
            assert.equal(method, 'SystemInfo.getProcessInfo');
            return {processInfo:snapshots.shift()};
        }};
    }

    const stable = await sampleWindowsBrowserMemory(connection([[root],[root]]), profile);
    assert(stable.complete && stable.privateBytes > 0);
    assert.equal(stable.privateBytes, stable.processes[0].privateBytes);
    assert(stable.processes[0].workingSetBytes > 0);
    assert(stable.processes[0].threads > 0);
    assert.match(stable.processes[0].birth, /^\d+$/);
    const stillRunning = await observeWindowsBrowserExit({sample:stable},0);
    assert.equal(stillRunning.observedIdentities,1);
    assert.equal(stillRunning.surviving[0].pid,root.id);
    const reusedPid = {processes:[{pid:root.id,birth:'1'}]};
    const exited = await observeWindowsBrowserExit({sample:reusedPid},0);
    assert.deepEqual(exited.surviving,[]);

    await assert.rejects(sampleWindowsBrowserMemory(connection([]), 'different profile'), /does not own/);
    const changing = await sampleWindowsBrowserMemory(connection([[root,missing],[root]]), profile);
    assert.equal(changing.complete,false);
    assert.equal(changing.privateBytes,null);
    assert.deepEqual(changing.processes.map(row => row.pid),[root.id]);
    console.log('Windows browser process memory controls passed.');
}
main().catch(error => {console.error(error); process.exitCode=1;});
