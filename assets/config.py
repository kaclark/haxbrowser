# SPDX-License-Identifier: GPL-3.0-or-later
"""Optional adapter for user-supplied qutebrowser config.py files."""
import contextlib
import json
import pathlib
import sys

ops = []
values = {}
class Config:
    def set(self, key, value, pattern=None):
        if not pattern:
            values[key] = value
        ops.append(["set", key, value, str(pattern or "")])

    def get(self, key, pattern=None):
        return values.get(key)

    def bind(self, key, command, mode="normal"):
        ops.append(["bind", mode, key, command])

    def unbind(self, key, mode="normal"):
        self.bind(key, "", mode)

    def load_autoconfig(self, *args, **kwargs):
        # Haxbrowser already loaded its persisted settings.
        pass

    def source(self, name):
        file = (pathlib.Path(scope["__file__"]).parent / name).resolve()
        old = scope["__file__"]
        scope["__file__"] = str(file)
        try:
            exec(compile(file.read_bytes(), str(file), "exec"), scope)
        finally:
            scope["__file__"] = old

class Section:
    def __init__(self, name=""):
        object.__setattr__(self, "_prefix", name)

    def __getattr__(self, key):
        name = self._prefix + key
        return values.get(name, Section(name + "."))

    def __setattr__(self, key, value):
        config.set(self._prefix + key, value)

    def __setitem__(self, key, value):
        config.set(self._prefix.rstrip("."), {key:value})

config = Config()
scope = dict(config=config, c=Section(), __file__=sys.argv[1], __name__="config")
with contextlib.redirect_stdout(sys.stderr):
    config.source(sys.argv[1])
print(json.dumps(ops))
