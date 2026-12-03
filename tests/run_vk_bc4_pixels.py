"""Compile real Vulkan BC4 copy-and-sample regression using production geometry."""
from pathlib import Path
import os
import argparse
import shutil
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADER = """#version 450
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=0) uniform sampler2D source;
layout(set=0,binding=1,std430) buffer Output {uint values[];} output_data;
layout(push_constant) uniform Parameters {uint offset;} parameters;
void main(){
    ivec2 p=ivec2(gl_GlobalInvocationID.xy);
    ivec2 size=textureSize(source,0);
    if(any(greaterThanEqual(p,size)))return;
    vec4 sample_value=texelFetch(source,p,0);
    output_data.values[parameters.offset+p.y*size.x+p.x]=sample_value.r==0.0 && sample_value.a==1.0
        ? uint(round(sample_value.g*255.0)) : 65535u;
}
"""

SIGNED_SHADER = """#version 450
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=0) uniform sampler2D source;
layout(set=0,binding=1,std430) buffer Output {uint values[];} output_data;
layout(push_constant) uniform Parameters {uint offset;} parameters;
uint pack_sample(vec2 value){
    uvec2 quantized=uvec2(round(clamp(value,-1.0,1.0)*127.0)+127.0);
    return quantized.r | (quantized.g<<8);
}
void main(){
    ivec2 p=ivec2(gl_GlobalInvocationID.xy);
    ivec2 size=textureSize(source,0);
    if(any(greaterThanEqual(p,size)))return;
    // Midpoint across two neighboring columns; the final column clamps.
    vec2 uv=(vec2(p)+vec2(1.0,0.5))/vec2(size);
    output_data.values[parameters.offset+p.y*size.x+p.x]=pack_sample(texelFetch(source,p,0).rg)
        | (pack_sample(textureLod(source,uv,0.0).rg)<<16);
}
"""

VOLUME_SHADER = """#version 450
layout(local_size_x=8,local_size_y=8,local_size_z=1) in;
layout(set=0,binding=0) uniform SAMPLER_TYPE source;
layout(set=0,binding=1,std430) buffer Output {uint values[];} output_data;
layout(push_constant) uniform Parameters {uint offset;} parameters;
void main(){
    ivec3 p=ivec3(gl_GlobalInvocationID.xyz);
    ivec3 size=textureSize(source,0);
    if(any(greaterThanEqual(p,size)))return;
    output_data.values[parameters.offset+(p.z*size.y+p.y)*size.x+p.x]=uint(round(texelFetch(source,p,0).r*255.0));
}
"""


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--output", type=Path, help="build only, preserve executable (use Android NDK CC for device probe)")
    ap.add_argument("--glslc", default=os.environ.get("GLSLC", "glslc"))
    args = ap.parse_args()
    source = (ROOT / "nxnative/dm/android/gfx_vk_exec.c").read_text()
    start = source.index("static int bc_region(")
    region = source[start:source.index("\n}", start)+2]
    with tempfile.TemporaryDirectory(prefix="nx2a-bc4-vulkan-") as tmp:
        b = Path(tmp)
        (b / "bc_region.inc").write_text(region)
        shaders = {
            "bc_sample": SHADER,
            "bc_sample_signed": SIGNED_SHADER,
            "bc_sample_3d": VOLUME_SHADER.replace("SAMPLER_TYPE", "sampler3D"),
            "bc_sample_array": VOLUME_SHADER.replace("SAMPLER_TYPE", "sampler2DArray"),
        }
        for name, code in shaders.items():
            shader = b / (name + ".comp")
            shader.write_text(code)
            spv = shader.with_suffix(".spv")
            subprocess.run([args.glslc, "--target-env=vulkan1.1", "-O", shader, "-o", spv], check=True)
            subprocess.run(["spirv-val", "--target-env", "vulkan1.1", spv], check=True)
            words = ", ".join(hex(w[0]) for w in struct.iter_unpack("<I", spv.read_bytes()))
            (b / (name + ".comp.h")).write_text("static const uint32_t "+name+"_comp[]={"+words+"};\n")
        exe = b / "bc4-pixels"
        subprocess.run([os.environ.get("CC", "cc"), "-D_POSIX_C_SOURCE=200809L", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(b), str(ROOT / "tests/vk_bc4_pixels.c"), "-Wl,--build-id=sha1", "-ldl", "-o", exe], check=True)
        if args.output:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(exe, args.output)
            return 0
        bad = subprocess.run([exe, "--custom", "/nx2a-missing-hooks", "/nx2a-missing-driver.so", "3"],
                             capture_output=True, text=True, timeout=10)
        if bad.returncode != 2 or "could not open libadrenotools.so; no fallback" not in bad.stderr:
            raise RuntimeError("custom driver load failure was not rejected: " + bad.stderr)
        result = subprocess.run([exe, "--system"], capture_output=True, text=True, timeout=30)
        print(result.stdout, end="")
        print(result.stderr, end="")
        if result.returncode or "Validation Error" in result.stdout+result.stderr:
            return result.returncode or 1
        # Exercise the custom dispatch path with a host-only loader shim.
        # It deliberately returns the host loader, never an Android driver.
        # This proves the identity gate rejects a successful but wrong hook.
        identity = next(line for line in result.stdout.splitlines() if line.startswith("BC4 driver: ID="))
        driver_id = int(identity.split("ID=", 1)[1].split()[0])
        shim = b / "shim.c"
        shim.write_text(r'''
#include <dlfcn.h>
#include <string.h>
void *adrenotools_open_libvulkan(int mode,int flags,const char *tmp,const char *hooks,
        const char *dir,const char *name,const char *redirect,void **out) {
    if(flags!=1 || tmp || redirect || out || !hooks || !dir ||
       hooks[strlen(hooks)-1]!='/' || dir[strlen(dir)-1]!='/' ||
       strcmp(name,"probe-driver.so"))return 0;
    return dlopen("libvulkan.so.1",mode);
}
''')
        subprocess.run([os.environ.get("CC", "cc"), "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror",
                        str(shim), "-ldl", "-o", str(b / "libadrenotools.so")], check=True)
        custom = [exe, "--custom", str(b), str(b / "probe-driver.so")]
        wrong_id = 1 if driver_id != 1 else 2
        wrong = subprocess.run([*custom, str(wrong_id)], capture_output=True, text=True, timeout=10)
        if wrong.returncode != 2 or "selected driver ID mismatch; no fallback" not in wrong.stderr:
            raise RuntimeError("custom driver identity mismatch was not rejected: " + wrong.stderr)
        same = subprocess.run([*custom, str(driver_id)], capture_output=True, text=True, timeout=30)
        print(same.stdout, end="")
        print(same.stderr, end="")
        if same.returncode or "Validation Error" in same.stdout+same.stderr:
            return same.returncode or 1
        print("BC4 custom loader dispatch and fail-closed identity checks PASS")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
