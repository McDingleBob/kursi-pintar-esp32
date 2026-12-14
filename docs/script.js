"use strict";
const $ = (id) => document.getElementById(id),
  put = (id, v) => ($(id).textContent = v),
  local = location.host === "127.0.0.1:8791";
const head =
  "participant,session,scenario,seat_label,back_label,repeat,activity,seq,esp_ms,lc1_raw,lc2_raw,lc3_raw,lc4_raw,lc1_kg,lc2_kg,lc3_kg,lc4_kg,total_kg,x_pct,y_pct,vl1_mm,vl2_mm,vl3_mm".split(
    ",",
  );
const labels = [
  "kosong,tidak_dicatat",
  "tengah,tegak",
  "tengah,bungkuk",
  "tengah,bersandar",
  "depan,tegak",
  "depan,bungkuk",
  "belakang,tegak",
  "belakang,bersandar",
  "kanan,tegak",
  "kiri,tegak",
  "kanan,bungkuk",
  "kiri,bungkuk",
  "belakang,bungkuk",
  "kosong,tidak_dicatat",
];
const ml = window.KursiML?.buat(),
  now = () => Date.now(),
  fmt = (n) => (n == null ? "—" : n.toFixed(2));
let stableCount = [0, 0, 0, 0],
  faultLatch = "",
  faultTime = 0;
let source = "",
  epoch = 0,
  last = 0,
  boot = 0,
  run = null,
  online = false,
  blocked = true,
  legacy = true,
  step = 0,
  start = now(),
  lastAt = 0,
  previous = null,
  pred = null,
  seq = 0,
  demoName = "ideal",
  auth = null,
  cloudRecords = [],
  localRecords = [],
  demoRecords = [],
  lastPub = 0,
  publishing = false,
  loading = false;
function toast(t) {
  put("toast", t);
  $("toast").classList.add("show");
  clearTimeout(toast.tm);
  toast.tm = setTimeout(() => $("toast").classList.remove("show"), 4000);
}
function status(t) {
  put("connectionLabel", t);
  document.querySelector(".connection-card strong").textContent = t;
  document.querySelector(".connection-card small").textContent =
    source === "esp"
      ? "ESP32 lokal"
      : source === "view"
        ? "Firebase"
        : source === "sim"
          ? "Data sintetis"
          : "Pilih sumber";
}
function lock() {
  $("recordBtn").disabled =
    !!run || blocked || !online || !["esp", "sim"].includes(source);
  $("stop").disabled = !run;
  document
    .querySelectorAll(
      "#recordForm input,#recordForm select,#occupied,.posture-btn",
    )
    .forEach((e) => (e.disabled = !!run));
  document
    .querySelectorAll("#calibration button:not(.posture-btn)")
    .forEach(
      (e) =>
        (e.disabled =
          source !== "esp" ||
          !online ||
          !!run ||
          (!legacy &&
            e.dataset.calibrate &&
            Number(e.dataset.calibrate.slice(-1)) !== step)),
    );
  $("cancelCal").hidden = legacy || !step;
  $("retare").hidden = legacy;
  $("sync").disabled = !auth || loading || source === "sim";
  $("logout").disabled = !auth;
  $("login").hidden = !!auth;
  $("deleteBtn").disabled = !!run || source === "view";
}
function reset() {
  ml?.reset();
  pred = null;
  previous = null;
  stableCount.fill(0);
}
$("occupied").onchange = reset;
$("scenario").replaceChildren(
  ...labels.map(
    (s, i) =>
      new Option(
        i +
          1 +
          " · " +
          s.replace(",", " / ").replace("tidak_dicatat", i ? "akhir" : "awal"),
        i + 1,
      ),
  ),
);
$("scenario").onchange = () => {
  const [p, b] = labels[$("scenario").value - 1].split(",");
  $("position").value = p;
  $("backCondition").value = b;
  $("recordDuration").value = p === "kosong" ? 15 : 20;
};
$("scenario").value = 2;
$("scenario").onchange();
const db = new Promise((resolve) => {
  const r = indexedDB.open("ergosense-v2", 1);
  r.onupgradeneeded = () =>
    r.result.createObjectStore("takes", { keyPath: "id" });
  r.onsuccess = () => resolve(r.result);
  r.onerror = () => resolve(null);
});
async function disk(action, value) {
  const conn = await db;
  if (!conn) throw Error("Arsip lokal tidak tersedia. Unduh sebelum menutup.");
  return new Promise((ok, no) => {
    const tx = conn.transaction("takes", "readwrite"),
      s = tx.objectStore("takes"),
      r = action === "getAll" ? s.getAll() : s[action](value);
    tx.oncomplete = () => ok(r.result);
    tx.onabort = () => no(Error("Penyimpanan gagal. Unduh segera."));
  });
}
disk("getAll")
  .then((a) => {
    localRecords = a;
    summary();
  })
  .catch((e) => toast(e.message));
