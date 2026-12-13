const assert=require('node:assert/strict');
const fs=require('node:fs'),vm=require('node:vm');
const os=require('node:os'),path=require('node:path');
const {spawnSync}=require('node:child_process');
if(process.argv[2]!=='--case'){
    const [cmake,adapter,header]=process.argv.slice(2);
    const out=fs.mkdtempSync(path.join(os.tmpdir(),'jce-webaudio-'));
    try{
        const compiled=path.join(out,'miniaudio.h');
        const generate=spawnSync(cmake,['-DSOURCE='+header,'-DOUTPUT='+compiled,'-P',adapter],{encoding:'utf8'});
        assert.equal(generate.status,0,generate.stderr);
        function evaluate(file){
            return spawnSync(process.execPath,['--unhandled-rejections=strict',__filename,'--case',file],{encoding:'utf8'});
        }
        const original=evaluate(header);
        assert.notEqual(original.status,0,'upstream now handles this case; review the adapter');
        assert.match(original.stderr,/InvalidStateError/);
        const fixed=evaluate(compiled);
        assert.equal(fixed.status,0,fixed.stderr);
        console.log(fixed.stdout.trim());
    }finally{fs.rmSync(out,{recursive:true,force:true});}
    return;
}
const source=fs.readFileSync(process.argv[3],'utf8');
const start=source.match(/static ma_result ma_device_start__webaudio\(ma_device\* pDevice\)\s*\{[\s\S]*?EM_ASM\(\{([\s\S]*?)\}, pDevice->webaudio.deviceIndex\);/);
assert(start);
async function scenario(state,name,expected) {
    const errors=[];
    let resolve,reject;
    const pending=new Promise((ok,no)=>{resolve=ok;reject=no;});
    const context={state:'suspended',resume:()=>pending};
    const device={webaudio:context};
    const env={window:{miniaudio:{get_device_by_index:()=>device,device_state:{started:2}}},$0:1,console:{error:(message,error)=>errors.push(error.name)}};
    vm.runInNewContext(start[1],env);
    assert.equal(device.state,2);
    context.state=state;
    if (name) reject(new DOMException('test',name));else resolve();
    await new Promise(r=>setImmediate(r));
    assert.deepEqual(errors,expected);
}
(async()=>{
    await scenario('running',null,[]);
    await scenario('closed','InvalidStateError',[]);
    await scenario('suspended','NotAllowedError',['NotAllowedError']);
    await scenario('running','InvalidStateError',['InvalidStateError']);
    await scenario('closed','OperationError',['OperationError']);
    console.log('5 WebAudio promise outcomes verified');
})().catch(e=>{console.error(e);process.exitCode=1;});
