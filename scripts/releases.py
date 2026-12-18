"""Versioned firmware bundles and Alpha promotion (stdlib only)."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
from datetime import datetime, timezone
import zipfile

ROOT = Path(__file__).resolve().parents[1]
VERSION = re.compile(r"^v?\d+\.\d+\.\d+-(alpha|beta)\.\d+$")
STABLE_VERSION = re.compile(r"^v\d+\.\d+\.\d+$")
# First public set. LD2451 stays out until a real vehicle test exists.
PUBLIC_IDS = (
    "r60abd1", "ld2450", "ld2452", "ld2453", "ld2454",
    "ld2410b", "ld2410c", "ld2411s", "ld2412", "ld2420", "rd03e",
)


def read(path):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def write(path, data):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def safe_path(value):
    if not isinstance(value, str) or not re.fullmatch(r"[A-Za-z0-9_./-]+", value):
        raise ValueError(f"Unsafe asset path: {value!r}")
    if value.startswith("/") or any(part in ("..", ".", "") for part in value.split("/")):
        raise ValueError(f"Unsafe asset path: {value!r}")
    return value


def channel(version):
    """alpha / beta keep their historical tags. stable is a separate vX.Y.Z tag.

    Stable is software-verified only until a maintainer records hardware
    evidence. It never inherits Beta's hardware_tested flag and never becomes
    the stable OTA alias by itself.
    """
    if isinstance(version, str) and STABLE_VERSION.fullmatch(version):
        return "stable"
    match = VERSION.fullmatch(version) if isinstance(version, str) else None
    if not match:
        raise ValueError("Use vX.Y.Z-alpha.N, vX.Y.Z-beta.N, or vX.Y.Z")
    return match[1]


# Local candidate builds keep the historical development identity: a pinned
# v0.0.0-local.<YYYYMMDD> tag. Only digits and dots, so the value can never
# carry path separators.
LOCAL_CANDIDATE_VERSION = re.compile(r"^v0\.0\.0-local\.\d{8}$")


def candidate_channel(version):
    """Channel for one candidate build: a strict Alpha tag or the local format.

    Candidate builds never produce Beta. A Beta release is only created by
    promote() from already tested Alpha bytes, so any Beta, malformed or
    non-string value is rejected here with the file system untouched.
    """
    if not isinstance(version, str):
        raise ValueError(
            "Candidate builds need vX.Y.Z-alpha.N or v0.0.0-local.YYYYMMDD; "
            "Beta is only promoted from tested Alpha bytes"
        )
    try:
        if channel(version) == "alpha":
            return "alpha"
    except ValueError:
        pass
    if LOCAL_CANDIDATE_VERSION.fullmatch(version):
        return "development"
    raise ValueError(
        "Candidate builds need vX.Y.Z-alpha.N or v0.0.0-local.YYYYMMDD; "
        "Beta is only promoted from tested Alpha bytes"
    )


def catalog(root=ROOT):
    """Public firmware targets come from release-targets.json, not README.md.

    The user README no longer carries a progress table. A Completed row here
    is the build/publish decision. The public set is exactly the first eleven
    models; LD2451 must not appear.
    """
    data = read(root / "release-targets.json")
    models = []
    seen = set()
    for radar in data["radars"]:
        if radar["status"] != "Completed":
            continue
        if radar["id"] in seen:
            raise ValueError(f"Duplicate target id: {radar['id']}")
        if radar["id"] == "ld2451":
            raise ValueError("LD2451 is not a public firmware target")
        if radar["id"] not in PUBLIC_IDS:
            raise ValueError(f"{radar['id']} is not in the public set")
        seen.add(radar["id"])
        if radar["dimension"] not in ("1D", "2D") or radar["chipFamily"] != "ESP32-C3":
            raise ValueError("Unsupported dimension or chip")
        config = root / safe_path(radar["config"])
        if not config.is_file():
            raise ValueError(f"Missing configuration: {config}")
        core = (root / f"tests/common/{radar['id']}.yaml").read_text(encoding="utf-8")
        if not re.search(r"(?m)^\s+tx_pin:\s+GPIO21\b", core) or not re.search(r"(?m)^\s+rx_pin:\s+GPIO20\b", core):
            raise ValueError("ESP32-C3 UART must be TX21/RX20")
        models.append(radar)
    if set(seen) != set(PUBLIC_IDS):
        raise ValueError(f"Public set mismatch: {sorted(seen)}")
    if not models:
        raise ValueError("No Completed models")
    for board in data["boards"]:
        if board["chipFamily"] != "ESP32-C3" or board["uart"] != {"tx": 21, "rx": 20}:
            raise ValueError("Invalid board UART/chip")
    return models, data["boards"]


def stamp(config, version):
    ch = channel(version)
    if ch not in ("alpha", "stable"):
        raise ValueError("Only Alpha or Stable builds; Beta promotes tested Alpha bytes")
    path = ROOT / safe_path(config)
    text = path.read_text(encoding="utf-8")
    text, count = re.subn(r'(?m)^(\s*version:\s*)["\']?dev["\']?(\s*(?:#.*)?)$', lambda m: f'{m[1]}"{version}"{m[2]}', text)
    if count != 1:
        raise ValueError("Expected exactly one version: dev placeholder")
    ch = channel(version)
    if re.search(r'(?m)^\s*release_channel:\s*["\']?(?:dev|development)["\']?', text):
        text, ch_count = re.subn(r'(?m)^(\s*release_channel:\s*)["\']?(?:dev|development)["\']?(\s*(?:#.*)?)$', lambda m: f'{m[1]}{ch}{m[2]}', text)
        if ch_count != 1:
            raise ValueError("Expected exactly one release_channel placeholder")
    elif "mmwave_host:" in text:
        # An mmwave_host block without a dev/development placeholder cannot be
        # stamped safely: keeping its channel would disagree with the stamped
        # version and duplicating or rewriting the block risks malformed YAML.
        # Refuse and let the maintainer fix the source configuration.
        raise ValueError("mmwave_host block has no release_channel: dev placeholder to stamp")
    # A factory without mmwave_host is not an MWCP model: only the project
    # version is stamped and no host block is invented for it.
    path.write_text(text, encoding="utf-8")


def metadata(version, commit, esphome):
    if not re.fullmatch(r"[a-f0-9]{40}", commit):
        raise ValueError("A full source commit is required")
    ch = channel(version)
    meta = {"schemaVersion": 1, "id": version, "version": version, "channel": ch,
            "binaryVersion": version, "sourceCommit": commit, "esphomeVersion": esphome,
            "publishedAt": datetime.now(timezone.utc).isoformat(), "firmware": [], "files": {}}
    # Software status and hardware status stay separate. A Stable candidate
    # built here has not been tested on hardware.
    if ch == "stable":
        meta["hardwareTested"] = False
        meta["hardwareTestEvidence"] = ""
    return meta


def referenced_files(manifest):
    files = set()
    for build in manifest.get("builds", []):
        for part in build.get("parts", []):
            if not isinstance(part.get("offset"), int) or part["offset"] < 0:
                raise ValueError("Invalid flash offset")
            files.add(safe_path(part["path"]))
        ota = build.get("ota")
        if ota:
            files.add(safe_path(ota["path"]))
    return files


def checked_manifest_files(manifest, read_asset):
    """Check the hashes declared by build-action, not just our bundle hashes."""
    files = {name: read_asset(name) for name in referenced_files(manifest)}
    if not files or any(not data for data in files.values()):
        raise ValueError("Missing or empty firmware artifacts")
    for build in manifest.get("builds", []):
        entries = list(build.get("parts", []))
        if build.get("ota"):
            entries.append(build["ota"])
        for entry in entries:
            data = files[entry["path"]]
            for algorithm, length in (("md5", 32), ("sha256", 64)):
                if algorithm in entry:
                    expected = entry[algorithm]
                    if not isinstance(expected, str) or not re.fullmatch(rf"[a-f0-9]{{{length}}}", expected):
                        raise ValueError(f"Invalid {algorithm} checksum: {entry['path']}")
                    if hashlib.new(algorithm, data).hexdigest() != expected:
                        raise ValueError(f"{algorithm} checksum mismatch: {entry['path']}")
    return files


def find_build_manifest(build_dir, radar_id):
    # build-action v7 uses the lower-case variant (esp32c3), not chipFamily
    # (ESP32-C3). Accept both layouts, plus download-artifact's outer prefix.
    names = {f"{radar_id}-esp32c3", f"{radar_id}-esp32-c3"}
    candidates = [path for path in Path(build_dir).rglob("manifest.json")
                  if path.parent.name.lower().removeprefix("firmware-") in names]
    # download-artifact v8 flattens a single artifact into the requested root.
    # With no model directory, require the ESPHome project identity instead of
    # guessing from the current catalog (which may contain multiple models).
    root_manifest = Path(build_dir) / "manifest.json"
    if root_manifest.is_file() and root_manifest not in candidates:
        if read(root_manifest).get("name") == f"mmwave.{radar_id}":
            candidates.append(root_manifest)
    if len(candidates) != 1:
        raise ValueError(f"Expected one manifest for {radar_id}, found {candidates}")
    return candidates[0]


def package(build_dir, output, version, commit, esphome):
    if channel(version) not in ("alpha", "stable") or not re.fullmatch(r"\d+\.\d+\.\d+", esphome):
        raise ValueError("Alpha or Stable needs a pinned numeric ESPHome version")
    models, boards = catalog()
    meta = metadata(version, commit, esphome)
    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(output / "firmware-bundle.zip", "w", zipfile.ZIP_DEFLATED) as bundle:
        for radar in models:
            folder = f"{radar['id']}-ESP32-C3"
            manifest_path = find_build_manifest(build_dir, radar["id"])
            manifest = read(manifest_path)
            if manifest.get("version") != version or len(manifest.get("builds", [])) != 1 or manifest["builds"][0].get("chipFamily") != "ESP32-C3":
                raise ValueError("Build version/chip mismatch")
            if not manifest["builds"][0].get("parts") or not manifest["builds"][0].get("ota"):
                raise ValueError("Both factory and OTA artifacts are required")
            files = checked_manifest_files(manifest, lambda rel: (manifest_path.parent / rel).read_bytes())
            files["manifest.json"] = manifest_path.read_bytes()
            for rel, content in sorted(files.items()):
                key = f"{folder}/{rel}"
                meta["files"][key] = sha(content)
                bundle.writestr(key, content)
            meta["firmware"].append({"radarId": radar["id"], "chipFamily": "ESP32-C3",
                "boardIds": [b["id"] for b in boards if b["chipFamily"] == radar["chipFamily"]],
                "manifest": f"firmware/{version}/{folder}/manifest.json",
                "manifestSha256": meta["files"][f"{folder}/manifest.json"]})
    meta["bundleSha256"] = sha((output / "firmware-bundle.zip").read_bytes())
    write(output / "release.json", meta)
    validate_bundle(meta, output / "firmware-bundle.zip")


def validate_bundle(meta, bundle_path):
    if meta.get("schemaVersion") != 1 or channel(meta["version"]) != meta["channel"] or meta["id"] != meta["version"]:
        raise ValueError("Invalid release metadata")
    if not re.fullmatch(r"[a-f0-9]{40}", meta["sourceCommit"]):
        raise ValueError("Invalid source commit")
    binary_channel = channel(meta["binaryVersion"])
    if binary_channel not in ("alpha", "stable"):
        raise ValueError("Only Alpha or Stable binaries may be built or promoted")
    if meta["channel"] in ("alpha", "stable") and meta["binaryVersion"] != meta["version"]:
        raise ValueError("Built binary version mismatch")
    if meta["channel"] == "stable":
        tested = meta.get("hardwareTested")
        evidence = meta.get("hardwareTestEvidence")
        # bool is a subclass of int; reject 0/1 and strings explicitly.
        if type(tested) is not bool or not isinstance(evidence, str):
            raise ValueError("Stable hardwareTested must be a boolean and evidence a string")
        if tested:
            raise ValueError("Stable hardware qualification is not enabled")
    if meta["channel"] == "beta":
        if channel(meta.get("binaryVersion")) != "alpha" or meta.get("promotedFrom") != meta["binaryVersion"]:
            raise ValueError("Beta can only promote an Alpha binary")
        evidence = meta.get("hardwareTestEvidence")
        if not isinstance(evidence, str) or not evidence.strip():
            raise ValueError("Beta requires a tested Alpha provenance")
    datetime.fromisoformat(meta["publishedAt"].replace("Z", "+00:00"))
    if sha(Path(bundle_path).read_bytes()) != meta["bundleSha256"]:
        raise ValueError("Bundle checksum mismatch")
    with zipfile.ZipFile(bundle_path) as bundle:
        names = bundle.namelist()
        if len(names) != len(set(names)) or set(names) != set(meta["files"]):
            raise ValueError("Unexpected / duplicate bundle files")
        for name in names:
            safe_path(name)
            if sha(bundle.read(name)) != meta["files"][name]:
                raise ValueError(f"Checksum mismatch: {name}")
        if not meta["firmware"]:
            raise ValueError("Empty firmware release")
        seen = set()
        _, boards = catalog()
        legal_boards = {board["id"] for board in boards if board.get("chipFamily") == "ESP32-C3"}
        for target in meta["firmware"]:
            folder = f"{target['radarId']}-ESP32-C3"
            safe_path(folder)
            if target["radarId"] in seen or target["chipFamily"] != "ESP32-C3" or not target["boardIds"] or any(board not in legal_boards for board in target["boardIds"]):
                raise ValueError("Invalid firmware target")
            if target["radarId"] not in PUBLIC_IDS and meta["channel"] == "stable":
                raise ValueError("Stable contains a model outside the public set")
            seen.add(target["radarId"])
            key = f"{folder}/manifest.json"
            if target["manifest"] != f"firmware/{meta['version']}/{key}" or target["manifestSha256"] != meta["files"].get(key):
                raise ValueError("Manifest path/checksum mismatch")
            if not target["manifest"].startswith(f"firmware/{meta['version']}/{target['radarId']}-ESP32-C3/"):
                raise ValueError("Manifest path does not belong to the target model")
            manifest = json.loads(bundle.read(key))
            declared = manifest.get("name")
            if isinstance(declared, str):
                foreign = set()
                for other in PUBLIC_IDS:
                    if other == target["radarId"]:
                        continue
                    foreign.update({f"mmwave.{other}", other, f"mmwave-radar.{other}"})
                own_project = declared in {f"mmwave.{target['radarId']}", target["radarId"], f"mmwave-radar.{target['radarId']}"}
                if declared in foreign or (declared.startswith("mmwave.") and not own_project) or (declared.startswith("mmwave-radar.") and not own_project):
                    raise ValueError("Manifest identity does not match the target model")
            if manifest["version"] != meta["binaryVersion"] or len(manifest.get("builds", [])) != 1 or manifest["builds"][0]["chipFamily"] != "ESP32-C3":
                raise ValueError("Manifest version/chip mismatch")
            if not manifest["builds"][0].get("parts") or not manifest["builds"][0].get("ota"):
                raise ValueError("Factory and OTA required")
            for rel in referenced_files(manifest):
                if f"{folder}/{rel}" not in names:
                    raise ValueError("Missing firmware part")
            checked_manifest_files(manifest, lambda rel, folder=folder: bundle.read(f"{folder}/{rel}"))
        if meta["channel"] == "stable" and set(seen) != set(PUBLIC_IDS):
            raise ValueError("A Stable release must contain exactly the public eleven models")
    return meta


def promote(source, output, version, evidence):
    source, output = Path(source), Path(output)
    meta = read(source / "release.json")
    validate_bundle(meta, source / "firmware-bundle.zip")
    if meta["channel"] != "alpha" or channel(version) != "beta" or not evidence.strip():
        raise ValueError("Beta requires a tested Alpha and hardware test evidence")
    if version.split("-beta.")[0] != meta["version"].split("-alpha.")[0]:
        raise ValueError("Promote within the same X.Y.Z version")
    old = meta["version"]
    meta.update(id=version, version=version, channel="beta", promotedFrom=old,
                hardwareTestEvidence=evidence, publishedAt=datetime.now(timezone.utc).isoformat())
    for target in meta["firmware"]:
        target["manifest"] = target["manifest"].replace(f"firmware/{old}/", f"firmware/{version}/", 1)
    output.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source / "firmware-bundle.zip", output / "firmware-bundle.zip")
    write(output / "release.json", meta)
    validate_bundle(meta, output / "firmware-bundle.zip")


def gh(*args):
    return subprocess.check_output(["gh", *args], text=True, encoding="utf-8")


def download_release(repo, tag, directory):
    if channel(tag) not in ("alpha", "beta", "stable"):
        raise ValueError("Invalid tag")
    Path(directory).mkdir(parents=True, exist_ok=True)
    gh("release", "download", tag, "--repo", repo, "--pattern", "release.json", "--pattern", "firmware-bundle.zip", "--dir", str(directory))
    meta = validate_bundle(read(Path(directory) / "release.json"), Path(directory) / "firmware-bundle.zip")
    if meta["version"] != tag:
        raise ValueError("Release tag mismatch")
    return meta




def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("catalog")
    p = sub.add_parser("stamp"); p.add_argument("config"); p.add_argument("version")
    p = sub.add_parser("package")
    for name in ("build_dir", "output", "version", "commit", "esphome"):
        p.add_argument(name)
    p = sub.add_parser("promote")
    for name in ("source", "output", "version", "evidence"):
        p.add_argument(name)
    p = sub.add_parser("download")
    for name in ("repo", "tag", "directory"):
        p.add_argument(name)
    args = vars(parser.parse_args()); command = args.pop("command")
    if command == "catalog":
        print(json.dumps([r["config"] for r in catalog()[0]]))
    else:
        {"stamp": stamp, "package": package, "promote": promote, "download": download_release}[command](**args)


if __name__ == "__main__":
    main()
