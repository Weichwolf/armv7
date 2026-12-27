# SPDX-License-Identifier: GPL-3.0-only
"""Optional, deterministic instruction-level comparison with Unicorn's M4 model."""

import argparse
import random
import struct
import subprocess
import tempfile
from pathlib import Path

import unicorn as uc_api
from unicorn import arm_const as arm

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("runner", type=Path)
parser.add_argument("--cases", type=int, default=256)
parser.add_argument("--seed", type=int, default=88)
options = parser.parse_args()
if options.cases <= 0:
    parser.error("positive cases required")
random.seed(options.seed)
items = []


def add(ops, args):
    items.extend(m + " " + args for m in ops.split())


add("adds subs adcs sbcs rsbs ands orrs bics orns eors", "r0,r1,r2,asr #13")
add("adds subs adcs sbcs rsbs ands orrs bics orns eors", "r0,r1,r2,rrx")
add("tst teq cmp cmn", "r1,r2,lsl #3")
add("adds subs adcs sbcs rsbs ands orrs bics orns eors", "r0,r1,#0xDE00")
add("rrxs rev rev16 revsh rbit clz", "r0,r1")
add("lsls lsrs asrs rors", "r0,r1,r2")
add("uxtab sxtab uxtah sxtah uxtab16 sxtab16", "r0,r1,r2,ror #24")
add("sxtb16 uxtb16 uxth sxth uxtb sxtb", "r0,r2,ror #8")
add("ubfx sbfx bfi", "r0,r1,#5,#19")
add("bfc", "r0,#5,#19")
add("pkhbt", "r0,r1,r2,lsl #9")
add("pkhtb", "r0,r1,r2,asr #9")
for prefix in ["s", "u", "q", "uq", "sh", "uh"]:
    add(
        " ".join(prefix + x for x in ["add8", "add16", "asx", "sax", "sub8", "sub16"]),
        "r0,r1,r2",
    )
add(
    "qadd qdadd qsub qdsub sel smulbb smulbt smultb smultt smulwb smulwt smuad smuadx smusd smusdx smmul smmulr udiv sdiv usad8",
    "r0,r1,r2",
)
add(
    "usada8 smlabb smlabt smlatb smlatt smlawb smlawt smlad smladx smlsd smlsdx smmla smmlar smmls smmlsr mla mls",
    "r0,r1,r2,r3",
)
add(
    "umull smull smlal umlal umaal smlalbb smlalbt smlaltb smlaltt smlald smlaldx smlsld smlsldx",
    "r0,r3,r1,r2",
)
add("usat ssat", "r0,#16,r1,asr #5")
add("usat ssat", "r0,#24,r1,lsl #8")
add("ssat16 usat16", "r0,#7,r1")
add(
    "vadd.f32 vsub.f32 vmul.f32 vnmul.f32 vdiv.f32 vmla.f32 vmls.f32 vnmla.f32 vnmls.f32 vfma.f32 vfms.f32 vfnma.f32 vfnms.f32",
    "s0,s1,s2",
)
add(
    "vmov.f32 vabs.f32 vneg.f32 vsqrt.f32 vcmp.f32 vcmpe.f32 vcvt.s32.f32 vcvt.u32.f32 vcvtr.s32.f32 vcvtr.u32.f32 vcvt.f32.s32 vcvt.f32.u32 vcvtb.f32.f16 vcvtt.f32.f16 vcvtb.f16.f32 vcvtt.f16.f32",
    "s0,s1",
)
add(
    "vcvt.s32.f32 vcvt.u32.f32 vcvt.f32.s32 vcvt.f32.u32 vcvt.s16.f32 vcvt.u16.f32 vcvt.f32.s16 vcvt.f32.u16",
    "s0,s0,#8",
)
text = ".syntax unified\n.thumb\n.fpu fpv4-sp-d16\n" + "".join(
    ins + "\nwfi\n.balign 8\n" for ins in items
)
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    (root / "samples.s").write_text(text)
    subprocess.run(
        [
            "llvm-mc",
            "-triple=thumbv7em-none-eabi",
            "-mcpu=cortex-m4",
            "-filetype=obj",
            "-o",
            "samples.o",
            "samples.s",
        ],
        check=True,
        cwd=root,
    )
    subprocess.run(
        [
            "llvm-objcopy",
            "--only-section=.text",
            "-O",
            "binary",
            "samples.o",
            "samples.bin",
        ],
        check=True,
        cwd=root,
    )
    code = (root / "samples.bin").read_bytes()
