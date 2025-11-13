# Dead Store Elimination with MemorySSA

## Build instructions

I used LLVM installed via Homebrew on macOS.

Compile the plugin:

```bash
/opt/homebrew/opt/llvm/bin/clang++ -std=c++17 -fPIC \
  MemorySSADemo.cpp -shared -o libMemorySSADemo.dylib \
  $(/opt/homebrew/opt/llvm/bin/llvm-config --cxxflags --ldflags --system-libs --libs core analysis passes)