function records() {
  const all =
    source === "sim"
      ? demoRecords
      : source === "view"
        ? cloudRecords
        : [...localRecords, ...cloudRecords];
  return [...new Map(all.map((r) => [r.id, r])).values()].sort(
    (a, b) => a.time - b.time,
  );
}
function summary() {
  const a = records();
  put("savedRecords", a.length);
  put(
    "savedSamples",
    a.reduce((n, r) => n + r.rows.length, 0).toLocaleString("id-ID"),
  );
  const box = $("recentRecords");
  box.replaceChildren();
  if (!a.length) box.textContent = "Belum ada rekaman.";
  for (const r of a.slice(-4).reverse()) {
    const item = document.createElement("p");
    item.className = "record-row";
    const m = r.rows[0];
    item.textContent = [
      m[0],
      m[3],
      m[4],
      r.rows.length + " sampel",
      r.reason,
      r.source === "sim"
        ? "Simulasi"
        : cloudRecords.some((q) => q.id === r.id)
          ? "Firebase"
          : "Lokal",
    ].join(" · ");
    box.append(item);
  }
}
async function finish(reason) {
  if (!run) return;
  const r = run;
  run = null;
  lock();
  r.reason = reason;
  put("recordStatus", reason);
  put("sampleCount", r.rows.length + " sampel");
  if (reason === "Selesai") {
    put("recordPercent", "100%");
    $("recordProgress").style.width = "100%";
  }
  if (!r.rows.length) return;
  if (r.source === "sim") demoRecords.push(r);
  else {
    localRecords.push(r);
    try {
      await disk("put", r);
    } catch (e) {
      toast(e.message);
    }
    if (auth) sync();
  }
  summary();
}
$("recordForm").onsubmit = (e) => {
  e.preventDefault();
  if ($("recordBtn").disabled) return;
  let meta = [
    "participant",
    "session",
    "scenario",
    "position",
    "backCondition",
    "repetitions",
    "activity",
  ].map((k) => $(k).value.trim());
  if (!meta.slice(0, 2).every((x) => /^[a-z0-9_-]{1,32}$/i.test(x)))
    return toast("Gunakan kode peserta dan sesi tanpa spasi.");
  meta[2] = +meta[2];
  meta[5] = +meta[5];
  if (source === "sim") {
    meta[0] = "SIM_" + meta[0];
    meta[6] = "SIMULASI";
  }
  run = {
    id: crypto.randomUUID(),
    source,
    time: now(),
    meta,
    rows: [],
    duration: +$("recordDuration").value * 1000,
  };
  $("recordProgressWrap").classList.remove("hidden");
  put("recordStatus", "Persiapan 3 detik");
  put("recordPercent", "0%");
  put("sampleCount", "0 sampel");
  $("recordProgress").style.width = "0%";
  lock();
};
$("stop").onclick = () => finish("Dihentikan");
window.addEventListener("beforeunload", (e) => {
  if (run) {
    e.preventDefault();
    e.returnValue = "";
  }
});
$("deleteBtn").onclick = async () => {
  const list = source === "sim" ? demoRecords : localRecords;
  const r = list.sort((a, b) => a.time - b.time).at(-1);
  if (!r) return toast("Tidak ada rekaman lokal.");
  if (
    !confirm("Hapus rekaman terakhir di browser? Salinan Firebase tetap ada.")
  )
    return;
  if (source !== "sim") await disk("delete", r.id);
  list.pop();
  summary();
};
function save(blob, name) {
  const a = document.createElement("a");
  a.href = URL.createObjectURL(blob);
  a.download = (source === "sim" ? "simulasi_" : "kursi_") + name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 15000);
}
function rows() {
  return records().flatMap((r) =>
    r.rows.map((row) => head.map((_, i) => row[i] ?? null)),
  );
}
$("downloadBtn").onclick = () => {
  const a = rows();
  if (!a.length) return toast("Belum ada data.");
  const csv = (v) =>
    typeof v === "string"
      ? '"' + v.replace(/^[\s]*[=+@-]/, "'$&").replaceAll('"', '""') + '"'
      : (v ?? "");
  save(
    new Blob(
      [
        "\uFEFF" +
          [head, ...a].map((row) => row.map(csv).join(",")).join("\r\n"),
      ],
      { type: "text/csv" },
    ),
    "semua.csv",
  );
};
$("excel").onclick = async () => {
  const a = rows();
  if (!a.length) return toast("Belum ada data.");
  $("excel").disabled = true;
  try {
    const w = new ExcelJS.Workbook(),
      s = w.addWorksheet("Sensor", {
        views: [{ state: "frozen", ySplit: 1, xSplit: 2 }],
      });
    s.columns = head.map((h) => ({
      header: h,
      width: h === "activity" ? 26 : 17,
    }));
    s.addRows(a);
    s.autoFilter = "A1:W1";
    s.getRow(1).eachCell((c) => {
      c.font = { bold: true, color: { argb: "FFFFFFFF" } };
      c.fill = {
        type: "pattern",
        pattern: "solid",
        fgColor: { argb: "FF245B4B" },
      };
    });
    const t = w.addWorksheet("Rekaman");
    t.addRow([
      "Mulai UTC",
      "Peserta",
      "Sesi",
      "Skenario",
      "Sampel",
      "Status",
      "Sumber",
    ]);
    for (const r of records())
      t.addRow([
        new Date(r.time).toISOString(),
        ...r.rows[0].slice(0, 3),
        r.rows.length,
        r.reason,
        r.source,
      ]);
    t.columns.forEach((c) => (c.width = 27));
    t.getRow(1).font = { bold: true };
    save(
      new Blob([await w.xlsx.writeBuffer()], {
        type: "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet",
      }),
      "semua.xlsx",
    );
  } catch {
    toast("Ekspor Excel gagal. Gunakan CSV.");
  } finally {
    $("excel").disabled = false;
  }
};
function show(v, p) {
  const raw = v.slice(2, 6),
    kg = v.slice(6, 10),
    dist = v.slice(13, 16),
    good = dist.filter(Number.isFinite);
  put("totalWeight", fmt(v[10]));
  put(
    "backSupport",
    good.length ? Math.round(good.reduce((a, b) => a + b) / good.length) : "—",
  );
  const left =
    kg.every(Number.isFinite) && v[10] > 0
      ? Math.round((100 * (kg[0] + kg[2])) / v[10])
      : null;
  put("balanceText", left == null ? "—" : left + "% / " + (100 - left) + "%");
  $("balanceFill").style.width =
    (left == null ? 0 : Math.max(0, Math.min(100, left))) + "%";
  raw.forEach((x, i) => {
    let k = i + 1;
    put("rawLC" + k, x ?? "—");
    put("kgLC" + k, fmt(kg[i]));
    put("chairLC" + k, kg[i] == null ? (x ?? "—") : fmt(kg[i]) + " kg");
    $("barLC" + k).style.width =
      Math.max(0, Math.min(100, (kg[i] || 0) * 5)) + "%";
    $("rawLC" + k)
      .closest(".load-cell")
      .classList.toggle("bad", x == null || Math.abs(x) >= 8388607);
  });
  dist.forEach((x, i) => {
    let k = 3 - i;
    put("vl" + (i + 1), x == null ? "—" : x + " mm");
    put("chairB" + k, x == null ? "—" : x + " mm");
    put("b" + k + "Value", x ?? "—");
    $("b" + k + "Bar").style.width =
      Math.min(100, Math.max(0, (x || 0) / 9)) + "%";
  });
  put("postureValue", p?.title || "Menunggu");
  put("postureNote", p?.note || "");
  put("lastUpdate", new Date(lastAt).toLocaleTimeString("id-ID"));
}
function ingest(v, fault = "", occupied = false) {
  if (v.length !== 16 || !Number.isInteger(v[0]) || !Number.isFinite(v[1]))
    throw Error("Format sampel tidak cocok");
  if (v[0] <= last) return;
  if (last && v[0] !== last + 1) {
    finish("Jeda sampel");
    reset();
  }
  last = v[0];
  lastAt = now();
  let errors = [];
  v.slice(2, 6).forEach((x, i) => {
    const name = "LC" + (i + 1);
    if (!Number.isFinite(x) || Math.abs(x) >= 8388607)
      errors.push(name + " tidak valid");
    if (v[i + 6] >= 16 || v[i + 6] < -0.5) errors.push(name + " di luar batas");
    if (
      previous &&
      Number.isFinite(x) &&
      Math.abs(x - previous[i + 2]) >= 180000 &&
      Math.abs(x - previous[i + 2]) >
        3 *
          Math.max(
            ...v
              .slice(2, 6)
              .map((y, j) => (i === j ? 0 : Math.abs(y - previous[2 + j]))),
          )
    )
      errors.push(name + " melonjak");
  });
  if (fault) errors.push(fault);
  if (previous && source === "esp") {
    v.slice(2, 6).forEach((x, i) => {
      stableCount[i] = x === previous[2 + i] ? stableCount[i] + 1 : 0;
      if (stableCount[i] >= 30)
        errors.push("LC" + (i + 1) + " tidak berubah selama 30 sampel");
    });
  }
  if (errors.length) {
    faultLatch = errors.join(", ");
    faultTime = now();
  } else if (now() - faultTime < 3000) errors.push(faultLatch);

  blocked = !!errors.length;
  const missing = v
    .slice(13)
    .flatMap((x, i) => (x == null ? ["VL" + (i + 1)] : []));
  if (blocked) {
    finish(errors.join(", "));
    reset();
  }
  const sitting = v[10] == null ? $("occupied").checked : occupied || v[10] > 2;
  let result = null;
  if (source === "sim")
    pred = {
      title:
        demoName === "empty"
          ? "Kosong"
          : demoName === "ideal"
            ? "Tengah · Tegak"
            : demoName === "slouch"
              ? "Tengah · Bungkuk"
              : demoName === "left"
                ? "Kiri · Tegak"
                : "Kanan · Tegak",
      note: "Simulasi · data sintetis",
    };
  else if (blocked) pred = { title: "Cek sensor", note: errors.join(", ") };
  else if (!sitting) {
    ml?.reset();
    pred = {
      title: v[10] == null ? "Mode mentah" : "Kosong",
      note: "Aktifkan status diduduki saat ada peserta.",
    };
  } else if (!ml)
    pred = { title: "ML tidak tersedia", note: "Muat KursiML.js di laptop." };
  else {
    if (!previous || pred?.title === "Cek sensor") pred = null;
    result = ml.tambah(
      Object.fromEntries(head.slice(7).map((k, i) => [k, v[i]])),
      true,
    );
    if (result)
      pred = {
        title: result.panggul + " · " + (result.punggung || "—"),
        note: result.pengingat
          ? "Pengingat · ubah posisi punggung"
          : !result.kanal
            ? "Jarak tidak tersedia"
            : result.kanal === 1
              ? "Prediksi dari satu kanal jarak"
              : "Prediksi ML · 20 sampel",
      };
  }
  previous = v;
  if (run) {
    run.begin ??= v[1] + 3000;
    let elapsed = v[1] - run.begin;
    if (elapsed < 0)
      put("recordStatus", "Persiapan " + Math.ceil(-elapsed / 1000) + " detik");
    else if (elapsed >= run.duration) finish("Selesai");
    else {
      run.rows.push([...run.meta, ...v]);
      const pc = Math.floor((100 * elapsed) / run.duration) + "%";
      put("recordPercent", pc);
      $("recordProgress").style.width = pc;
      put("recordStatus", "Merekam");
      put("sampleCount", run.rows.length + " sampel");
    }
  }
  const alert = [
    ...errors,
    ...(missing.length ? [missing.join(", ") + " tidak terbaca"] : []),
  ].join(" · ");
  put("alarm", alert);
  show(v, pred);
  if (source === "esp" && auth && now() - lastPub > 950 && !publishing)
    publish({
      v: JSON.stringify(v),
      pred: pred || null,
      alert,
      time: { ".sv": "timestamp" },
    });
}
function parse(text) {
  if (text.trim().startsWith("{")) {
    const j = JSON.parse(text);
    legacy = false;
    step = j.step;
    return {
      id: j.boot,
      frames: j.frames.map((f) => {
        const m = f[2],
          flags = f[4],
          alarm = j.alarm || f[33];
        const problem = alarm
          ? [0, 1, 2, 3]
              .filter((i) => (alarm >> (4 * i)) & 15)
              .map((i) => "Alarm LC" + (i + 1))
              .join(", ")
          : j.step || j.test
            ? "Kalibrasi atau uji aktif"
            : flags & 68
              ? "Peringatan beban atau motor"
              : "";
        return [
          [
            f[0],
            f[1],
            ...[0, 1, 2, 3].map((i) => (m & (1 << i) ? f[5 + i] : null)),
            ...[0, 1, 2, 3].map((i) => (j.cal ? f[13 + i] : null)),
            flags & 1 ? f[17] : null,
            flags & 2 ? f[18] : null,
            flags & 2 ? f[19] : null,
            ...[0, 1, 2].map((i) =>
              m & (16 << i) ? f[21 + 2 * i] + (j.ref[8 + i] || 0) : null,
            ),
          ],
          problem,
          !!(flags & 8),
        ];
      }),
    };
  }
  legacy = true;
  step = 0;
  const lines = text.trim().split(/\r?\n/);
  const [id] = lines.shift().split(",");
  if (!/^\d+$/.test(id)) throw Error("Firmware tidak sesuai");
  return {
    id,
    frames: lines
      .filter(Boolean)
      .map((line) => [
        line
          .split(",")
          .map((x) => (x.trim() !== "" && Number.isFinite(+x) ? +x : null)),
      ]),
  };
}
async function poll(n) {
  if (epoch !== n) return;
  try {
    if (source === "esp") {
      const r = await fetch("/data?after=" + last + "&boot=" + boot, {
        headers: { "X-Kursi": "1" },
        cache: "no-store",
        signal: AbortSignal.timeout(3000),
      });
      if (!r.ok)
        throw Error(
          r.status === 401 ? "Sandi ESP32 ditolak" : "Terputus · mencoba lagi",
        );
      const { id, frames } = parse(await r.text());
      if (epoch !== n) return;
      if (boot && boot != id) {
        finish("ESP32 dimulai ulang");
        last = 0;
        reset();
      }
      boot = id;
      for (const frame of frames) ingest(...frame);
      if (!lastAt || now() - lastAt > 3000)
        throw Error("Tidak ada sampel baru");
      status("ESP32 · #" + last);
    } else {
      const packet = await firebase("live");
      if (epoch !== n) return;
      if (!packet || Math.abs(now() + clockOffset - packet.time) > 8000)
        throw Error("Menunggu laptop pengirim");
      lastAt = packet.time - clockOffset;
      show(JSON.parse(packet.v), packet.pred);
      put("alarm", packet.alert || "");
      status("Firebase · langsung");
      put(
        "hint",
        "Pantauan Firebase · data langsung dari laptop. Tekan Sinkronkan arsip untuk memuat rekaman baru.",
      );
    }
    online = true;
    lock();
  } catch (e) {
    if (epoch !== n) return;
    online = false;
    reset();
    finish("Koneksi terputus");
    status(e.message);
    put("alarm", "Tampilan terakhir dibekukan. Meminta data kembali.");
    lock();
  }
  setTimeout(() => poll(n), source === "esp" ? 300 : 1600);
}
function choose(mode) {
  if (mode === "view" && !auth) {
    $("account").open = true;
    return toast("Masuk ke Firebase terlebih dahulu.");
  }
  if (mode === "esp" && !local) {
    put("hint", "Buka penghubung di laptop yang terhubung ke Wi-Fi kursi.");
    window.open("http://127.0.0.1:8791/", "_blank", "noopener");
    return;
  }
  finish("Sumber berganti");
  source = mode;
  faultTime = 0;
  put("durationValue", "00:00:00");
  epoch++;
  last = boot = lastAt = 0;
  start = now();
  online = false;
  blocked = true;
  reset();
  show(Array(16).fill(null), null);
  put("lastUpdate", "—");
  put("alarm", "");
  status("Menunggu data");
  $("occupied").parentElement.hidden = mode !== "esp";
  document.querySelector(".simulator-box").hidden = mode !== "sim";
  put(
    "hint",
    mode === "esp"
      ? "ESP32 lokal · Centang saat kursi diduduki bila nilai kg kosong. Masuk ke Firebase untuk berbagi."
      : mode === "view"
        ? "Pantauan privat dari laptop pengirim. Perekaman dilakukan di laptop."
        : mode === "sim"
          ? "Data contoh. Rekaman simulasi hanya tersimpan di tab ini."
          : "Pilih sumber. Gunakan simulasi untuk uji tampilan atau masuk untuk memantau Firebase.",
  );
  lock();
  summary();
  if (mode === "view") $("account").open = false;
  if (mode === "esp" || mode === "view") poll(epoch);
  if (mode === "sim") {
    $("participant").value = $("participant").value || "P001";
    status("Simulasi");
    online = true;
    seq = 0;
    simulate();
  }
  if (!mode) status("Tidak terhubung");
}
function simulate() {
  if (source !== "sim") return;
  const a = {
    ideal: [15, 15, 16, 16],
    slouch: [14, 14, 17, 17],
    left: [15, 6, 15, 6],
    right: [6, 15, 6, 15],
    empty: [0, 0, 0, 0],
  }[demoName];
  const kg = a.map((x) => (x === 16 ? 15.9 : x)),
    sum = kg.reduce((a, b) => a + b);
  ingest([
    ++seq,
    seq * 100,
    ...kg.map((x) => Math.round(x * 25000 + Math.random() * 40)),
    ...kg,
    sum,
    null,
    null,
    ...(sum
      ? demoName === "slouch"
        ? [70, 170, 245]
        : [65, 95, 120]
      : [null, null, null]),
  ]);
  lock();
}
setInterval(simulate, 100);
setInterval(() => {
  if (source)
    put("durationValue", new Date(now() - start).toISOString().slice(11, 19));
}, 1000);
for (const [k, m] of Object.entries({
  direct: "esp",
  demo: "sim",
  viewer: "view",
  off: "",
}))
  $(k).onclick = () => choose(m);
