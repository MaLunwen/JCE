"""Matched entry links pass; mismatched entry names explicitly refuse linkage."""
import pathlib,subprocess,sys
cache=pathlib.Path(sys.argv[1])
rows=[('entry_link_current',True,None),('entry_link_legacy',True,None),
      ('entry_link_old_consumer',False,'jce_app_register_desc_v1'),
      ('entry_link_old_host',False,'jce_app_get_desc')]
for name,success,symbol in rows:
    p=subprocess.run(['cmake','--build',str(cache),'--target',name,'--parallel','2'],
                     capture_output=True,timeout=40)
    text=(p.stdout+p.stderr).decode('utf-8',errors='replace')
    print(name,p.returncode,text,flush=True)
    assert (p.returncode==0)==success
    if symbol:
        assert symbol in text
        assert 'unresolved external' in text.lower() or 'undefined reference' in text.lower() or 'undefined symbol' in text.lower()
print('PASS entry ABI link matrix; link refusals are not runtime assertions',flush=True)
