# Third-party notices

wwmi-dx12 is licensed under GPL-3.0 (`LICENSE`). It contains or links the following.

| Component | License | Notice / text |
|---|---|---|
| 3Dmigoto, XXMI fork (github.com/SpectrumQT/3Dmigoto), compiled into the add-on | GPL-3.0 | `third_party/3Dmigoto/COPYING.txt`, `AUTHORS.txt`, `LICENSE.GPL.txt` |
| PCRE2 10.50 | BSD (PCRE2 licence) | `third_party/pcre2/LICENCE.md` |
| sljit (via PCRE2) | BSD-2-Clause, (c) Zoltan Herczeg | `third_party/pcre2/deps/sljit/LICENSE` |
| DirectXTK (December 2026), three source files | MIT, (c) Microsoft Corporation | `third_party/DirectXTK/LICENSE` |
| DirectXTex (December 2026), one source file | MIT, (c) Microsoft Corporation | `third_party/DirectXTex/LICENSE` |
| crc32c-hw 1.0.5 (via 3Dmigoto) | zlib | header of `third_party/3Dmigoto/ThirdPartyLibs/CRC32C/crc32c.cpp` |
| ReShade add-on SDK headers | BSD-3-Clause, (c) Patrick Mours | `reshade_addon/sdk/LICENSE.md` |
| Dear ImGui headers | MIT, (c) Omar Cornut | `reshade_addon/sdk/deps/imgui/LICENSE.txt` |
| bcdec | MIT or Unlicense | end of `third_party/bcdec/bcdec.h` |
| DirectX Shader Compiler 1.8.2502 (`dxcompiler.dll` from a github.com/microsoft/DirectXShaderCompiler release, unmodified, in `third_party/dxc/bin/x64`; shipped in `wwmi_dx12\dxc\` of the binary package) | University of Illinois/NCSA and MIT | `third_party/dxc/LICENSE-LLVM.txt`, `LICENSE-MIT.txt` |

The paths above are in the source tree. The binary package carries the same texts in `wwmi_dx12\licenses\`
(the crc32c and bcdec notices as the excerpts of their source files) and the DirectX Shader Compiler's in
`wwmi_dx12\dxc\`.

ReShade itself is not included; install it from reshade.me.

## Modified 3Dmigoto files

The following files are derived from 3Dmigoto (XXMI fork) and were modified by lekarsenten:

| File | Derived from | Modified | Change |
|---|---|---|---|
| `reshade_addon/migoto/frame_analysis_engine.cpp`, `.h` | `DirectX11/FrameAnalysis.cpp`, `.h` (commit e8ea2075) | 2026-08-11 to 2026-12-25 | extracted; D3D11 staging and state reads replaced by D3D12 equivalents; the stereo code removed |
| `reshade_addon/migoto/frame_analysis_format.cpp`, `.h` | `DirectX11/FrameAnalysis.cpp` (commit e8ea2075) | 2026-08-11 to 2026-09-25 | the dump format functions extracted |
| `reshade_addon/migoto/frame_analysis_driver.cpp` | `DirectX11/Hunting.cpp` (`AnalyseFrame`), `HackerSwapChain.cpp` (`RunFrameActions`) | 2026-12-25 | arming and stopping a frame dump, re-done for the add-on's frame |
| `reshade_addon/migoto/HackerContext.h`, `HackerDevice.h` | `DirectX11/HackerContext.h`, `HackerDevice.h` | 2026-10-09 to 2026-12-25 | stand-ins for theirs: the class names, interface GUIDs and the members their engine reads are kept, some of their inline functions with them; the calls go to the D3D12 layer |
| `reshade_addon/migoto/hacker_context_shim.cpp` | `DirectX11/HackerContext.cpp` | 2026-10-05 to 2026-11-20 | `Bind3DMigotoResources`: the IniParams bind on every shader stage |
| `reshade_addon/migoto/port_globals.cpp` | `DirectX11/D3D11Wrapper.cpp` (3Dmigoto 1.3.3), `DirectX11/Hunting.cpp`, `DirectX11/ShaderRegex.cpp` | 2026-10-09 to 2026-12-25 | the globals their engine links against (`G`, the log state, the locks), `ParseHuntingSection`, `MigotoIncludeHandler`, and the pattern matching, replacing and command list linking of `ShaderRegexGroup`, reproduced |
| `reshade_addon/migoto/port_dispatch.cpp`, `BoundShaderFilter` | `DirectX11/CommandList.cpp`, `process_shader_filter` | 2026-10-09 to 2026-12-25 | the bound-shader lookup, re-done for the add-on's own draws |
| `reshade_addon/migoto/command_observer.cpp` | `DirectX11/CommandList.cpp` | 2026-12-25 | the runs of a few of their commands (`this =`, nested lists, `invalidate_resolved_resources`), re-done so the add-on can watch them |
| `reshade_addon/migoto/port_api.cpp`, `port_publish.cpp`, `port_vars.cpp` | `DirectX11/HackerSwapChain.cpp`, `HackerDevice.cpp`, `CommandList.cpp` | 2026-12-25 | a few lines each: the end-of-frame actions, a buffer's hash, `GetDDSFlags` |
| `reshade_addon/mods/target_class.h` | `DirectX11/CommandList.h`, `ResourceCopyTargetType` | 2026-11-01 | the kinds of binding this add-on uses |
| `reshade_addon/migoto/port_ini.cpp`, `port_override.cpp` | `DirectX11/IniHandler.cpp`, `Override.cpp` | 2026-10-10 | theirs compiled unmodified, included with macros that route `optimise_command_lists`, `RegisterKeyBinding` and `ParseRunExplicitCommandList` through wrappers |

All other 3Dmigoto sources are compiled unmodified from the submodule, tag v1.4.6, commit eee4e2af
(`reshade_addon/migoto/PRISTINE.txt`). `ReShadeRuntime.hpp` in `reshade_addon/migoto` is a minimal
stand-in that declares only the names those sources use, not the library's code.
