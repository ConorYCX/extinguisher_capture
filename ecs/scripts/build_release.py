"""Build a standalone ECS tar with one weight folder and verified hashes."""
from pathlib import Path
import hashlib,json,tarfile
ROOT=Path(__file__).resolve().parents[2]
def digest(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def main():
    ecs=ROOT/'ecs';version=(ecs/'VERSION').read_text(encoding='utf-8-sig').strip()
    required=['web/audio_camera2.php','scripts/php_cli.sh','worker/vision/dual.py','docs/WORKFLOW.md','web/mini_v1.php','web/review_store.php','worker/vision/paired.py','worker/vision/configs/selection.json','web/view_data2.php','worker/php/detect.py','worker/vision/reader.py','worker/vision/configs/workflow.yaml',
              'worker/vision/geometry.py','worker/vision/pointer.py','scripts/install.sh','web/control_store.php','web/device_config_ack.php','web/worker_control.php']
    for name in required:
        if not (ecs/name).is_file():raise FileNotFoundError(name)
    pt=sorted(p.relative_to(ecs).as_posix() for p in ecs.rglob('*.pt'))
    expected=json.loads((ecs/'worker/weight/manifest.json').read_text('utf8'))
    config=ecs/'worker/vision/configs'
    plan=json.loads((config/'selection.json').read_text('utf-8-sig'))
    assert plan['version']==version and plan['workflow_sha256']==digest(config/'workflow.yaml')
    assert plan['steps'] and {s[k] for s in plan['steps'] for k in ['green','needle']}==set(plan['models'])
    for spec in plan['models'].values():
        weight=(config/spec['path']).resolve()
        assert weight.parent==(ecs/'worker/weight').resolve()
        assert expected[weight.name]['sha256']==spec['sha256']
    assert set(expected)=={Path(spec['path']).name for spec in plan['models'].values()}, 'Remove unselected weights from ECS'
    assert set(pt)=={'worker/weight/'+name for name in expected}
    for name,spec in expected.items():assert digest(ecs/'worker/weight'/name)==spec['sha256']
    assert not any((ecs/'web'/name).exists() for name in ('database','logs','audio_camera'))
    assert not list(ecs.rglob('*.env'))
    assert not list(ecs.rglob('*.db')) and not list(ecs.rglob('*.log'))
    files=sorted(p for p in ecs.rglob('*') if p.is_file() and p.name not in ('manifest.sha256','audio_camera1.php') and p.suffix!='.pyc' and '__pycache__' not in p.parts)
    hashes={p.relative_to(ecs).as_posix():digest(p) for p in files}
    manifest=ecs/'manifest.sha256';manifest.write_text(''.join(f'{h}  {name}\n' for name,h in hashes.items()),encoding='ascii',newline='\n')
    out=ROOT/'releases';out.mkdir(exist_ok=True);archive=out/f'firecode-ecs-{version}.tar.gz'
    with tarfile.open(archive,'w:gz') as z:
        for p in [manifest]+files:z.add(p,arcname=p.relative_to(ecs).as_posix(),recursive=False)
    with tarfile.open(archive,'r:gz') as z:
        assert set(z.getnames())==set(hashes)|{'manifest.sha256'}
        for name,value in hashes.items():assert hashlib.sha256(z.extractfile(name).read()).hexdigest()==value,name
    archive_sha=digest(archive);Path(str(archive)+'.sha256').write_text(f'{archive_sha}  {archive.name}\n',encoding='ascii',newline='\n')
    report={'version':version,'archive':str(archive),'sha256':archive_sha,'bytes':archive.stat().st_size,'files':len(files),'weights':pt,'archive_integrity':True}
    checks=ROOT/'outputs/verification';checks.mkdir(parents=True,exist_ok=True)
    (checks/'release.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
    print(json.dumps(report,ensure_ascii=False,indent=2))
if __name__=='__main__':main()
