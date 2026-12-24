[![DISCLOSURE: This was written by an LLM.](https://seth.fm/badges/written-by-ai.svg)](https://seth.fm/blog/ai-policy)

# anyplay-ndi

The NDI helper program for [AnyPlay](https://github.com/sethdotfm/anyplay). AnyPlay starts it as a separate process to receive NDI sources, and the two talk over a pipe and shared memory: [docs/PROTOCOL.md](docs/PROTOCOL.md). There is no release yet.

This repository does not contain the NDI SDK or the NDI runtime. NDI® is a registered trademark of Vizrt NDI AB. See https://ndi.video.

## State

| Part | State |
| --- | --- |
| Protocol, pictures and audio into shared memory, source loss and return | Tested on macOS and Windows with a fake runtime |
| `src/runtime_ndi.cpp`, the layer that calls the NDI runtime | Written. Not yet built against the SDK or run with a real source |
| NDI HX | Received like full NDI, but reported as `full`: the standard SDK does not name the codec |
| Sources with audio and no picture | Not supported. They show as `no_signal` |

## Build and test

You need CMake 3.20, a C++17 compiler and Python 3.

```
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release -j 4 --output-on-failure
```

This builds `anyplay-ndi-fake`, the helper with the fake runtime, and never needs the SDK.

To build the real helper, `anyplay-ndi`, on macOS or Windows, name the SDK folder:

```
cmake -S . -B build -DNDI_SDK_DIR=/path/to/NDI_SDK
```

The helper loads the NDI runtime when it starts: from the folder in `NDI_RUNTIME_DIR_V6`, or else from `/usr/local/lib` on macOS and the system folders on Windows. Without the runtime it still starts, and its `hello` says so.

## Source

| Path | Content |
| --- | --- |
| `src/runtime.h` | The interface to the NDI runtime |
| `src/runtime_ndi.cpp`, `src/runtime_fake.cpp` | The real layer and the fake one |
| `src/helper.cpp` | The control pipe |
| `src/session.cpp` | One open source: format, fields, signal loss, timecode |
| `src/ring.cpp`, `src/shm_*.cpp` | Slots, audio, shared memory |
| `tests/test_protocol.py` | The protocol from end to end against the built helper |

## License

[MIT](LICENSE). The NDI SDK and the NDI runtime have their own licenses.
