//@ $skipModes << :lockdown
//@ requireOptions("--useJSPI=1")

function dumpStack() {
  if (true)
    $vm.dumpStack()
}

const TOTAL_SUSPENDS = 100000;

var wasm_code;
try {
    wasm_code = read('wasm-jspi-suspend-resume.wasm', 'binary')
} catch {
    try {
        wasm_code = read('../../JSTests/microbenchmarks/wasm-jspi-suspend-resume.wasm', 'binary')
    } catch {
        wasm_code = read('JSTests/microbenchmarks/wasm-jspi-suspend-resume.wasm', 'binary')
    }
}

const suspend = new WebAssembly.Suspending(function (x) {
  print("In suspend(x): ", x)
  dumpStack()
  print("Leaving suspend(x): ", x)
  // throw 5
});
const dumpWasmStack = function () {
  dumpStack()
}
const instance = new WebAssembly.Instance(new WebAssembly.Module(wasm_code), { env: { suspend, print, dumpWasmStack, e: new WebAssembly.Tag({ parameters: [] }) } });
const run = WebAssembly.promising(instance.exports.run);

function jsRun(n) {
  print("<jsRun>")
  dumpStack()
  print("Before run(", n, ") in jsRun")

  run(n)
    .then(
      result => {
        print("Resolve in jsRun(", n, "): ", result)
      }, e => {
        print("Reject in jsRun(", n, "): ", e)
    })
  
  print("</jsRun>")
}

function test(n) {
  print("<test>")
  try {
    jsRun()
    print("test: jsRun returned")
  } catch (e) {
    print("test: jsRun threw ", e)
  }

  drainMicrotasks();
  print("</test>")
}  

test(1)
