//@ requireOptions("--useJSPI=1")

import { instantiate } from "../wabt-wrapper.js"
import * as assert from "../assert.js"

// While a WebAssembly.promising() call runs Wasm code, JS code that calls back into Wasm takes a
// slow path that makes the call from a new VM entry. Check that values, exceptions and later
// suspensions all survive it, in every tier of the JS caller.

const wat = `
(module
  (import "env" "callback" (func $callback (param i32) (result i32)))
  (import "env" "suspending" (func $suspending (param i32) (result i32)))
  (func (export "inner") (param $x i32) (result i32)
    (i32.add (local.get $x) (i32.const 1)))
  (func (export "trap") (param $x i32) (result i32)
    unreachable)
  (func (export "innerSuspend") (param $x i32) (result i32)
    (call $suspending (local.get $x)))
  (func (export "loop") (param $count i32) (result i32) (local $sum i32)
    (loop $l
      (local.set $sum (i32.add (local.get $sum) (call $callback (local.get $count))))
      (local.set $count (i32.sub (local.get $count) (i32.const 1)))
      (br_if $l (local.get $count)))
    (local.get $sum))
  (func (export "loopThenSuspend") (param $count i32) (result i32)
    (i32.add
      (call $suspending (i32.const 1000))
      (i32.add
        (call $suspending (i32.const 100))
        (block (result i32)
          (local.get $count)
          (call $callback (local.get $count))
          drop)))))
`;

let instance;
let callback;
instance = await instantiate(wat, {
    env: {
        callback: x => callback(x),
        suspending: new WebAssembly.Suspending(async x => x),
    }
});
const { inner, trap, innerSuspend } = instance.exports;

function callInner(x) {
    return inner(x, "extra", "arguments");
}

// Values, through a JS caller hot enough to call through the JSToWasm IC.
callback = callInner;
const count = testLoopCount;
assert.eq(await WebAssembly.promising(instance.exports.loop)(count), count * (count + 1) / 2 + count);

// An exception from the re-entered Wasm code, caught by the JS caller.
callback = x => {
    try {
        trap(x);
    } catch (e) {
        if (!(e instanceof WebAssembly.RuntimeError))
            throw e;
        return 2;
    }
    return 0;
};
assert.eq(await WebAssembly.promising(instance.exports.loop)(100), 200);

// An uncaught exception from the re-entered Wasm code rejects the promise.
callback = trap;
let rejected;
try {
    await WebAssembly.promising(instance.exports.loop)(1);
} catch (e) {
    rejected = e;
}
assert.truthy(rejected instanceof WebAssembly.RuntimeError, `expected a RuntimeError, got ${rejected}`);

// Re-entering does not get in the way of suspending afterwards, and across resumptions.
callback = callInner;
for (let i = 0; i < 20; ++i)
    assert.eq(await WebAssembly.promising(instance.exports.loopThenSuspend)(i), 1100 + i);

// Suspending from the re-entered Wasm code is a SuspendError, which the JS caller can catch.
callback = x => {
    try {
        innerSuspend(x);
    } catch (e) {
        if (!(e instanceof WebAssembly.SuspendError))
            throw e;
        return 3;
    }
    return 0;
};
assert.eq(await WebAssembly.promising(instance.exports.loop)(100), 300);
