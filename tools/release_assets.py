#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Sign a tagged RenewOS bundle and collect the verified GitHub release assets."""

import argparse
import json
import shutil
import subprocess
import tempfile
from pathlib import Path

import bundle
from export_bundle import PUBLIC_RENEW_UI, release_version, validate_system_pair
from release import ROOT, renew_candidate, sdk_name
from renew_acceptance import sha256, verify_device_evidence


def invoke(renewos, *arguments):
    result = subprocess.run(
        [str(renewos), "bundle", *map(str, arguments), "--json"],
        capture_output=True,
        text=True,
    )
    if result.returncode:
        raise ValueError(result.stdout.strip() or result.stderr.strip())
    return json.loads(result.stdout)


def collect(
    directory, output, renewos, seed, key, version, *, renew_device_evidence=None
):
    if output.exists() or output.is_symlink():
        raise ValueError(f"Release asset directory already exists: {output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(
        prefix=".release-assets-", dir=output.parent
    ) as tmp:
        staging = Path(tmp)
        assets = staging / "assets"
        assets.mkdir()
        target = "classic"
        package = staging / target
        built = directory / target
        path = built / "accepted.json"
        if not path.is_file():
            raise ValueError("Signing RenewOS requires a tagged acceptance receipt")
        receipt = json.loads(bundle.read(path, 16 * 1024))
        accepted = receipt.get("candidate") if isinstance(receipt, dict) else None
        tag = accepted.get("tag") if isinstance(accepted, dict) else None
        try:
            accepted_version = release_version(tag)
        except ValueError as error:
            raise ValueError(
                "Signing RenewOS requires a tagged acceptance receipt"
            ) from error
        if version != accepted_version:
            raise ValueError(f"Release identity mismatch: {target}")
        shutil.copytree(built / "package", package, symlinks=True)
        # Recheck clean HEAD and the actual staged bytes even without device logs.
        candidate = renew_candidate(built, PUBLIC_RENEW_UI, package, tag)
        if candidate != accepted:
            raise ValueError("Signing receipt does not match this candidate")
        artifacts = candidate["artifacts"]
        validate_system_pair(
            package / f"{artifacts['system']}.blob",
            package / f"{artifacts['osos_data']}.blob",
        )
        if "evidence_sha256" in receipt:
            if not renew_device_evidence:
                raise ValueError(
                    "The tagged build carries device evidence; supply the same file"
                )
            digest = verify_device_evidence(renew_device_evidence, candidate)
            if receipt["evidence_sha256"] != digest:
                raise ValueError("Device evidence changed since the tagged build")
        elif renew_device_evidence:
            raise ValueError("Device evidence was not part of the tagged build")
        invoke(renewos, "sign", "--directory", package, "--seed", seed)
        report = invoke(renewos, "inspect", "--directory", package, "--key", key)
        manifest = report["manifest"]
        if (
            manifest["compatibility"]["target"] != target
            or manifest["version"] != version
            or manifest["purpose"] != "release"
            or sha256(package / "manifest.json") != artifacts["manifest"]
        ):
            raise ValueError(f"Release identity mismatch: {target}")
        invoke(
            renewos,
            "pack",
            "--directory",
            package,
            "--out",
            assets / f"renewos-{target}.zip",
        )
        for name in ("manifest.json", "manifest.json.sig"):
            shutil.copyfile(package / name, assets / f"{target}-{name}")
        for digest in manifest["assets"]:
            name = f"{digest}.blob"
            if not (assets / name).exists():
                shutil.copyfile(package / name, assets / name)
        for name in (
            "renewos-source.tar.gz",
            "rockbox-source.tar.gz",
            f"{sdk_name()}.tar.gz",
        ):
            shutil.copyfile(directory / name, assets / name)
        shutil.copyfile(ROOT / "COPYING", assets / "COPYING")
        checksums = [
            f"{sha256(path)}  {path.name}\n" for path in sorted(assets.iterdir())
        ]
        (assets / "SHA256SUMS").write_text("".join(checksums))
        assets.rename(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", type=Path, default=ROOT / "build/releases")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--renewos", type=Path, required=True)
    parser.add_argument("--seed", type=Path, required=True)
    parser.add_argument("--key", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--renew-device-evidence", type=Path)
    args = parser.parse_args()
    collect(
        args.directory,
        args.out,
        args.renewos.resolve(),
        args.seed,
        args.key,
        args.version,
        renew_device_evidence=args.renew_device_evidence,
    )


if __name__ == "__main__":
    main()
