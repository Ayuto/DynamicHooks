# Linux x86-64 System V backend

Configure and run the native test with:

```sh
cmake -S src -B Build/unix-x64 -DCMAKE_BUILD_TYPE=Release
cmake --build Build/unix-x64
cmake -S tests -B Build/unix-x64-tests -DCMAKE_BUILD_TYPE=Release
cmake --build Build/unix-x64-tests
Build/unix-x64-tests/test_x64_systemv
```

The backend supports the System V AMD64 integer and SSE argument registers,
stack-spilled arguments, pre/post hooks, overrides, return mutation,
trampolines, recursive calls, and concurrent calls. Unsupported prologues are
rejected rather than relocated speculatively. A five-byte relative detour is
used only for a complete short body ending in `ret`; normal functions use the
absolute detour path.

The existing x86 sources, public class sizes, and legacy register enum values
remain unchanged in 32-bit builds. The four legacy Linux GCC tests (two cdecl
and two thiscall cases) compile, link, and pass with the modified headers.
