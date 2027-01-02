"""Linker options for WebAssembly modules that contain the script engine and use Asyncify."""

# Most functions of QuickJS cannot be suspended, because Asyncify would make the interpreter larger
# than the size limit for Safari's compiler. `donner::ScopedNoSuspend` in ScriptEngine.cc ends the
# program at a `donner::ScopedSuspendPoint` inside a script.
SCRIPT_ENGINE_ASYNCIFY_LINKOPTS = [
    "-sASYNCIFY_REMOVE=['JS_*','__JS_*','js_*','donner_quickjs_*']",
]