assert len(code) == 8 * len(items), (len(code), len(items))
# Unicorn 2.1.4 needs the explicit mask to write GE. Reads use XPSR.
regs = [
    arm.UC_ARM_REG_R0,
    arm.UC_ARM_REG_R1,
    arm.UC_ARM_REG_R2,
    arm.UC_ARM_REG_R3,
    arm.UC_ARM_REG_XPSR_NZCVQG,
    arm.UC_ARM_REG_S0,
    arm.UC_ARM_REG_S1,
    arm.UC_ARM_REG_S2,
    arm.UC_ARM_REG_FPSCR,
]
uc = uc_api.Uc(uc_api.UC_ARCH_ARM, uc_api.UC_MODE_THUMB | uc_api.UC_MODE_MCLASS)
uc.ctl_set_cpu_model(arm.UC_CPU_ARM_CORTEX_M4)
uc.mem_map(0x1000, 4096)
uc.mem_write(0x1000, code)
uc.reg_write(arm.UC_ARM_REG_C1_C0_2, 0x00F00000)
uc.reg_write(arm.UC_ARM_REG_FPEXC, 0x40000000)
# Activate the FP context before supplying the first non-default FPSCR.
# Unicorn initializes FPSCR on first use even after a CONTROL register write.
first_fp = 0x1000 + items.index("vadd.f32 s0,s1,s2") * 8
uc.emu_start(first_fp + 1, first_fp + 4, count=1)
vals = [
    0,
    1,
    255,
    0xFFFFFFFF,
    0x80000000,
    0x7FFFFFFF,
    0x7FFF8000,
    0x3F800000,
    0x7F800000,
    0x7FC00000,
    0xFF800000,
    0xFFC0ABCD,
    0x7F812345,
    0x7FFFFF,
    0x800000,
    0x7BFF,
    0x7C00,
    0x7FFF,
    0x7C01,
    0x80008000,
]


def pick():
    return random.choice(vals) if random.randrange(4) == 0 else random.getrandbits(32)


cases = []
for j, ins in enumerate(items):
    for x in range(options.cases):
        args = [pick() for _ in regs]
        args[4] = 0x1000000 | (args[4] & 0xF80F0000)
        args[8] = random.choice(
            [0, 0x7000000, 0x1000000, 0x4000000, 0, 0x400000, 0x800000, 0xC00000]
        )
        cases.append((j, *args))
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "cases.bin"
    path.write_bytes(code)
    output = subprocess.run(
        [options.runner.resolve(), path],
        input=b"".join(struct.pack("<10I", *case) for case in cases),
        check=True,
        stdout=subprocess.PIPE,
    ).stdout
if len(output) != len(cases) * 36:
    raise RuntimeError("wrong number of results")
count = 0
for idx, (j, *args) in enumerate(cases):
    uc.reg_write_batch(list(zip(regs, args)))
    uc.emu_start(0x1001 + j * 8, 0x1008 + j * 8, count=1)
    actual = struct.unpack_from("<9I", output, 36 * idx)
    expected = uc.reg_read_batch([*regs[:4], arm.UC_ARM_REG_XPSR, *regs[5:]])
    if tuple(expected) != actual:
        count += 1
        if count > 10:
            continue

        def hexs(values):
            return " ".join(f"{v:08x}" for v in values)

        print(
            items[j],
            "input",
            hexs(args),
            " ".join(
                str(i) + ":" + hexs((x, y))
                for i, (x, y) in enumerate(zip(expected, actual))
                if x != y
            ),
        )
print(f"{len(cases)} cases across {len(items)} instruction forms, {count} differences")
raise SystemExit(int(count != 0))
