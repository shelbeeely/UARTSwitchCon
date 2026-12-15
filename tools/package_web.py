"""Stage the web installer and firmware from a PiShock build."""
import json
import shutil
import struct
import sys
from pathlib import Path


def package(root, destination, revision):
    project = root / "ESP32/source/firmware"
    build = project / "build"
    config = dict(
        line.split("=", 1)
        for line in (project / "sdkconfig").read_text().splitlines()
        if line.startswith("CONFIG_") and "=" in line
    )
    partition_name = config["CONFIG_PARTITION_TABLE_FILENAME"].strip('"')
    partition = build / Path(partition_name).with_suffix(".bin")
    if not partition.is_file():
        partition = build / "partition_table/partition-table.bin"
    table = partition.read_bytes()
    entries = {
        (kind, subtype): (offset, size)
        for magic, kind, subtype, offset, size, _, _ in struct.iter_unpack("<HBBII16sI", table)
        if magic == 0x50AA
    }
    slot, slot_size = entries[0, 0x10]
    backup, backup_size = entries[0, 0x11]
    otadata, otadata_size = entries[1, 0]
    application = build / "OpenSwitchPad.bin"
    with application.open("rb") as image:
        image.seek(48)  # App descriptor version field.
        version = image.read(32).partition(bytes(1))[0]
    if version != ("pishock-ota-" + revision[:12]).encode():
        raise ValueError("Firmware version does not match the installer manifest")
    if application.stat().st_size > min(slot_size, backup_size):
        raise ValueError("Application image exceeds an OTA slot")
    blank_otadata = build / "ota_data_initial.bin"
    if blank_otadata.read_bytes() != b"\xff" * otadata_size:
        raise ValueError("Initial OTA metadata must be blank")
    if slot + slot_size > backup or backup + backup_size > 0x400000:
        raise ValueError("OTA slots overlap or exceed the PiShock flash")

    images = [
        (build / "bootloader/bootloader.bin", 0x1000),
        (partition, int(config["CONFIG_PARTITION_TABLE_OFFSET"], 0)),
        (blank_otadata, otadata),
        (application, slot),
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
    # The manifest retains the legacy path for devices already in service.
    shutil.copyfile(application, destination / "PadPatch.bin")
    (destination / "manifest.json").write_text(
        json.dumps({"version": revision[:12], "ota": "pishock-ota-v1", "parts": parts}, indent=2) + "\n"
    )


if __name__ == "__main__":
    package(Path.cwd(), Path(sys.argv[1]), sys.argv[2])
