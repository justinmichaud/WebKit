;; node -e 'globalThis.print = console.log; const fs = require("fs"), f = "JSTests/microbenchmarks/wasm-jspi-suspend-resume"; require("./JSTests/wasm/libwabt.js")().then(wabt => { const m = wabt.parseWat(f + ".wat", fs.readFileSync(f + ".wat", "utf8"), { simd: true, exceptions: true, reference_types: true, multi_value: true } ); m.resolveNames(); m.validate(); fs.writeFileSync(f + ".wasm", m.toBinary({ write_debug_names: true }).buffer); })'

(module
  (import "env" "suspend" (func $suspend (param i32) (result i32)))
  (import "env" "print" (func $print (param i64)))
  (import "env" "dumpWasmStack" (func $dumpWasmStack))
  (import "env" "e" (tag $e))

  (func $clobber (param $n i32) (param i64) (param i64) (param i64) (param i64) (param i64) (param i64) (param i64) (param i64)
    (call $print (i64.const 8008))
    (call $dumpWasmStack)
    (call $print (i64.const 800008))
    (call $suspend (local.get $n))
    ;; (throw $e)
    (call $print (i64.const 80000008))
    drop
  )

  (func $run (export "run") (param $n i32) (result i32)
    (call $clobber (local.get $n) (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0))
    (local.get $n)
  )
)
