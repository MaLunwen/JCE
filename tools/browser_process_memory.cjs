// Sample only the processes reported by an isolated Chromium browser connection.
'use strict';
const {execFile} = require('node:child_process');
const {promisify} = require('node:util');
const execute = promisify(execFile);

const {setTimeout: delay} = require('node:timers/promises');

async function readWindowsProcesses(ids) {
    if (!ids.length) return [];
    if (!ids.every(id => Number.isSafeInteger(id) && id > 0))
        throw Error('Invalid browser process ID');
    const command = '$rows = @(Get-Process -Id ' + ids.join(',') + ' -ErrorAction SilentlyContinue | ' +
        'Select-Object Id,PrivateMemorySize64,WorkingSet64,' +
        '@{Name="Threads"; Expression={$_.Threads.Count}},' +
        '@{Name="Birth"; Expression={$_.StartTime.ToUniversalTime().Ticks.ToString()}}); ' +
        'ConvertTo-Json -InputObject $rows -Compress';
    const {stdout} = await execute('powershell.exe',
        ['-NoProfile','-NonInteractive','-Command',command], {windowsHide:true,timeout:12000});
    return JSON.parse(stdout);
}

async function sampleWindowsBrowserMemory(client, profile) {
    const {arguments: args} = await client.send('Browser.getBrowserCommandLine');
    const directories = args.filter(arg => arg.startsWith('--user-data-dir='));
    if (directories.length !== 1 || directories[0] !== '--user-data-dir=' + profile)
        throw Error('Browser connection does not own the isolated profile');
    async function members() {
        const {processInfo} = await client.send('SystemInfo.getProcessInfo');
        if (processInfo.filter(p => p.type.toLowerCase() === 'browser').length !== 1)
            throw Error('Expected one browser process in isolated profile');
        return new Map(processInfo.map(p => {
            if (!Number.isSafeInteger(p.id) || p.id <= 0) throw Error('Invalid browser process ID');
            return [p.id, p.type];
        }));
    }
    const started = Date.now();
    const before = await members();
    const rows = await readWindowsProcesses(Array.from(before.keys()));
    const after = await members();
    const processes = rows.filter(row => before.has(row.Id) && after.get(row.Id) === before.get(row.Id))
        .map(row => ({pid:row.Id, type:before.get(row.Id), privateBytes:row.PrivateMemorySize64,
            workingSetBytes:row.WorkingSet64, threads:row.Threads, birth:row.Birth}));
    for (const p of processes) {
        if (![p.privateBytes,p.workingSetBytes,p.threads].every(n => Number.isSafeInteger(n) && n >= 0) ||
            typeof p.birth !== 'string' || !/^\d+$/.test(p.birth))
            throw Error('Invalid Windows process counters or start time');
    }
    const complete = processes.length === before.size && processes.length === after.size;
    return {elapsedMs:Date.now()-started, complete, processes,
        privateBytes:complete ? processes.reduce((total,p) => total+p.privateBytes,0) : null};
}
// A reused PID must not count as a surviving process from the browser cohort.
async function observeWindowsBrowserExit(checkpoints, waitMs = 5000) {
    const observed = new Map();
    for (const checkpoint of Object.values(checkpoints)) {
        for (const {pid, birth} of checkpoint.processes) {
            if (!observed.has(pid)) observed.set(pid, new Set());
            observed.get(pid).add(birth);
        }
    }
    const deadline = Date.now() + waitMs;
    let surviving;
    do {
        surviving = (await readWindowsProcesses(Array.from(observed.keys())))
            .filter(({Id, Birth}) => observed.get(Id)?.has(Birth))
            .map(({Id, Birth}) => ({pid:Id, birth:Birth}));
        if (!surviving.length || Date.now() >= deadline) break;
        await delay(200);
    } while (true);
    return {observedIdentities: [...observed.values()].reduce((total,births) => total + births.size, 0),
        surviving};
}

module.exports = {sampleWindowsBrowserMemory, observeWindowsBrowserExit};
