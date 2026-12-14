# Kursi pintar ESP32

Empat load cell dan tiga VL53L0X. Klasifikasi posisi panggul dilakukan di komputer.

[![Buka di Colab](https://colab.research.google.com/assets/colab-badge.svg)](https://colab.research.google.com/github/McDingleBob/kursi-pintar-esp32/blob/main/KursiPintar.ipynb)

**Colab** — Jalankan semua sel dan pilih `kursi_semua.csv` saat diminta. Regresi logistik, KNN, dan SVM linear masing-masing diuji dengan tiga pengaturan. Data latih dan uji berasal dari peserta berbeda.

**ESP32** — Salin `secrets.h.example` menjadi `secrets.h` di folder sketch dan isi kredensial lokal. Instal VL53L0X dari Pololu. Unggah `KursiPintar.ino` ke ESP32 Dev Module. Buka alamat IP dari Serial Monitor pada 115200 baud.
