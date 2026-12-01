;; node -e 'globalThis.print = console.log; const fs = require("fs"), f = "JSTests/microbenchmarks/wasm-jspi-suspend-resume"; require("./JSTests/wasm/libwabt.js")().then(wabt => { const m = wabt.parseWat(f + ".wat", fs.readFileSync(f + ".wat", "utf8")); m.resolveNames(); m.validate(); fs.writeFileSync(f + ".wasm", m.toBinary({ write_debug_names: true }).buffer); })'

;; run(n) calls the imported Suspending function n times. Every call suspends
;; and resumes the whole Wasm stack. It returns the sum of the values the
;; import returned.
(module
  (import "env" "suspend" (func $suspend (param i32) (result i32)))

  (func $run (export "run") (param $n i32) (result i32)
    (local $i i32)
    (local $sum i32)
    (loop $continue
      (local.set $sum (i32.add (local.get $sum) (call $suspend (local.get $i))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $continue (i32.lt_u (local.get $i) (local.get $n))))
    (local.get $sum))
)
