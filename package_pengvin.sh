#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
repo=${1:?Usage: bash package_pengvin.sh OWNER/REPO BRANCH [REVISION]}
branch=${2:?Missing catalog branch}
revision=${3:-1}
[[ $revision =~ ^[0-9]+$ ]] || exit 2
mkdir -p dist/pengvin
work=$(mktemp -d "$PWD/dist/pengvin/.package.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
# Never package an installed game directory or the user's saves.
PENGVIN_MODS="$work" bash install_pengvin.sh
mv "$work/ostimgta/OStimGTA" "$work/ostimgta/base"
version=$(python3 -c 'import tomllib; print(tomllib.load(open("pengvin/mod.toml","rb"))["version"])')
version="$version-pengvin.$revision"
python3 - "$work/ostimgta/mod.toml" "$version" <<'PY'
import pathlib, re, sys
manifest = pathlib.Path(sys.argv[1])
manifest.write_text(re.sub(r'^version = ".*"$', f'version = "{sys.argv[2]}"', manifest.read_text(), flags=re.M))
PY
asset="OStimGTA-$version-linux-x86_64.tar.gz"
tar --sort=name --mtime=@0 --owner=0 --group=0 -czf "dist/pengvin/$asset" -C "$work" ostimgta
python3 - "$asset" "$repo" "$branch" "$work/ostimgta/mod.toml" <<'PY'
import hashlib, json, pathlib, sys, tomllib
asset = pathlib.Path('dist/pengvin') / sys.argv[1]
m = tomllib.loads(pathlib.Path(sys.argv[4]).read_text())
item = {k:m[k] for k in ('name','author','version','library')}
item.update(id='ostimgta', category='Gameplay', summary=m['description'],
            upstream='https://github.com/charleskleinman/OStimGTA',
            prebuilt=dict(repo=sys.argv[2], tag='v'+m['version'], asset=asset.name,
                          sha256=hashlib.sha256(asset.read_bytes()).hexdigest(), size=asset.stat().st_size))
pathlib.Path('dist/pengvin/catalog.json').write_text(json.dumps(dict(schema_version=1, branch=sys.argv[3], mods=[item]), indent=2)+'\n')
PY
python3 tests/check_pengvin.py
