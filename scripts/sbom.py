# SPDX-License-Identifier: Apache-2.0
"""CycloneDX inventory of the native code bundled with MCP for Cubase."""
import hashlib
import json
from pathlib import Path
import re
import subprocess

header = Path("third_party/nlohmann/json.hpp").read_bytes()
version = ".".join(re.findall(r"^#define NLOHMANN_JSON_VERSION_\w+ (\d+)", header.decode(), re.M))
sdk = subprocess.check_output(["git", "rev-parse", "HEAD:third_party/vst3sdk"], text=True).strip()
notice = Path("packaging/licenses/COMPONENTS.txt").read_text(encoding="utf-8")
if not version or f"JSON for Modern C++ {version} " not in notice or sdk not in notice:
    raise SystemExit("Update the third-party notices for the bundled versions")


def component(name, revision, kind="library", license_id="MIT"):
    return {"type": kind, "name": name, "version": revision, "bom-ref": name,
            "licenses": [{"license": {"id": license_id}}]}


root = component("CubaseMCP", re.search(r"^project\(CubaseMCP VERSION ([\d.]+)",
                 Path("CMakeLists.txt").read_text(encoding="utf-8"), re.M)[1], "application", "Apache-2.0")
cpp = component("nlohmann-json", version)
cpp["hashes"] = [{"alg": "SHA-256", "content": hashlib.sha256(header).hexdigest()}]
vst = component("vst3sdk", sdk)
vst["externalReferences"] = [{"type": "vcs", "url": "https://github.com/steinbergmedia/vst3sdk/tree/" + sdk}]
print(json.dumps({"bomFormat": "CycloneDX", "specVersion": "1.5", "version": 1,
                  "metadata": {"component": root}, "components": [cpp, vst],
                  "dependencies": [{"ref": root["bom-ref"], "dependsOn": ["nlohmann-json", "vst3sdk"]},
                                   {"ref": "nlohmann-json", "dependsOn": []},
                                   {"ref": "vst3sdk", "dependsOn": []}]}, indent=2))
