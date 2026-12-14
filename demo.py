"""Prediksi luring pada rekaman duduk dengan parameter hasil pelatihan ulang."""

from pathlib import Path
import json
import sys
import numpy as np
import pandas as pd

base = Path(__file__).resolve().parent
model = json.loads((base / "dua_model.json").read_text())
data = pd.read_csv(sys.argv[1] if len(sys.argv) > 1 else base / "kursi_semua.csv")
identitas = ["participant", "session", "scenario", "seat_label", "back_label", "repeat"]
batas = data[identitas].ne(data[identitas].shift()).any(axis=1) | data.seq.diff().ne(1)


def klasifikasi(nama, fitur):
    m = model[nama]
    x = np.array([fitur[k] for k in m["fitur"]])
    x = np.where(np.isnan(x), m["median"], x)
    z = (x - m["mean"]) / m["scale"]
    return m["kelas"][np.argmax(np.array(m["coef"]) @ z + m["intercept"])]


hasil = []
for _, g in data.groupby(batas.cumsum()):
    if g.seat_label.iloc[0] == "kosong":
        continue
    lc = model["panggul"]["fitur"]
    a = g[lc].to_numpy()
    if not np.isfinite(a).all():
        raise ValueError("Periksa kanal beban yang kosong.")
    padded = np.pad(a, ((3, 3), (0, 0)), mode="edge")
    filtered = np.median(
        np.lib.stride_tricks.sliding_window_view(padded, 7, axis=0), axis=-1
    )
    for i in range(0, len(g) - 19, 20):
        w = g.iloc[i : i + 20]
        fitur = dict(zip(lc, np.median(filtered[i : i + 20], axis=0)))
        jarak = w[["vl2_mm", "vl3_mm"]].median()
        fitur.update(jarak.to_dict())
        fitur["selisih"] = jarak.vl3_mm - jarak.vl2_mm
        fitur.update(valid2=w.vl2_mm.count() / 20, valid3=w.vl3_mm.count() / 20)
        panggul = klasifikasi("panggul", fitur)
        punggung = klasifikasi("punggung", fitur)
        hasil.append(
            [
                w.participant.iloc[0],
                w.seq.iloc[0],
                w.seq.iloc[-1],
                panggul,
                punggung,
                panggul + " - " + punggung,
                int(jarak.notna().sum()),
            ]
        )
df = pd.DataFrame(
    hasil,
    columns=[
        "participant",
        "seq",
        "seq_akhir",
        "panggul",
        "punggung",
        "prediksi_demo",
        "kanal_jarak",
    ],
)
df.to_csv(base / "demo.csv", index=False)
print(len(df), "prediksi demonstrasi. Skor uji dihitung dari prediksi.csv.")
