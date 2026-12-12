# Firmware releases

This repository owns ESPHome components, MWCP firmware and published firmware bundles. The website and Web Serial console are maintained in [mmwave-flasher](https://github.com/zomco/mmwave-flasher).

`release-targets.json` is the firmware build inventory. `python scripts/releases.py catalog` validates Completed status against README, factory YAML and ESP32-C3 TX21/RX20. It does not read a website checkout. Only accepted models are released.

Run the **Publish** workflow explicitly on main with a version `vX.Y.Z-alpha.N` or `vX.Y.Z-beta.N`. Alpha requires an explicit ESPHome version and builds the accepted targets. Beta promotes a published and hardware-tested Alpha bundle with evidence; it does not rebuild bytes. Daily commits do not publish firmware.

Permanent assets are `release.json` and `firmware-bundle.zip`. Keep their schema, checksums, per-model paths and binary identity compatible. Beta may retain the tested Alpha binary version. Packaging/promotion validation is in scripts/releases.py; run `python -m unittest discover -s tests -p test_releases.py -v`.

After a release succeeds, separately trigger **Publish GitHub Pages in mmwave-flasher** to refresh available versions. There is no Pages workflow in this repository. Website-only updates must not compile or republish firmware. See the [Pages operation guide](https://github.com/zomco/mmwave-flasher/blob/main/docs/PUBLISHING.md) for deployment approval and domain cutover.

## Wi-Fi scan dependency

Alpha builds use ESPHome **2026.9.1 with the reviewed scan-ownership patch**.
`scripts/firmware-builder.Dockerfile` applies the hash-checked patch inside the
actual compiler image; `release_build_entry.py` refuses pristine or mismatched
sources before invoking the upstream build-action v7 packager. Applying the
patch to the GitHub runner alone does not patch a build-action container.
The output names and complete manifests still come from the upstream packager.

Local builds must also use the patched dependency. The workspace LAN and
devcontainer Dockerfile applies the patch via `deploy/lan/esphome.Dockerfile`;
an already running image must be rebuilt to pick up a patch revision.
For an isolated command-line environment use:

```sh
python scripts/build_host_profile.py --mode patched --venv .venv-host --yaml tests/r60abd1-esp32c3-host.yaml
```

A stock build remains supported, but explicitly warns at code generation that
`wifi.scan` will return `UNSUPPORTED`. This preserves scan ownership instead of
returning cached results from unrelated background scans. An existing device
needs a newly compiled, patched firmware upload; updating the website alone
cannot enable scanning. Rebuilding/redeploying dashboards and uploading
firmware require the appropriate separate authorization.

The scan path is shared by every target in `release-targets.json`; there is no
model-specific scan implementation to copy. The current patch allows an
AP-only device's completed bootstrap scan to be followed by a user scan even
when its public state still says `STA_SCANNING`. The ownership coordinator
continues to reject genuinely outstanding scans. A stale main-loop timestamp
also cannot immediately expire a newly started scan. Release checks run
`tests/test_release_scan_gate.py` against the actual patch gate and production
scan lifecycle, including the clock-order and rollover cases.

Old patched Python environments are rejected by the new post-image hashes.
Use a fresh isolated environment rather than bypassing the hash checks. A
source-generation matrix confirms the scan defines for each profile; it does
not replace per-target firmware compilation or hardware evidence. Published
firmware retains its original capabilities until a new release is built and
uploaded.
