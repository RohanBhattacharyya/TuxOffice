# SPDX-License-Identifier: LGPL-2.1-or-later
"""Prepare an ODT configuration and download its Click-to-Run source tree.

Click-to-Run's own downloader under Wine manages ~100 KiB/s; plain parallel
curl against the same CDN saturates the link. The resulting tree is the
layout ODT expects for <Add SourcePath=...>.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor

RELEASES = "https://clients.config.office.net/releases/v1.0/OfficeReleases"
CHANNELS = {
    "Current": "492350f6-3a01-4f97-b9c0-c7c6ddf67d60",
    "CurrentPreview": "64256afe-f5d9-4f86-8936-8840a6a4f5be",
    "BetaChannel": "5440fd1f-7ecb-4221-8110-145efaa6372f",
    "MonthlyEnterprise": "55336b82-a18d-4dd6-b5f6-9e5095c314a6",
    "SemiAnnual": "7ffbc6bf-bc32-4f92-8982-f9dd17fd3114",
    "SemiAnnualPreview": "b8f9b850-328d-4355-9145-c59439a0c4cf",
    "PerpetualVL2024": "7983bac0-e531-40cf-be00-fd24fe66619c",
    "PerpetualVL2021": "5030841d-c919-4594-8d2d-84ae4f96e58e",
}
LCIDS = {
    "en-us": 1033, "en-gb": 2057, "de-de": 1031, "fr-fr": 1036, "es-es": 3082,
    "it-it": 1040, "pt-br": 1046, "pt-pt": 2070, "nl-nl": 1043, "pl-pl": 1045,
    "ru-ru": 1049, "ja-jp": 1041, "zh-cn": 2052, "zh-tw": 1028, "ko-kr": 1042,
    "sv-se": 1053, "da-dk": 1030, "nb-no": 1044, "fi-fi": 1035, "tr-tr": 1055,
    "cs-cz": 1029, "hu-hu": 1038, "uk-ua": 1058, "ar-sa": 1025, "he-il": 1037,
    "th-th": 1054,
}


def latest(channel):
    # The release service rejects urllib's default user agent; curl is fine.
    out = subprocess.run(["curl", "-fsSL", RELEASES], check=True, capture_output=True).stdout
    for c in json.loads(out):
        if c["channelId"] in (channel, CHANNELS[channel]):
            return c["latestVersion"]
    raise SystemExit("unknown channel: %s" % channel)


def fetch(url, dest):
    dest.parent.mkdir(parents=True, exist_ok=True)
    # Older versions wrote directly to the final filename. Resume those
    # files too, since a download interrupted by an earlier installer may
    # otherwise look like a cache hit.
    part = dest if dest.is_file() else dest.with_name(dest.name + ".part")
    subprocess.run(["curl", "-fsSL", "--retry", "5", "-C", "-", "-o", part, url], check=True)
    if part != dest:
        part.replace(dest)
    return dest


def download(dest, channel, bits, version, languages):
    xarch = "x64" if bits == "64" else "x86"
    base = f"https://officecdn.microsoft.com/pr/{CHANNELS[channel]}/Office/Data"
    out = dest / "Office" / "Data"
    # The channel's unversioned index may point at a newer build.
    index = f"v{bits}_{version}.cab"
    files = [f"i{bits}0.cab", f"s{bits}0.cab", f"stream.{xarch}.x-none.dat"]
    for lang in languages:
        lcid = LCIDS[lang]
        files += [f"i{bits}{lcid}.cab", f"s{bits}{lcid}.cab", f"stream.{xarch}.{lang}.dat"]
    jobs = [(f"{base}/{index}", out / index)]
    jobs += [(f"{base}/{version}/{name}", out / version / name) for name in files]

    with ThreadPoolExecutor(max_workers=8) as pool:
        for path in pool.map(lambda j: fetch(*j), jobs):
            print(f"  {path.relative_to(dest)}", file=sys.stderr)


def prepare(config, addons, installed):
    add = config.find("Add")
    if add is None or len(config.findall("Add")) != 1:
        raise ValueError("expected one Add element in the Office configuration")

    if addons:
        if installed:
            if not all(installed.get(key) for key in ("VersionToReport", "Platform", "AudienceId")):
                raise ValueError("could not determine the installed Click-to-Run build")
            channel = next((name for name, guid in CHANNELS.items()
                            if guid == installed["AudienceId"].lower()), None)
            if not channel:
                raise ValueError(f"unsupported installed Office channel: {installed['AudienceId']}")
            add.set("Channel", channel)
            add.set("OfficeClientEdition", installed["Platform"].removeprefix("x"))
            add.set("Version", installed["VersionToReport"])
            # Deploy just the add-ons so the suite retains its settings and
            # languages.
            for product in add.findall("Product"):
                add.remove(product)
            for setting in config.findall("Updates"):
                config.remove(setting)
        for sku in dict.fromkeys(addons):
            product = ET.SubElement(add, "Product", ID=sku)
            ET.SubElement(product, "Language", ID="en-us")

    channel = add.get("Channel", "Current")
    bits = add.get("OfficeClientEdition", "64")
    version = add.get("Version")
    if version == "MatchInstalled":
        version = installed.get("VersionToReport")
        if not version:
            raise ValueError("MatchInstalled requires an installed Click-to-Run build")
    if version and not re.fullmatch(r"16\.0\.\d+\.\d+", version):
        raise ValueError(f"invalid Office build: {version}")
    if channel not in CHANNELS or bits not in ("64", "32"):
        raise ValueError(f"unsupported Office channel or architecture: {channel}, {bits}-bit")

    languages = {tag.attrib["ID"].lower() for tag in add.findall("Product/Language")}
    if "matchinstalled" in languages:
        languages.remove("matchinstalled")
        if installed.get("ClientCulture"):
            languages.add(installed["ClientCulture"].lower())
    if "matchos" in languages:
        languages.remove("matchos")
        languages.add("en-us")
    if languages - LCIDS.keys():
        raise ValueError(f"unsupported Office languages: {', '.join(sorted(languages - LCIDS.keys()))}")
    products = [product.attrib["ID"] for product in add.findall("Product")]
    if not products:
        raise ValueError("no products in the Office configuration")
    return add, channel, bits, version, sorted(languages), products


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("config", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("addons", nargs="*")
    args = parser.parse_args()
    installed = dict(re.findall(r"^\s+(\w+)\s+REG_SZ\s+([^\r\n]+)", sys.stdin.read(), re.M))
    try:
        config = ET.parse(args.config)
        add, channel, bits, version, languages, products = prepare(config.getroot(), args.addons, installed)
        version = version or latest(channel)
        print(f"downloading Office ({channel}, {bits}-bit, {version})", file=sys.stderr)
        download(args.source, channel, bits, version, languages)
        add.set("SourcePath", r"C:\tuxoffice\source")
        add.set("Version", version)
        ET.indent(config)
        config.write(args.output, encoding="utf-8")
    except (OSError, ET.ParseError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        sys.exit(f"Office deployment preparation failed: {exc}")
    print("\n".join(products))


if __name__ == "__main__":
    main()
