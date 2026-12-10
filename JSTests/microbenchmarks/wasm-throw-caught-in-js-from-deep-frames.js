//@ skip if !$isWasmPlatform
// Exceptions unwinding through 40 frames of wasm. The unwinder walks every frame with StackVisitor.
(function() {
    function section(id, bytes) { return [id, bytes.length, ...bytes]; }
    function vec(items) { return [items.length, ...items.flat()]; }
    function body(code) { return [code.length + 1, 0, ...code]; }
    function name(s) { return [s.length, ...Array.from(s, c => c.charCodeAt(0))]; }
    const bytes = new Uint8Array([
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
        // (i32) -> i32, (i32) -> ()
        ...section(1, vec([[0x60, 1, 0x7f, 1, 0x7f], [0x60, 1, 0x7f, 0]])),
        ...section(2, vec([[...name("m"), ...name("jsThrow"), 0x00, 0]])),
        ...section(3, vec([[0], [0], [0]])),
        ...section(13, vec([[0, 1]])),
        ...section(7, vec([[...name("thrower"), 0, 1], [...name("catcher"), 0, 2], [...name("callJS"), 0, 3]])),
        ...section(10, vec([
            // thrower(n): n ? thrower(n - 1) + 1 : throw tag(42)
            body([0x20, 0, 0x45, 0x04, 0x40, 0x41, 42, 0x08, 0, 0x0b, 0x20, 0, 0x41, 1, 0x6b, 0x10, 1, 0x41, 1, 0x6a, 0x0b]),
            // catcher(n): try { thrower(n) } catch tag { }
            body([0x06, 0x7f, 0x20, 0, 0x10, 1, 0x07, 0, 0x0b, 0x0b]),
            // callJS(n): n ? callJS(n - 1) + 1 : jsThrow(n)
            body([0x20, 0, 0x45, 0x04, 0x7f, 0x20, 0, 0x10, 0, 0x05, 0x20, 0, 0x41, 1, 0x6b, 0x10, 3, 0x41, 1, 0x6a, 0x0b, 0x0b]),
        ])),
    ]);
    const sentinel = { code: 42 };
    const { exports } = new WebAssembly.Instance(new WebAssembly.Module(bytes), { m: { jsThrow() { throw sentinel; } } });
    let r = 0;
    for (let i = 0; i < 100000; i++) {
        try { exports.thrower(40); } catch (e) { r = e instanceof WebAssembly.Exception; }
    }

    if (!r)
        throw new Error("Bad value!");
})();
