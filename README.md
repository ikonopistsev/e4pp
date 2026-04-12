# e4pp

`e4pp` is a header-only C++ wrapper layer for the `libevent`-based event
engine used by `pulsemou`.

The public CMake target is `E4PP::e4pp`:

```cmake
add_subdirectory(path/to/e4pp)
target_link_libraries(my-target PRIVATE E4PP::e4pp)
```
