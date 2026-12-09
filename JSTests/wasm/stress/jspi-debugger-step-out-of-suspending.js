//@ requireOptions("--useJSPI=1")

// Stepping out of a function called through WebAssembly.Suspending should leave the debugger
// in the same state as stepping out of a function called through a plain Wasm import. The
// suspension skips the Wasm frames without the debugger seeing them return, but the debugger
// never sees Wasm or host frames return in the plain case either.
//
// The caller calls marker() right after run(), with the same number of arguments, so marker's
// frame is where the WebAssembly.promising frame was. If suspension left the debugger's step-out
// target at that frame, it would pause in marker.
//
// The Wasm module is inline and there is no top-level await, so that no async function is
// suspended when the debugger attaches (attaching deletes all code).

$vm.enableStepOutDebuggerWhenIdle();

/*
(module
  (import "env" "callback" (func $callback (param i32) (result i32)))
  (func $inner (param i32) (result i32)
    local.get 0
    call $callback
    i32.const 1
    i32.add
  )
  (func (export "run") (param i32) (result i32)
    local.get 0
    call $inner
  )
)
*/
const wasmBytes = new Uint8Array([
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x06, 0x01, 0x60, 0x01, 0x7f, 0x01, 0x7f,
    0x02, 0x10, 0x01, 0x03, 0x65, 0x6e, 0x76, 0x08, 0x63, 0x61, 0x6c, 0x6c, 0x62, 0x61, 0x63, 0x6b,
    0x00, 0x00, 0x03, 0x03, 0x02, 0x00, 0x00, 0x07, 0x07, 0x01, 0x03, 0x72, 0x75, 0x6e, 0x00, 0x02,
    0x0a, 0x12, 0x02, 0x09, 0x00, 0x20, 0x00, 0x10, 0x00, 0x41, 0x01, 0x6a, 0x0b, 0x06, 0x00, 0x20,
    0x00, 0x10, 0x01, 0x0b,
]);
const wasmModule = new WebAssembly.Module(wasmBytes);

function assertEq(actual, expected) {
    if (actual !== expected)
        throw new Error(`expected ${expected}, got ${actual}`);
}

function suspendingCallback(x) {
    debugger;
    return Promise.resolve(x);
}

function plainCallback(x) {
    debugger;
    return x;
}

function marker(x) {
    return x;
}

function caller(run, n) {
    let promise = run(n);
    marker(n);
    return promise;
}

async function test(callback) {
    let instance = new WebAssembly.Instance(wasmModule, { env: { callback } });
    let run = WebAssembly.promising(instance.exports.run);
    let result = await caller(run, 41);
    assertEq(result, 42);
    return $vm.takeStepOutDebuggerPauses().join();
}

async function main() {
    for (let i = 0; i < 10; ++i) {
        assertEq(await test(plainCallback), "debugger:plainCallback");
        assertEq(await test(new WebAssembly.Suspending(suspendingCallback)), "debugger:suspendingCallback");
    }
}

// The debugger attaches once the VM is idle, so start from a timer.
asyncTestStart(1);
setTimeout(() => {
    main().then(asyncTestPassed, error => {
        print(error);
        $vm.abort();
    });
}, 0);
