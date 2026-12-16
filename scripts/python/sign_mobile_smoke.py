"""Create a development-signed copy of the M1 iOS smoke app using a local profile."""

import argparse
import datetime
import hashlib
from pathlib import Path
import plistlib
import shutil
import subprocess
import tempfile

from mobile_probe import Host, decode_profile


def validate_profile(profile, channel):
    now = datetime.datetime.now(datetime.timezone.utc).replace(tzinfo=None)
    if not profile or profile["ExpirationDate"] <= now or "iOS" not in profile.get("Platform", []):
        raise ValueError("Select a current iOS provisioning profile.")
    grants = profile["Entitlements"]
    device = bool(profile.get("ProvisionedDevices"))
    if (channel not in ("development", "ad-hoc", "app-store") or profile.get("ProvisionsAllDevices")
            or device != (channel != "app-store")
            or grants.get("get-task-allow") is not (channel == "development")
            or (channel == "app-store" and grants.get("beta-reports-active") is not True)
            or (channel != "development" and "*" in grants["application-identifier"])):
        raise ValueError(f"Select an iOS {channel} profile for this application and signing channel.")
    return grants


def sign(source, destination, profile_path, use_profile_identifier, *, channel="development", libraries=()):
    if destination.exists() or not source.is_dir() or source.suffix != ".app" or destination.suffix != ".app":
        raise ValueError("Supply a built .app and a new .app destination.")
    profile = decode_profile(Host(), profile_path)
    grants = validate_profile(profile, channel)
    identifiers = subprocess.check_output(["security", "find-identity", "-v", "-p", "codesigning"], text=True)
    identity = next((digest for cert in profile["DeveloperCertificates"]
                     if (digest := hashlib.sha1(cert).hexdigest().upper()) in identifiers), None)
    if identity is None:
        raise ValueError("Install the signing identity authorized by this profile in Keychain.")
    info = plistlib.loads((source / "Info.plist").read_bytes())
    prefix, allowed = grants["application-identifier"].split(".", 1)
    identifier = info["CFBundleIdentifier"]
    if use_profile_identifier and "*" not in allowed:
        identifier = allowed
    if not (identifier == allowed or (allowed.endswith("*") and identifier.startswith(allowed[:-1]))):
        raise ValueError("Configure LUDUS_MOBILE_BUNDLE_ID to match this profile.")
    info["CFBundleIdentifier"] = identifier
    entitlements = {"application-identifier": f"{prefix}.{identifier}", "get-task-allow": grants["get-task-allow"],
                    "com.apple.developer.team-identifier": grants["com.apple.developer.team-identifier"]}
    if channel == "app-store":
        entitlements["beta-reports-active"] = True
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as scratch:
        bundle = Path(scratch) / destination.name
        shutil.copytree(source, bundle)
        (bundle / "Info.plist").write_bytes(plistlib.dumps(info))
        shutil.copyfile(profile_path, bundle / "embedded.mobileprovision")
        # Runtime libraries the executable loads through @executable_path, such as
        # a sanitizer runtime; each is signed before the bundle seals it.
        for library in libraries:
            embedded = bundle / Path(library).name
            shutil.copyfile(library, embedded)
            subprocess.run(["codesign", "--force", "--sign", identity, str(embedded)], check=True)
        entitlement_file = Path(scratch) / "entitlements.plist"
        entitlement_file.write_bytes(plistlib.dumps(entitlements))
        subprocess.run(["codesign", "--force", "--sign", identity, "--entitlements", str(entitlement_file),
                        "--generate-entitlement-der", str(bundle)], check=True)
        subprocess.run(["codesign", "--verify", "--strict", str(bundle)], check=True)
        bundle.rename(destination)
    return entitlements["com.apple.developer.team-identifier"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--profile", required=True, type=Path)
    parser.add_argument("--use-profile-identifier", action="store_true",
                        help="Use this profile's exact bundle ID. Installing this build updates the app with that ID.")
    args = parser.parse_args()
    try:
        sign(args.source, args.destination, args.profile, args.use_profile_identifier)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Development signing failed ({error}).\n")


if __name__ == "__main__":
    main()
