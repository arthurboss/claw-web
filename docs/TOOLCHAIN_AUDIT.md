# Toolchain audit (2026-12-09)

Audit of `package.json`, `yarn.lock` and `android/` as of `cc7dd26`. Nothing was changed. Versions come from the npm and Google Maven registries; compatibility statements come from the linked docs. No Android build was run.

## Summary

- Vite 6.4.3 is affected by [CVE-2026-140097](https://www.cve.org/CVERecord?id=CVE-2026-140097), a critical dev-server RCE (4.0.0 to before 6.4.6, also parts of 7.x and 8.x up to 8.3.6). `yarn audit` does not report it yet. The Vite 8 upgrade branch addresses it.
- `vite.config.js` binds `server` and `preview` to `0.0.0.0`, so the dev server is reachable from the LAN.
- `yarn audit` reports 43 other advisories (2 critical, 29 high, 11 moderate, 1 low), all in devDependencies. None ships in the APK or web build.
- The Android setup matches what Capacitor 8 documents (Gradle 8.14.3, AGP 8.13.0, compileSdk/targetSdk 36). targetSdk 36 meets the current Google Play requirement.
- No known compatibility issue was found for Capacitor 8 on SDK 36. Newer SDK, AGP 9 and Gradle 9 belong to a Capacitor 9 migration.

## npm packages

| Package | Current | Latest in major | Latest | Upgrade risk |
|---|---|---|---|---|
| vite | 6.4.3 | 6.4.6+ | 8.4.2 | 6.4.x low, 8.x high |
| @capacitor/core | 8.6.0 | 8.6.3 | 9.1.1 | patch low, major high |
| @capacitor/android | 8.6.0 | 8.6.3 | 9.1.1 | patch low, major high |
| @capacitor/cli | 8.6.0 | 8.6.3 | 9.1.1 (Node >= 24) | patch low, major high |
| @capacitor/haptics | 8.0.2 | 8.0.2 | 9.0.0 | moves with core 9 |
| @capacitor/assets | 4.0.0 | 4.0.0 | 4.0.0 | current |

## Android

| Item | Current | Latest stable | Note |
|---|---|---|---|
| Gradle wrapper | 8.14.3 | 9.9.3 | stay while on AGP 8; no `distributionSha256Sum` set |
| Android Gradle Plugin | 8.13.0 | 8.13.2 / 9.5.3 | 8.13.2 is low risk |
| google-services | 4.4.4 | 4.6.0 | only applied with `google-services.json` |
| compileSdk / targetSdk | 36 / 36 | 37 (Capacitor 9) | |
| minSdk | 24 | 26 (Capacitor 9) | raising it drops Android 7 |
| androidx appcompat | 1.7.1 | 1.8.0 | low |
| androidx core | 1.17.0 | 1.19.1 | low to medium |
| androidx activity | 1.11.0 | 1.13.0 | low to medium |
| androidx fragment | 1.8.9 | 1.9.1 | low |
| androidx webkit | 1.14.0 | 1.18.0 | medium, test on device |
| coordinatorlayout, splashscreen, junit, espresso | | | current |

## Advisories (dev tooling only)

| Chain | Packages | Fix |
|---|---|---|
| vite | 5 GHSAs, patched in 6.4.4 (e.g. GHSA-587h-7wmj-h5pm, GHSA-r825-w8mm-5pxw), plus postcss, nanoid, source-map-js | Vite upgrade and lock refresh |
| @capacitor/assets | cross-spawn (critical, GHSA-ghv9-86vm-4v8m), uuid | likely a lock refresh (not tried) |
| @capacitor/cli | tar (23 advisories), glob, minimatch | most need tar >= 8; cli 8.6.3 still requires `tar ^7.5.3`, so this needs an untested `resolutions` override |

## Proposed changes, in order

1. Upgrade Vite (separate branch). Consider binding the dev server to `localhost` unless LAN testing is needed.
2. Capacitor core, android and cli 8.6.0 to 8.6.3.
3. AGP 8.13.0 to 8.13.2, keeping Gradle 8.14.3. Build the APK and test on a device.
4. Refresh the lockfile for transitive advisories; test `cap copy` before keeping any `tar` override.
5. Add `distributionSha256Sum` to `gradle-wrapper.properties`.
6. AndroidX minor bumps, tested on a device.
7. Capacitor 9 as its own task: Node 24, Gradle 9.8.2, AGP 9.4.1, compileSdk/targetSdk 37, minSdk 26, edge-to-edge and System Bars changes.

## Sources

- [Capacitor 8 upgrade guide](https://capacitorjs.com/docs/updating/8-0)
- [Capacitor 9 upgrade guide](https://capacitorjs.com/docs/updating/9-0)
- [AGP 9.0 release notes](https://developer.android.com/build/releases/agp-9-0-0-release-notes)
- [Google Play target API policy](https://support.google.com/googleplay/android-developer/answer/11926878)