document.querySelectorAll(".posture-btn").forEach(
  (b) =>
    (b.onclick = () => {
      demoName = b.dataset.posture;
      document
        .querySelectorAll(".posture-btn")
        .forEach((x) => x.classList.toggle("selected", x === b));
      $("scenario").value = {
        ideal: 2,
        slouch: 3,
        left: 10,
        right: 9,
        empty: 1,
      }[demoName];
      $("scenario").onchange();
    }),
);
$("tareBtn").insertAdjacentHTML(
  "afterend",
  '<button class="btn btn-outline" id="retare">Tare ulang</button> <button class="btn btn-outline" id="cancelCal">Batalkan</button>',
);
async function cal(op) {
  if (!local || source !== "esp" || !online || run) return;
  const kg = +$("referenceWeight").value;
  if (kg < 1 || kg > 10) return toast("Pilih acuan 1–10 kg.");
  if (
    !confirm(
      "Kirim perintah kalibrasi " +
        op +
        " ke ESP32? Pastikan kursi tidak sedang digunakan.",
    )
  )
    return;
  try {
    const r = await fetch("/kalibrasi", {
      method: "POST",
      headers: { "X-Kursi": "1" },
      body: JSON.stringify({ op, kg, step, legacy }),
    });
    put("calibrationMessage", (r.ok ? "" : "Gagal · ") + (await r.text()));
    reset();
  } catch {
    toast("Perintah gagal");
  }
}
$("tareBtn").onclick = () => cal("nol");
$("retare").onclick = () => cal("tare");
$("cancelCal").onclick = () => cal("cancel");
document
  .querySelectorAll("[data-calibrate]")
  .forEach((b) => (b.onclick = () => cal(b.dataset.calibrate.slice(-1))));
