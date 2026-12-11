"""Stage the web installer and firmware from a PiShock build."""
import json
import shutil
import struct
import sys
from pathlib import Path


def package(root, destination, revision):
    project = root / "ESP32/source/firmware"
    build = project / "build"
    partition = build / "partitions_singleapp.bin"
    config = dict(
        line.split("=", 1)
        for line in (project / "sdkconfig").read_text().splitlines()
        if line.startswith("CONFIG_") and "=" in line
    )
    entries = (
        struct.unpack("<HBBII16sI", entry)
        for entry in (partition.read_bytes()[i:i + 32]
                      for i in range(0, partition.stat().st_size, 32))
        if len(entry) == 32
    )
    factory = next((entry for entry in entries if entry[:3] == (0x50AA, 0, 0)), None)
    if factory is None:
        raise ValueError("No factory partition in the built partition table")
    application = build / "OpenSwitchPad.bin"
    if application.stat().st_size > factory[4]:
        raise ValueError("Application image exceeds the factory partition")

    images = [
        (build / "bootloader/bootloader.bin", 0x1000),
        (partition, int(config["CONFIG_PARTITION_TABLE_OFFSET"], 0)),
        (application, factory[3]),
    ]
    for (path, start), (_, end) in zip(images, images[1:]):
        if start + path.stat().st_size > end:
            raise ValueError(f"{path} overlaps the next image")
    destination.mkdir(parents=True, exist_ok=True)
    for name in ("index.html", "install.js"):
        shutil.copyfile(root / "web" / name, destination / name)
    parts = []
    for source, address in images:
        shutil.copyfile(source, destination / source.name)
        parts.append({"path": source.name, "address": address})
    (destination / "manifest.json").write_text(
        json.dumps({"version": revision[:12], "parts": parts}, indent=2) + "\n"
    )


if __name__ == "__main__":
    package(Path.cwd(), Path(sys.argv[1]), sys.argv[2])
