#!/usr/bin/env python3
import os
import sys
import re
import argparse
from pathlib import Path
from dataclasses import dataclass

def escape_filename(name):
    return re.sub(r'[^a-zA-Z0-9_]', '_', name)

@dataclass
class InputFile:
    path: Path
    original_name: str
    escaped_name: str
    data: bytes | None

def read_file(shader_path):
    with open(shader_path, 'rb') as f:
        return f.read()
def generate_files(input_files, output_dir, base_name="resources"):
    output_dir = Path(output_dir)
    output_dir.mkdir(exist_ok=True, parents=True)

    valid_files = [f for f in input_files if f.data is not None]

    if not valid_files:
        print("Warning: No valid input files to process.")
        return

    hpp_content = f"""#pragma once

#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

namespace {base_name} {{

struct DataView {{
  const uint8_t* data;
  size_t size;
}};

"""

    for file in valid_files:
        hpp_content += f"const extern std::array<uint8_t, {len(file.data)}> {file.escaped_name}_data;\n"

    hpp_content += f"""
extern const std::array<std::pair<std::string_view, DataView>, {len(valid_files)}> file_map;
}} // namespace {base_name}
"""

    cpp_content = f"""#include \"{base_name}.hpp\"

namespace {base_name} {{
"""

    for file in valid_files:
        cpp_content += f"const std::array<uint8_t, {len(file.data)}> {file.escaped_name}_data = {{\n        "
        cpp_content += ', '.join(f'0x{b:02x}' for b in file.data)
        cpp_content += "\n};\n\n"

    cpp_content += f"const std::array<std::pair<std::string_view, DataView>, {len(valid_files)}> file_map = {{\n"
    entries = [
        f"    std::pair<std::string_view, DataView>(\"{file.original_name}\", DataView{{{file.escaped_name}_data.data(), {file.escaped_name}_data.size()}})"
        for file in valid_files
    ]
    cpp_content += ',\n'.join(entries)
    cpp_content += f"\n}};\n}} // namespace {base_name}\n"

    with open(output_dir / f"{base_name}.hpp", 'w') as f:
        f.write(hpp_content)

    with open(output_dir / f"{base_name}.cpp", 'w') as f:
        f.write(cpp_content)

    print(f"Generated:\n  Header: {output_dir / (base_name + '.hpp')}\n  Source: {output_dir / (base_name + '.cpp')}")

def collect_file_data(file_paths):
    """file_paths: (path, resource name) pairs."""
    input_files = []
    for file_path, name in file_paths:
        file_path = Path(file_path)
        if file_path.name == ".DS_Store":
            continue
        if not file_path.exists():
            input_files.append(InputFile(file_path, name, escape_filename(name), None))
            print(f"Warning: File not found: {file_path}")
            continue
        data = read_file(file_path)
        escaped = escape_filename(name)
        input_files.append(InputFile(file_path, name, escaped, data))
        print(f"Processed: {file_path} -> {escaped}_data")
    return input_files

def main():
    parser = argparse.ArgumentParser(description="Bundle binary resources into C++ source/header files.")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--dir', nargs='+', type=Path,
                       help="Input directory(ies) to bundle all valid files, named by their path in the directory "
                            "(prebuilt/vulkan/image.frag.rgsh is vulkan/image.frag.rgsh)")
    group.add_argument('--files', nargs='+', type=Path, help="Specific files to bundle")
    parser.add_argument('--out', type=Path, required=True, help="Output directory for generated .cpp/.hpp")
    parser.add_argument('--name', type=str, default="resources", help="Base name for generated files")
    parser.add_argument('--backends', type=str,
                        help="With --dir, only these subdirectories (comma-separated, e.g. vulkan,metal) and the "
                             "files at the top of the directory")

    if len(sys.argv) == 1:
        parser.print_help()
        sys.exit(0)

    args = parser.parse_args()

    backends = set(args.backends.split(',')) if args.backends else None
    if args.dir:
        input_files = []
        for directory in args.dir:
            if not directory.exists():
                print(f"Error: Directory '{directory}' does not exist")
                sys.exit(1)
            for f in sorted(directory.rglob("*")):
                if not f.is_file() or f.name == ".DS_Store":
                    continue
                rel = f.relative_to(directory)
                if backends is not None and len(rel.parts) > 1 and rel.parts[0] not in backends:
                    continue
                input_files.append((f, rel.as_posix()))
    else:
        input_files = [(f, Path(f).name) for f in args.files]

    file_data = collect_file_data(input_files)
    generate_files(file_data, args.out, base_name=args.name)

if __name__ == "__main__":
    main()
