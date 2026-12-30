"""Windows MSVC + Pillow. Decode JPEGs at reduced resolution and score with firmware C."""
from collections import Counter
import csv
import ctypes as ct
import os
from pathlib import Path
import subprocess
from PIL import Image

root = Path(__file__).resolve().parents[2]
out = root / "build" / "dial_replay"
out.mkdir(parents=True, exist_ok=True)
vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
vs = subprocess.check_output([str(vswhere), "-latest", "-products", "*", "-requires",
                              "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                              "-property", "installationPath"], text=True).strip()
batch = out / "compile.cmd"
batch.write_text(f'@call "{vs}\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul || exit /b 1\n'
                 '@cl /nologo /utf-8 /std:c11 /O2 /LD /DDIAL_REPLAY ../../tests/modem_host/test_dial.c /Fe:dial.dll\n')
subprocess.run(["cmd.exe", "/d", "/c", "compile.cmd"], cwd=out, check=True)
evaluate = ct.CDLL(str(out/"dial.dll")).evaluate
evaluate.argtypes = [ct.c_char_p, ct.c_int, ct.c_int, ct.POINTER(ct.c_float)]
counts = Counter()
with (out/"scores.csv").open("w", newline="", encoding="utf-8-sig") as stream:
    writer = csv.writer(stream)
    writer.writerow(["file", "median", "dark_pct", "glare_pct", "inner_glare_pct",
                     "edge_pct", "color_pct", "score", "if_first_frame"])
    for file in sorted((root/"tests/audio_camera_photo").rglob("*.jpg")):
        if file.parent.name == "results":
            continue
        with Image.open(file) as im:
            im.draft("RGB", (im.width//8, im.height//8))
            values = (ct.c_float*7)()
            result = evaluate(im.convert("RGB").tobytes(), im.width, im.height, values)
        action = {0:"stop", -3:"lower_ae", 10:"fill_10", 25:"fill_25"}[result]
        counts[action] += 1
        writer.writerow([file.relative_to(root), *(round(v, 2) for v in values), action])
print(sum(counts.values()), counts)
