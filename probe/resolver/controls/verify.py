"""Verify private inert resolver fixture bytes; never execute the fixtures."""
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent
pins = json.loads((ROOT / 'pins.json').read_text())
for name, wanted in pins['files'].items():
    path = ROOT / name
    assert path.is_file() and not path.is_symlink(), name
    assert hashlib.sha256(path.read_bytes()).hexdigest() == wanted, name
for name, wanted in pins['symlinks'].items():
    path = ROOT / name
    assert path.is_symlink() and str(path.readlink()) == wanted, name
for name in pins['absent']:
    path = ROOT / name
    assert path.parent.is_dir(), name
    assert path.name not in {entry.name for entry in path.parent.iterdir()}, name
print(f"verified {len(pins['files'])} file bytes, {len(pins['symlinks'])} link, {len(pins['absent'])} missing controls")
