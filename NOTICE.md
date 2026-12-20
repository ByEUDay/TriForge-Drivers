# Component origins and distribution notes

This experimental J813 Windows distribution is maintained by TriForge. Preserve component notices and file-level SPDX headers. No single license is asserted for the entire bundle.

- **Storage** derives from [SiliconNT/siliconnt-drivers](https://github.com/SiliconNT/siliconnt-drivers/tree/b1c22742c172a8a6943ba004a7f847b452738741/ans) with TriForge J813 changes. See storage/LICENSE and storage/ans/core/LICENSE.m1n1.
- **Input** includes TriForge MTP, RTKit, DART and VHF code. Files marked MIT retain that license. The Windows HID shim and the trackpad firmware must be supplied locally.
- **Wi-Fi** uses TriForge's Windows driver and the MIT [Glass WDI encoder](https://github.com/aurora-silicon/Glass/tree/c39f9e2e623d0c75b4f8d121837054ec36c7125f/drivers/AppleCentauriWifi). The frame helpers adapt Glass code. See wifi/reference/Glass. The optional control probe is a separate device.
- **GPU** builds on [Glass](https://github.com/aurora-silicon/Glass/tree/ff06689423e70e3738c7b5f1db075272bbf3be39) with TriForge display and boot changes through 889. The older probe notice in gpu/licenses/Glass records the base code. See gpu/licenses for Asahi, Triton, Mesa, SPIRV-Tools, DXVK and zlib notices. The packaged Triton DLL contains a neutral source path in place of the local developer path and a new TriForge test signature.
- **Audio** builds on [Glass](https://github.com/aurora-silicon/Glass/tree/a1bc901f988e9787807bff3a486bee8554f153b0) and [speakerguardd](https://github.com/aurora-silicon/speakerguardd) with J813 A3 changes. See audio/LICENSE, audio/LICENSES, audio/guard/LICENSE and the audio DSP notice. The packaged kernel driver has a neutral PDB path and a new TriForge test signature. SpeakerGuard and APO were built from the included Rust sources with local paths remapped. The release carries Rust dependency notices. Target-specific tuning is excluded.

Release catalogs were verified against the packaged driver files. These are development signatures. The public certificates do not grant publishing access and are not an instruction to change system trust.
