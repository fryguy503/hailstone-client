# Python macros

Hailstone can run macros written in Python through **HSPython**, the Hailstone port of MacroQuest's
MQ2Python plugin. Python macros sit beside Lua scripts: each runs on its own thread, owns an embedded
CPython interpreter, and talks to the client through a built-in `mq` module. The `/python` commands
mirror MQ2Python's `/mqpython`.

The plugin is `HSPython.dll` (`.so` on Linux, `.dylib` on macOS) in `plugins/`. The build option
`HAILSTONE_PYTHON_PLUGIN` is on by default and builds it when CMake finds Python 3.10 or newer with
development headers (`Development.Embed`); otherwise the build says the plugin is skipped. On Windows
the matching `python3xx.dll` is copied beside `hailstone.exe` by the build (not into
`plugins\`, which the client scans for plugins). Build the client the way
`AGENTS.md` and `docs/agents/validation.md` describe (`-DCMAKE_BUILD_TYPE=RelWithDebInfo`); a Windows
Debug build would need a Python install with its debug import library (`python3xx_d.lib`).

## Running a macro

Put scripts in `scripts/python/` in the Hailstone folder beside `scripts/lua/`. `/python run` takes a bare name, which resolves to `<name>.py` or `<name>/__init__.py` there; paths are refused (see the sandbox rules below).

| Command | What it does |
|---|---|
| `/python run <file\|name> [args]` | Start a Python script as a macro. `mq.script_args()` returns `[args]`. |
| `/python stop [name\|all]` | Ask a running script to stop. A script blocked in `mq.delay`/`mq.doevents` exits with `SystemExit`; scripts that never yield stop when they next call into `mq`. |
| `/python list` | Print running scripts. |
| `/python version` | Print the embedded interpreter's version. |

Only one instance of a script name runs at a time. The load banner is
`HSPython loaded: Python macros are supported (/python run <script>, scripts in scripts/python/)`.

## A macro

`plugins/hspython/examples/hello.py` is a complete example:

```python
import mq

print("hello from a Python macro", flush=True)
mq.echo("hello from a Python macro")
mq.echo("args: " + mq.script_args())

def on_chat(line):
    mq.echo("hello.py saw chat: " + line)

mq.register_event("hello_chat", "chat", "", on_chat)

for i in range(3):
    mq.echo("tick %d, gamestate=%d" % (i, mq.gamestate()))
    mq.cmd("/echo mq.cmd works")
    mq.delay(100)
    mq.doevents()

mq.echo("bye from Python")
```

## Threads and ticks

A macro owns a thread, but the client's API may only be called while the client has lent it the tick.
The client lends the tick to the plugin during its pulse and blocks until the plugin gives it back, so
the rules are the same as MQ2Python's:

- `mq.doevents()` takes a tick and runs registered event handlers, then returns how many events ran.
- `mq.delay(ms)` gives the tick back, sleeps up to `ms` milliseconds in short slices, and takes a tick
  again. While stopping it raises `SystemExit`. With `condition`, it returns `True` when the condition
  was met during the wait and `False` otherwise.
- Any other `mq` call made while the script does not hold a tick (for example at top level before the
  first `mq.delay` or from `import mq`) waits for the tick, performs the call and gives the tick back.
- A callback from the client only queues work or starts/stops scripts; it never waits on a script thread
  while the client thread is lent.

Use `mq.stopping()` in long loops, or let `mq.delay` raise `SystemExit`, so `/python stop` ends a macro.

## The `mq` module

| Function | Returns | Notes |
|---|---|---|
| `echo(text, color=0)` / `write(text, color=0)` | `None` | Write a line to the client's chat. |
| `log(text)` | `None` | Write a line to the client's log, prefixed `HSPython: `. |
| `cmd(text)` | `None` | Run one client command, without the leading `/` or with it. |
| `parse(text)` | `str` or `None` | Expand `${...}` through the client's parser. |
| `gamestate()` | `int` | The client's `GAMESTATE_*` value. |
| `get_player()` | `dict` or `None` | The player's fields (`HailstonePlayer` from `sdk/hailstone_plugin.h`). |
| `get_spawn(id)` | `dict` or `None` | One spawn's fields (`HailstoneSpawn`). |
| `spawns()` | `list[dict]` | Every spawn in the zone. |
| `delay(ms=10, condition=None)` | `bool` | Yield the tick and sleep; see above. |
| `doevents()` | `int` | Take a tick and run event handlers. |
| `register_event(name, kind, pattern, callback)` | `None` | Call `callback(text)` for queued events of `kind` whose text matches the glob `pattern`. `kind` is `"chat"`, `"plugin_chat"` or `"zoned"` (alias `"zone"`). `pattern` `""` matches everything; `*` and `?` are globs. |
| `unregister_event(name)` | `bool` | Remove a handler; `True` if one was removed. |
| `events()` | `list[str]` | Registered event names. |
| `config_dir()` | `str` | This script's own settings folder, `scripts/config/<script name>/`. The only folder a script may write to. |
| `script_name()` | `str` | The running script's name. |
| `script_args()` | `str` | The arguments after the script on `/python run`. |
| `stopping()` | `bool` | `True` once `/python stop` was asked for or the macro is shutting down. |

Events are queued by the client's chat and zone callbacks (`OnIncomingChat`, `OnIncomingPluginScriptChat`,
`OnZoned`) and drained only by `mq.doevents()`, so a macro never runs its handlers inside a client
callback.

## Debugging a macro

An uncaught exception is written to the client log (and stderr) as `HSPython: error in <where>:` followed
by the full Python traceback, one `HSPython:   ` line per line, so a failure in an event handler or a
callback names the script file, line and failing call. A sandbox refusal appears the same way as a
`PermissionError` with the refused path or action. `mq.log(text)` writes a `HSPython: <text>` line to the
client's log (the run's `logs/<start>-<pid>_<character>_<server>.log`), and `print(...)` goes to stderr;
both are useful for tracing which condition a macro reached.

## How it differs from MacroQuest's MQ2Python

- Hailstone has no NuGet loader for Python or pybind11: the plugin links CPython's embedding library and
  builds `mq` as a plain C extension module with the CPython C API.
- Scripts are read as bytes and compiled with `Py_CompileString`, then evaluated in a fresh globals dict
  with `__builtins__`, `__name__ = "__main__"` and `__file__` set.
- Hailstone's plugin SDK exposes chat, commands, parsing, player/spawn and zone events; MacroQuest TLO
  bindings with no Hailstone equivalent are not present.
- Files: `plugins/hspython/PythonPlugin.cpp` (plugin entry and `/python`), `PythonThread.cpp` (threads,
  tick lending, events), `PythonInterface.cpp` (interpreter), `mq_module.cpp` (the `mq` module),
  `PythonSandbox.cpp` (the script sandbox).

## Script folders and sandbox

Python scripts follow the same rules as Lua scripts:

- `/python run` takes a bare script name, never a path: `<name>.py` or `<name>/__init__.py` inside
  `scripts/python/`. Names are checked like Lua's: no separators, drive letters, `..`, leading/trailing
  dots, or Windows device names.
- Shared helper modules import from `scripts/python_modules/` (read-only), beside `scripts/lua_modules/`.
- Each script can read and write only its own settings folder `scripts/config/<script name>/`, reached
  with `mq.config_dir()`. Relative paths passed to `open()` or `pathlib` resolve there, as `mq.configDir`
  does for Lua. Files are limited like Lua's settings: 8 MiB per file, 1000 files and 64 MiB per folder.
- Everything else is refused with `PermissionError`, including paths reached through links or other
  spellings, writes outside the script's folder, imports of `subprocess`, `socket`, `ctypes`, `msvcrt`,
  `winreg`, `http`/`urllib`, and the matching `os` process/network calls. The sandbox is a CPython audit
  hook installed for the life of the interpreter. The standard library, extension modules (`DLLs`),
  `site-packages` and stdlib zip files from `sys.path` are readable so ordinary modules like `re`,
  `json` and `configparser` work; the rest of the game folder is not.

