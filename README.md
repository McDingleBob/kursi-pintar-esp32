# Kursi pintar ESP32

Dua model regresi logistik menghasilkan satu pasangan, misalnya **Tengah – Bungkuk**.

- Panggul memakai empat median beban (C = 1).
- Punggung memakai median VL2 dan VL3, selisihnya, serta proporsi bacaan kedua kanal (C = 0,1).
- SVM linear (C = 0,1) memprediksi langsung satu dari 12 pasangan sebagai pembanding.

[![Buka di Colab](https://colab.research.google.com/assets/colab-badge.svg)](https://colab.research.google.com/github/McDingleBob/kursi-pintar-esp32/blob/main/KursiPintar.ipynb)

**Colab** — Jalankan semua sel dan pilih satu CSV rekaman kursi saat diminta. Bandingkan regresi logistik, KNN, dan SVM linear. Hasil uji antarpartisipan ada di `prediksi.csv`.

**Data jarak** — Jika `kanal` bernilai nol, prediksi punggung hanya mencerminkan pola data kosong. Simulasi mereset hitungan pengingat pada kondisi ini.

**Demo luring** — Ekstrak hasil Colab. Letakkan `dua_model.json` dan `kursi_semua.csv` di samping `demo.py`, lalu jalankan `python demo.py` dengan NumPy dan pandas. Hasil pelatihan ulang tersimpan di `demo.csv` dan tidak digunakan untuk evaluasi.

**ESP32** — Salin `secrets.h.example` menjadi `secrets.h` di folder sketch dan isi kredensial lokal. Instal VL53L0X dari Pololu. Unggah `KursiPintar.ino` ke ESP32 Dev Module. Buka alamat IP dari Serial Monitor pada 115200 baud.
