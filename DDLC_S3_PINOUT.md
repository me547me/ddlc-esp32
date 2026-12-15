# Doki Doki Literature Club! (ESP32-S3 TR) - Pin Semasi ve Kurulum

Bu proje, senin **ESP32-S3-N16R8** (`16 MB Flash / 8 MB OPI PSRAM`) kartinla ayni Bruce S3 pinlerini kullanir; sadece bir adet **Pasif Buzzer** eklenmistir.

## Pin Baglantilari

| Bilesen | ESP32-S3 Pin | Aciklama |
|---|---|---|
| **ST7789 Ekran** | `CS=10, MOSI=11, SCLK=12, DC=13, RST=14, BL=9` | `320x240` yatay PSRAM framebuffer |
| **Potansiyometre** | `GPIO 4` (`3.3V` + `GND` uclari, orta uc `GPIO 4`) | Menu, secim ve siir kelimesi gezme |
| **BOOT Tusu** | `GPIO 0` | Kisa bas: Onay/Ilerle · Uzun bas (`0.7s`): Oyun Menusu |
| **RGB LED 1 & 2** | `GPIO 16` ve `GPIO 17` (`DIN`) | 2 adet 6'li WS2812B serit (karaktere gore renk) |
| **Pasif Buzzer** | **`GPIO 15`** (`+` uc) ve **`GND`** (`-` uc) | DDLC OST muzikleri + glitch/hover SFX |
| **Opsiyonel SD Kart** | `CS=5, MOSI=6, SCLK=7, MISO=8` | Olsa da calisir olmasa da |

> **Not:** Aktif buzzer yerine **pasif piezo buzzer** takarsan melodilerin tam frekanslarini dogru calar.

---

## Oynanis Ozet (4 Perde Turkce)
- **Potansiyometre** ile secenek / siir kelimeleri arasinda gez.
- **BOOT (Kisa bas):** Diyalog ilerlet / Secim yap / Dosya sil.
- **BOOT (Uzun basili tut ~0.7 sn):** Oyun Menusu (`Devam Et`, `Kaydet`, `Dosyalar (characters/)`, `Ayarlar`).
- **Perde 3 Surprizi:** Uzay Sinifindayken Oyun Menusunden `Dosyalar (characters/)` -> `monika.chr`'yi silip oyuna don!

---

## PC'deki DDLC (Epic Games) Gorsellerini Iceri Aktarma
Epic Games'ten oyunu indirdiginde (`/home/mehmete/Games/` altina indirdikten sonra) PC dosyalarini dogrudan ESP32-S3'e cevirebilirsin:

```fish
python3 /home/mehmete/Masaüstü/agy/ddlc-esp32s3/tools/import_pc_ddlc.py "/home/mehmete/Games/DokiDokiLiteratureClub"
cd /home/mehmete/Masaüstü/agy/ddlc-esp32s3
/home/mehmete/Projeler/bruce-cyd/.venv/bin/pio run -t buildfs
```
Sonrasinda yeni `littlefs.bin`'i `0x210000` adresine veya `esptool merge-bin` ile tek `.bin` haline getirip atabilirsin.

---

## CYD-2USB (`PSRAM'siz Stok 2432S028`) Surumu — Okul Modu
- **Tamamen PSRAM'siz calisir:** Dogrudan ekrana cizer (`0 KB` tam ekran tamponu).
- **Dokunmatik Kontroller:** Seceneklere, siir kelimelerine ve metin kutusuna dogrudan dokun.
- **Okul / Gizli Mod:** Acilista ses (`%0`) ve arka RGB LED kapali baslar (istersen `Ayarlar` menusunden acilir).
- **Boss Key (Hesap Makinesi):** Sagdaki/ekrandaki sol-ust **`[Saat]`** butonuna dokun veya arkadaki fiziksel **`BOOT`** tusuna bas -> aninda sessiz **Hesap Makinesi** ekranina gecer! (Geri donmek icin sol uste dokun veya tekrar `BOOT`'a bas.)
- **Otomatik Kayit:** Her 5 diyalogda, secimlerde ve siirlerde otomatik `/save.dat` kaydeder.