let clockOffset = 0;
async function login(mail, pw) {
  try {
    const r = await fetch(
      "https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key=" +
        FB.apiKey,
      {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          email: mail,
          password: pw,
          returnSecureToken: true,
        }),
      },
    );
    if (!r.ok) throw Error();
    const j = await r.json();
    auth = { id: j.idToken, refresh: j.refreshToken, exp: now() + 3300000 };
    const date = Date.parse(r.headers.get("Date"));
    if (Number.isFinite(date)) clockOffset = date - now();
    put("cloud", "Terhubung");
    lock();
    await sync();
    if (!local) choose("view");
    else $("account").open = false;
  } catch {
    auth = null;
    put("cloud", "Gagal masuk · periksa akun dan internet");
    lock();
  }
}
async function firebase(path, data) {
  const a = auth;
  if (!a) throw Error("Masuk kembali");
  if (now() > a.exp) {
    const r = await fetch(
      "https://securetoken.googleapis.com/v1/token?key=" + FB.apiKey,
      {
        method: "POST",
        body: new URLSearchParams({
          grant_type: "refresh_token",
          refresh_token: a.refresh,
        }),
      },
    );
    if (!r.ok) throw Error("Masuk kembali");
    const j = await r.json();
    Object.assign(a, {
      id: j.id_token,
      refresh: j.refresh_token,
      exp: now() + 3300000,
    });
  }
  if (a !== auth) throw Error("Sesi berakhir");
  const r = await fetch(
    FB.databaseURL +
      "/kursi/" +
      path +
      ".json?auth=" +
      encodeURIComponent(a.id),
    {
      method: data ? "PUT" : "GET",
      body: data ? JSON.stringify(data) : undefined,
      cache: "no-store",
      signal: AbortSignal.timeout(data ? 20000 : 10000),
    },
  );
  if (!r.ok) throw Error("Akses Firebase gagal");
  return r.json();
}
async function publish(data) {
  publishing = true;
  lastPub = now();
  try {
    await firebase("live", data);
    if (auth) put("cloud", "Mengirim data langsung");
  } catch {
    if (auth) put("cloud", "Gagal mengirim · periksa jaringan");
  } finally {
    publishing = false;
  }
}
async function sync() {
  if (!auth || loading || source === "sim") return;
  const session = auth;
  loading = true;
  lock();
  try {
    const remote = (await firebase("arsip")) || {};
    if (session !== auth) return;
    for (const r of localRecords)
      if (!remote[r.id]) {
        const doc = { ...r, rows: JSON.stringify(r.rows) };
        await firebase("arsip/" + r.id, doc);
        remote[r.id] = doc;
      }
    if (session !== auth) return;
    cloudRecords = Object.values(remote).map((r) => ({
      ...r,
      rows: JSON.parse(r.rows),
    }));
    put("cloud", "Tersinkron · " + cloudRecords.length + " rekaman");
    summary();
  } catch {
    if (auth) put("cloud", "Arsip belum sinkron · coba lagi");
  } finally {
    loading = false;
    lock();
  }
}
$("login").onsubmit = (e) => {
  e.preventDefault();
  login($("mail").value.trim(), $("pw").value);
  $("pw").value = "";
};
$("sync").onclick = sync;
$("logout").onclick = () => {
  auth = null;
  cloudRecords = [];
  if (source === "view") choose("");
  put("cloud", "Belum masuk");
  summary();
  lock();
};
choose(local ? "esp" : "");
