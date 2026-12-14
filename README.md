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

### [Dasbor ErgoSense](https://ergosense-kursi-41c7.web.app)

Simulasi dapat dicoba tanpa akun. Pemantauan Firebase, arsip, dan ekspor rekaman kursi memerlukan akun operator. Satu baris mewakili satu sampel. Rekaman simulasi disimpan terpisah dan diberi awalan SIM.

**Laptop pengirim**  
Salin `docs/config.example.js` menjadi `docs/config.js` lalu isi konfigurasi aplikasi web Firebase sendiri. Aktifkan login email dan kata sandi. Ganti UID_OPERATOR pada contoh aturan dengan UID operator sebelum memasang aturan Realtime Database. Akses publik ke database harus tetap tertutup.

Pasang requests dengan `python -m pip install requests`. Atur KURSI_IP jika alamat kursi berbeda. Jalankan `python hub.py` dan masukkan akun lokal ESP32. Penghubung membaca respons teks atau JSON melalui HTTP. Kalibrasi memerlukan tindakan operator pada dasbor lokal.

Untuk memakai model, letakkan modul privat KursiML.js di samping hub.py. Saat data masih mentah, centang status kursi diduduki hanya selama pengamatan peserta. Masuk ke Firebase di dasbor laptop untuk mengirim prediksi dan menyimpan rekaman. Pada perangkat pemantau, masuk dengan akun yang sama lalu pilih Sinkronkan arsip.

**Berkas pribadi**  
Konfigurasi, akun operator, model terlatih dan rekaman peserta disimpan di luar GitHub. Relay otomatis khusus laptop pengirim memakai profil lokal. Dasbor dapat berjalan tanpa relay otomatis selama tab pengirim terbuka dan masuk ke Firebase.
