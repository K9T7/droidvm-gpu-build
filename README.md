# DroidVM GPU — R12 (unofficial / não oficial)

> **Current public package / Pacote atual:** [R12 Windows driver](https://github.com/K9T7/droidvm-gpu-build/tree/stable/r12) · [DroidVM Universal v0.2 / R13 Android host](https://github.com/K9T7/DroidVM/releases/tag/v0.2) · [Easy installation / Instalação simplificada](https://github.com/K9T7/DroidVM/blob/universal/docs/R13.md). R13 is a host-side pool negotiation update, not a replacement Windows driver. The R12 Windows installer remains unchanged. The reference A830 owner reported successful 8 GiB startup after daemon restart; the integrated APK and full pixel tests still need device validation. The experimental historical branch below is not the v0.2 installer.


[Download R12](https://github.com/K9T7/droidvm-gpu-build/releases/tag/wingpu-a830-48029114197) · [English guide](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.md) · [Guia em português](https://github.com/K9T7/DroidVM/blob/universal/docs/INSTALLATION.pt-BR.md) · [Credits / Créditos](https://github.com/K9T7/DroidVM/blob/universal/docs/CREDITS.md)

## Downloads

| File | Purpose / Finalidade |
|---|---|
| DroidVM-GPU-Setup.exe | Standard R12 installer / Instalador R12 padrão |
| DroidVM-GPU-Setup-diag.exe | Diagnostic kernel driver / Versão de diagnóstico |
| DroidVM-GPU-Uninstall.exe | Uninstaller / Desinstalador |
| DroidVM-GPU-driver.zip | Manual driver installation / Pacote para instalação manual |
| SHA256SUMS.txt | SHA-256 checksums / Verificação de integridade |

## English

This is an experimental, test-signed Windows guest driver for DroidVM's Native Context DRM-to-KGSL path on ARM64. It is not an official DroidVM or Qualcomm release, and is not WHQL-certified.

R12 includes the previous A830 adaptations and backports of integer vertex signature reconciliation, shader lifetime handling, min10float normalization, conservative D3D11 capability reporting (FL 11_0, unsupported ROV/min-precision caps removed), and shader cache cleanup. Visual improvement was reported on one REDMAGIC 10S Pro / Adreno 830; the full R12 pixel suite, other devices and the modified Android APK are not yet validated. D3D12 and hardware video decoding require separate tests.

Back up the stopped VM and its configuration. Attach the installer via a new auxiliary disk, temporarily disable VirtIO GPU and boot SimpleFB. Install the standard Setup.exe as administrator, shut down Windows, re-enable VirtIO GPU with VirGL / Native Context / DRM to KGSL, then boot and verify hardware rendering. Use the linked guide for the full procedure and rollback. Do not install on Mali/Xclipse or assume other Adreno models are compatible. Windows is not included.

## Português (Brasil)

Este é um driver experimental para Windows 11 ARM64 dentro do DroidVM, com backend Native Context DRM to KGSL. Não é uma versão oficial do DroidVM ou da Qualcomm. A assinatura é de teste, sem certificação WHQL.

A R12 integra correções de Direct2D/WinUI/DWM, precisão min10float, atributos inteiros dos vértices, recursos anunciados pelo Direct3D 11 e limpeza de caches. Houve melhora visual relatada em um REDMAGIC 10S Pro com Adreno 830. O teste completo de pixels da R12, outros aparelhos e o APK modificado ainda não foram validados.

Faça backup da VM desligada e de suas configurações. Conecte um novo disco auxiliar com o instalador, desative temporariamente VirtIO GPU e inicie via SimpleFB. Execute Setup.exe como administrador, desligue o Windows, reative VirtIO GPU com VirGL / Native Context / DRM to KGSL e inicie novamente. Confira a aceleração real seguindo o tutorial acima. Em caso de falha, restaure o backup. Não utilize em Mali/Xclipse nem presuma compatibilidade com outras Adreno.

## Credits / Créditos

The original DroidVM was created by [BigfootACA](https://github.com/BigfootACA) and its contributors. Original driver authorship belongs to anonymix007 and the DroidVM team, as credited in the inherited packaging README. [KhanhNguyen9872](https://github.com/KhanhNguyen9872) authored the decisive upstream UI fix proposals: [Triton PR #1](https://github.com/Droid-VM/virtio-d3d11/pull/1), [dxbc-spirv PR #109](https://github.com/doitsujin/dxbc-spirv/pull/109) and [guest packaging PR #1](https://github.com/Gl1ch5/droidvm-win11-gpu-driver/pull/1). Credit also goes to Gl1ch5, Mesa, DXVK, vkd3d-proton, virtio-win, Khronos and their respective contributors. K9T7 is a downstream integrator, not the creator of DroidVM or its underlying drivers.

## Source and reproducibility / Código-fonte

Exact release source: [63df36a](https://github.com/K9T7/droidvm-gpu-build/tree/63df36a26dd114ee37f5b210edb3edc2a3e2cd5f). [Build run 48029114197](https://github.com/K9T7/droidvm-gpu-build/actions/runs/48029114197). [Source pins](https://github.com/K9T7/droidvm-gpu-build/blob/63df36a26dd114ee37f5b210edb3edc2a3e2cd5f/scripts/a830-pins.txt), [R12 technical notes](https://github.com/K9T7/droidvm-gpu-build/blob/63df36a26dd114ee37f5b210edb3edc2a3e2cd5f/docs/A830-R12.md). Each component retains its original license and attribution. This documentation update does not change the signed binaries, checksums, release tag or original source commit.


## Previous documentation

The inherited Russian-language README describes earlier Adreno 829 builds, not the validated state of R12. It is preserved unchanged in [docs/README.legacy.ru.md](docs/README.legacy.ru.md) for attribution and historical reference. Use the current R12 guide above instead of applying obsolete configuration assumptions.
