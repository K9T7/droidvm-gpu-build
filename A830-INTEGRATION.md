Based on Gl1ch5/droidvm-win11-gpu-driver build-42 (f97d539), AGPL-3.0.
Original authors anonymix007 / DroidVM and Gl1ch5; original license retained.
Guest: Windows ARM64, WingPU KMD, DXVK, vkd3d, Turnip, Vulkan loader.
Host: K9T7/crosvm V3 + 2D offset fix and reference virgl attach patch.
Profile: 4096 MiB guest memory, 64 MiB DRM2KGSL pool, GPA 0x17c000000.
Do not use this profile with Venus or a different guest memory/pool size.
Unverified on Adreno 830/Windows 26300; DX12 and artifact-free rendering not promised.
