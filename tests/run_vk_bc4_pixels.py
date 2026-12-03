"""Compile real Vulkan BC4 copy-and-sample regression using production geometry."""
from pathlib import Path
import os
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADER = """#version 450
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=0) uniform sampler2D source;
layout(set=0,binding=1,std430) buffer Output {uint values[];} output_data;
void main(){
    ivec2 p=ivec2(gl_GlobalInvocationID.xy);
    ivec2 size=textureSize(source,0);
    if(any(greaterThanEqual(p,size)))return;
    output_data.values[p.y*size.x+p.x]=uint(round(texelFetch(source,p,0).r*255.0));
}
"""


def main():
    source = (ROOT / "nxnative/dm/android/gfx_vk_exec.c").read_text()
    start = source.index("static int bc_region(")
    region = source[start:source.index("\n}", start)+2]
    with tempfile.TemporaryDirectory(prefix="nx2a-bc4-vulkan-") as tmp:
        b = Path(tmp)
        (b / "bc_region.inc").write_text(region)
        shader = b / "bc_sample.comp"
        shader.write_text(SHADER)
        spv = shader.with_suffix(".spv")
        subprocess.run(["glslc", "--target-env=vulkan1.1", "-O", shader, "-o", spv], check=True)
        subprocess.run(["spirv-val", "--target-env", "vulkan1.1", spv], check=True)
        words = ", ".join(hex(w[0]) for w in struct.iter_unpack("<I", spv.read_bytes()))
        (b / "bc_sample.comp.h").write_text("static const uint32_t bc_sample_comp[]={"+words+"};\n")
        exe = b / "bc4-pixels"
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(b), str(ROOT / "tests/vk_bc4_pixels.c"), "-lvulkan", "-o", exe], check=True)
        result = subprocess.run([exe], capture_output=True, text=True, timeout=30)
        print(result.stdout, end="")
        print(result.stderr, end="")
        return 1 if "Validation Error" in result.stdout+result.stderr else result.returncode


if __name__ == "__main__":
    raise SystemExit(main())
