import argparse
import json
import re
import sys
import zipfile
from pathlib import Path

VALUE_PATTERN = re.compile(r'^\s*inline\s+constexpr\s+std::string_view\s+(Name|Author|Description|Version)\s*=\s*"((?:\\.|[^"\\])*)";\s*$')
REQUIRED_VALUES = ("Name", "Author", "Description", "Version")


def parse_version(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        match = VALUE_PATTERN.match(line)
        if match:
            values[match.group(1)] = bytes(match.group(2), "utf-8").decode("unicode_escape")
    missing = [name for name in REQUIRED_VALUES if not values.get(name)]
    if missing:
        raise ValueError("Missing version metadata: " + ", ".join(missing))
    return values


def build_manifest(
    values: dict[str, str],
    *,
    entry: str = "libBedrockToolsPlus.so",
    include_font: bool = True,
) -> dict[str, object]:
    overwrite_files = ["icon.png"]
    if include_font:
        overwrite_files.append("resources/minecraft.ttf")
    return {
        "type": "preload-native",
        "name": values["Name"],
        "author": values["Author"],
        "description": values["Description"],
        "version": values["Version"],
        "entry": entry,
        "icon": "icon.png",
        "overwrite_files": overwrite_files,
        "overwrite_folders": [],
    }


def write_package(
    library: Path,
    icon: Path,
    font: Path | None,
    version_header: Path,
    output: Path,
    *,
    name: str | None = None,
    description: str | None = None,
    version: str | None = None,
    entry: str = "libBedrockToolsPlus.so",
) -> None:
    if not library.is_file():
        raise FileNotFoundError(f"Library not found: {library}")
    if not icon.is_file():
        raise FileNotFoundError(f"Icon not found: {icon}")
    if font is not None and not font.is_file():
        raise FileNotFoundError(f"Font not found: {font}")
    if not version_header.is_file():
        raise FileNotFoundError(f"Version header not found: {version_header}")
    if not entry or "/" in entry or "\\" in entry:
        raise ValueError(f"Invalid library entry name: {entry!r}")

    values = parse_version(version_header)
    if name is not None:
        values["Name"] = name
    if description is not None:
        values["Description"] = description
    if version is not None:
        if not version.strip():
            raise ValueError("Version override must not be empty")
        values["Version"] = version.strip()

    manifest = build_manifest(values, entry=entry, include_font=font is not None)
    output.parent.mkdir(parents=True, exist_ok=True)
    if output.exists():
        output.unlink()

    manifest_bytes = (json.dumps(manifest, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
    with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        archive.writestr("manifest.json", manifest_bytes)
        archive.write(library, entry)
        archive.write(icon, "icon.png")
        if font is not None:
            archive.write(font, "resources/minecraft.ttf")

    with zipfile.ZipFile(output, "r") as archive:
        names = set(archive.namelist())
        expected = {"manifest.json", entry, "icon.png"}
        if font is not None:
            expected.add("resources/minecraft.ttf")
        if names != expected:
            raise RuntimeError(f"Unexpected package entries: {sorted(names)}")
        parsed = json.loads(archive.read("manifest.json"))
        if parsed != manifest:
            raise RuntimeError("Manifest verification failed")
        if archive.getinfo(entry).file_size != library.stat().st_size:
            raise RuntimeError("Library verification failed")
        if archive.getinfo("icon.png").file_size != icon.stat().st_size:
            raise RuntimeError("Icon verification failed")
        if font is not None and archive.getinfo("resources/minecraft.ttf").file_size != font.stat().st_size:
            raise RuntimeError("Font verification failed")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--library", required=True, type=Path)
    parser.add_argument("--icon", required=True, type=Path)
    parser.add_argument("--font", required=False, default=None, type=Path)
    parser.add_argument("--version-header", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--name", required=False, default=None, type=str)
    parser.add_argument("--description", required=False, default=None, type=str)
    parser.add_argument("--version", required=False, default=None, type=str)
    parser.add_argument("--entry", required=False, default="libBedrockToolsPlus.so", type=str)
    args = parser.parse_args()
    try:
        write_package(
            args.library.resolve(),
            args.icon.resolve(),
            args.font.resolve() if args.font is not None else None,
            args.version_header.resolve(),
            args.output.resolve(),
            name=args.name,
            description=args.description,
            version=args.version,
            entry=args.entry,
        )
    except Exception as error:
        print(error, file=sys.stderr)
        return 1
    print(args.output.resolve())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
