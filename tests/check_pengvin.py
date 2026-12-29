import hashlib, json, pathlib, subprocess, tarfile, tomllib

root = pathlib.Path(__file__).resolve().parents[1]
item, = json.loads((root / 'dist/pengvin/catalog.json').read_text())['mods']
release = item['prebuilt']
archive = root / 'dist/pengvin' / release['asset']
assert archive.stat().st_size == release['size'] < 256 << 20
assert hashlib.sha256(archive.read_bytes()).hexdigest() == release['sha256']
with tarfile.open(archive) as tar:
    manifest = tomllib.loads(tar.extractfile('ostimgta/mod.toml').read().decode())
    assert manifest['version'] == item['version'] and item['id'] == 'ostimgta'
    assert manifest['library'] == item['library'] == 'libostimgta.so'
    for entry in tar:
        assert entry.isfile() or entry.isdir()
        assert not entry.name.endswith('.ini') and 'archive_shots' not in entry.name
    assert tar.getmember('ostimgta/base/data/contact_tracks.bin').size > 0
    assert tar.getmember('ostimgta/base/LICENSE.OStimNG').size > 0
    lib = root / 'dist/pengvin/ostimgta/libostimgta.so'
    assert tar.extractfile('ostimgta/libostimgta.so').read() == lib.read_bytes()
    assert ' T pengvin_mod_entry' in subprocess.check_output(['nm','-D',lib], text=True)
    print(item['version'], len(tar.getmembers()), release['sha256'])
