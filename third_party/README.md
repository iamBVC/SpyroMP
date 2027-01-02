# Third-party code and upstream versions

What this repository takes from other projects, and from which commit. To see
what is new upstream, compare from the commit listed here, and update the table
when something is brought in.

| Project | Where | Taken from | Checked up to |
| --- | --- | --- | --- |
| [open-spyro](https://github.com/theMagicalKarp/open-spyro) | `src`, `include`, `asm`, `config` | `6f64e44` (2026-12-10) plus the code of `705fdbd` (`debug.start.save`) | `705fdbd` (2026-12-31) |
| [PsyZ](https://github.com/Xeeynamo/psyz) | `third_party/psyz` | `00fb42e` (2026-11-21) plus open-spyro's three patches (`patches/psyz` there) | `67331e4` (2026-12-27) |
| [Dear ImGui](https://github.com/ocornut/imgui) | `third_party/imgui` | `c1aaac65` (1.93.0) | 1.93.1 |
| [ImPlot](https://github.com/epezent/implot) | `third_party/implot` | `819f200` (1.1) | 1.1, the latest release |
| [tomlc17](https://github.com/cktan/tomlc17) | `third_party/tomlc17` | `260f801` (2027-01-01) | `260f801` (2027-01-01) |
| [SDL3](https://github.com/libsdl-org/SDL) | `tools/setup_toolchain.sh` | 3.4.22 | 3.4.22 |
| [wabt](https://github.com/WebAssembly/wabt) | `tools/setup_toolchain.sh` | 1.0.42 | 1.0.42 |
| [wasi-sdk](https://github.com/WebAssembly/wasi-sdk) | `tools/setup_toolchain.sh` | 34 | 35 |

Not brought in: open-spyro's tests, CI and indigo discs (this repository has
none of them); ImGui 1.93.1 (cosmetic fixes to table borders are all that concerns the
overlay, and it changes the colors);
wasi-sdk 35 (a new compiler for the game's code, with nothing it needs;
open-spyro stays on 34 too).
