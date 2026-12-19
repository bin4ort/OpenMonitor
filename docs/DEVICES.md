# Test device matrix (sanitized)

| Target | Role | OS | Notes |
|---|---|---|---|
| Google Pixel 10 Pro XL | physical QA — hardened AOSP baseline | GrapheneOS, Android 17 (API 37) | no GMS; F-Droid preinstalled |
| Samsung Galaxy XCover 5 (SM-G525F) | physical QA — heavy OEM variance | Android 14 (API 34), One UI 6.x | Exynos; runs in compat mode (< targetSdk) |
| VM server (KVM) | headless emulator + host tests | Android emulator, API 37 x86_64 primary | AVD disk on shared NAS storage (user rule) |

Exact OS builds on physical devices confirmed by the M0 capability probe.
