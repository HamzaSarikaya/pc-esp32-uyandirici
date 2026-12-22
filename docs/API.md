# Yerel API

ESP32, yerel ağda (`192.168.1.x`) bir HTTP API sunar. Adres: `http://<ESP32-IP>`. API, `uyku-zamanla.ps1` ve PC ajanı tarafından kullanılır.

| İstek | Ne yapar | Cevap |
|---|---|---|
| `GET /` | ESP32 ayakta mı (imzasız) | `ESP calisiyor` |
| `GET /durum` | PC açık mı (ping) | `acik` / `kapali` |
| `GET /ac` | PC'yi hemen uyandırır | `tamam` |
| `GET /zamanla?dk=N` | N dakika sonra PC'yi açacak zamanlayıcı kurar | `zamanlayici kuruldu: N dk` |
| `GET /zamanlayici` | Kalan süreyi okur (doğrulama için) | `kalan_dk=N` / `yok` |
| `GET /iptal` | Açma zamanlayıcısını iptal eder | `zamanlayici iptal edildi` / `zamanlayici yok` |
| `GET /komut` | Yalnızca PC ajanı içindir; bekleyen güç komutunu teslim eder | `kapat`, `yeniden`, `uyku`, `kilit`, `iptal`, `rustdesk`, `yok` |

`dk` değeri 1 ile 10080 arasında olmalıdır (en fazla 7 gün).

## İmzalama

`/` dışındaki her istek iki başlıkla imzalanır. Anahtar ağda dolaşmaz.

- `X-Zaman`: UTC unix saniyesi (ESP32 saatinden en fazla 60 sn farklı olabilir)
- `X-Imza`: `HMAC-SHA256(API_KEY, "yol|zaman|dk")`, küçük harfli hex (64 karakter)
  - `yol` = `/zamanla` gibi istek yolu
  - `dk` = sorgudaki `dk` değeri, yoksa boş
  - Örnek veri: `/zamanla|1730000000|300`, `/durum|1730000000|`

Aynı imza ikinci kez kabul edilmez (tekrar oynatma koruması). Geçersiz imzada ESP32 yarım saniye bekleyip `401` döner.

PowerShell örneği için `uyku-zamanla.ps1` içindeki `Imzali-Istek` fonksiyonuna bak.

## uyku-zamanla.ps1

```powershell
.\uyku-zamanla.ps1 -Dakika 300                 # zamanlayıcı kur, doğrula, PC'yi uyut
.\uyku-zamanla.ps1 -Dakika 5 -SadeceZamanla    # sadece zamanlayıcı kur, uyutma
```

Betik sırayla şunları yapar, biri başarısız olursa PC'yi uykuya **almaz** (çıkış kodu 1):

1. ESP32'ye zamanlayıcıyı kurar (3 deneme).
2. Geri okuyup doğrular (kalan süre beklenenle ±2 dk uyumlu mu).
3. 5 saniye bekler, PC'yi uykuya alır.

ESP32 PC'nin USB'sine takılıysa (CP210x / CH340) betik PC'yi uyutmayı reddeder. ESP32 ayrıca prizdeyse `-ESPUsbYoksay` ile zorlanabilir.

## Hata tablosu

| Belirti | Olası neden |
|---|---|
| `401 yetkisiz` | PC ve ESP32 saati arasında 60 sn'den fazla fark var ya da anahtar yanlış |
| Zaman aşımı | ESP32 kapalı, WiFi yok ya da ESP32 yeniden başlıyor |
| `503 saat alinamadi` | ESP32 NTP'den saati alamamış, birkaç dk sonra dene |
| `400 dk 1-10080 olmali` | Süre aralık dışında |
