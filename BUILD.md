# Building on macOS

Use an ARM64 Windows WDK and matching SDK with include layout 10.0.26100.0 (development kit packages 26100.6584), KMDF 1.33, WiFiCx 1.2, NetAdapterCx 2.5 and ACX 1.1. The scripts use Apple clang, Homebrew LLVM and LLD, Python 3, Bash and zsh. Set absolute paths to the directories containing Include and Lib. If the WiFiCx libraries are split out, set WDK_CX_LIBS to a directory containing wificxstub.lib, netadaptercxstub.lib and ndis.lib.

```sh
export WDK_ROOT=/path/to/wdk/c
export SDK_ROOT=/path/to/sdk/c
sh tests/run.sh
bash build-macos.sh
```

For the Triton bridge, audio protection and helper programs, put rustup's cargo and rustc on PATH, install the aarch64-pc-windows-gnullvm Rust target and supply llvm-mingw.

```sh
export PATH="$HOME/.cargo/bin:$PATH"
export LLVM_MINGW_BIN=/path/to/llvm-mingw/bin
bash build-macos.sh --userspace
```

The temporary output under build/ is unsigned. The optional GPU test program has its own script in gpu/tools/one-tree/offscreen-test (set TOOLCHAINS to the parent of llvm-mingw and OUT_DIR to an empty build directory). The GPU release also uses external Mesa/Honeykrisp and DXVK runtimes. The source includes the Honeykrisp port material, not full external dependency checkouts. No SDK, private signing material, device firmware or external OS binaries are supplied. Generate new catalogs and signatures in your own build environment. Do not reuse release catalogs with rebuilt files.

## Storage

The separate ANS source has the J813 miniport, write validation, installation, queue and guest ESP patches applied. A compile check with no target configuration can be run with

```sh
export SDK_SHARED="$SDK_ROOT/Include/10.0.26100.0/shared"
sh storage/build-ans-arm64.sh storage/ans build/ans-check
```

Do not install this check build as a boot disk driver. A target installer needs its own validated ANS_TEST_CONFIG header. See the policy construction in storage/ans/miniport.c for sector size, namespace size, GPT identifiers and partition bounds. The Windows build also uses ANS_J813_SERIAL_QUEUE and ANS_J813_GUEST_ESP. Never reuse identifiers or disk ranges from another computer.

## Source and binary relationship

This tree is the Windows side only. The Wi-Fi build retains the host mailbox and WDI encoder. It omits inactive lab credential modes, the platform station implementation and the standalone scan harness. The control probe source is newer (0.1.3.0) than the optional installed probe (0.1.2.0). Release binaries come from the working J813 package set with the publication changes described in NOTICE.md. Rebuilding this tree is not expected to produce identical binaries.

The host checks exercise input parsing and reports, WLAN mailbox and key message shapes, audio logic and off-screen test logic. They do not boot a Mac. The optional private ADT capture test is skipped without local evidence.
