# PC Uzaktan Açma (ESP32 + Telegram)

Evdeki bilgisayarı Telegram'dan açıp kapatmak için bir ESP32 projesi. ESP32 sürekli prizde durur, Telegram botuyla konuşur ve ev ağına Wake-on-LAN (magic packet) gönderir. PC'de çalışan küçük bir PowerShell ajanı sayesinde kapatma, uyku, yeniden başlatma ve kilitleme de yapılabilir. Bilgisayarın dışarıya açık hiçbir portu yoktur.

<!-- Ekran görüntüsü eklemek için dosyayı docs/img/ klasörüne koy ve aşağıdaki satırı aç:
![Telegram menüsü](docs/img/telegram-menu.png)
-->

## Ne işe yarar

- Evden uzaktayken PC'yi Telegram'dan açmak (`PC'yi Aç`).
- PC'yi belirli bir süre sonra otomatik açtırmak, kapattırmak ya da uyutmak (zamanlayıcı).
- PC açık mı kapalı mı öğrenmek, kapanırsa ya da elektrik giderse haber almak.
- Betikle "PC'yi uyut, N dakika sonra uyandır" demek (uzun işlerin ortasında enerji tasarrufu için).

## Nasıl çalışır

```
Telegram ──► ESP32 (prizde, 7/24) ──► magic packet ──► PC'nin ağ kartı ──► PC açılır
                 ▲
                 │ 5 sn'de bir "bekleyen komut var mı?" (imzalı HTTP)
                 │
            PC ajanı (PowerShell) ──► shutdown / uyku / kilit
```

ESP32 PC'ye komut gönderemez, magic packet sadece açar. Bu yüzden kapatma gibi komutlar için PC'deki ajan komutu ESP32'den **çeker** (pull). PC'ye dışarıdan bağlanılmaz.

## Özellikler

- Telegram butonlu menü: aç, durum, zamanlayıcı kur/durum/iptal, bilgi, geçmiş, güç menüsü.
- Açma, kapatma ve uyku zamanlayıcıları. Zamanlayıcılar ESP32 yeniden başlasa da korunur.
- Güç komutları (kapat, yeniden başlat, uyku) için onay adımı. Kapatma zorlanmaz, kaydedilmemiş iş varsa kapanmaz.
- Elektrik kesintisi tespiti ve kesinti süresinin Telegram'a bildirilmesi.
- Yerel ağ için HMAC-SHA256 imzalı API (tekrar oynatma korumalı).
- Dış izleme (isteğe bağlı): healthchecks.io ile ESP32'nin kendi elektriği kesilirse uyarı.
- Kendini koruma: bellek azalırsa, WiFi uzun süre kesilirse ya da kod donarsa otomatik yeniden başlama.
- WiFi kopma günlüğü: süre, sebep ve sinyal gücü `/gecmis` içinde görünür.
- Kablosuz güncelleme (OTA), şifreli.
- Spam koruması ve yetkisiz kullanıcı bildirimi. Bot yalnızca tanımlı chat ID'ye cevap verir.

## Gerekenler

- ESP32 geliştirme kartı
- Arduino IDE ve **ESP32 paketi 2.0.17** (3.x sürümünde bağlantı sorunu yaşandı)
- Arduino kütüphanesi: `UniversalTelegramBot` (ve bağımlılığı `ArduinoJson`)
- Kablolu ağa bağlı, Wake-on-LAN destekleyen bir Windows PC
- Bir Telegram botu ([@BotFather](https://t.me/BotFather) ile oluştur)

## Kurulum

### 1. PC tarafı (Wake-on-LAN)

- BIOS'ta PCI-E cihazla uyandırma ("Resume By PCI-E Device") açık, "ErP Ready" kapalı olmalı.
- Windows'ta Hızlı Başlatma kapalı olmalı.
- Ağ kartı özelliklerinde "Magic Packet ile uyandır" açık olmalı.
- Modemde PC ve ESP32 için sabit IP (DHCP rezervasyonu) tanımla.

### 2. ESP32 yazılımı

```text
pc_uyandirici/secrets.h.example  ->  pc_uyandirici/secrets.h
```

`secrets.h` içine WiFi bilgilerini, bot tokenini, chat ID'ni, OTA şifresini, API anahtarını ve PC'nin MAC adresini yaz. Sonra `pc_uyandirici.ino` dosyasındaki ağ ayarlarını (ESP32'nin ve PC'nin IP adresi, ağ geçidi) kendi ağına göre düzenle ve karta yükle.

### 3. PC ajanı (kapat / uyku / kilit için)

PowerShell'de, yönetici izni gerekmeden:

```powershell
.\pc_ajan\pc-ajan-kur.ps1
```

Betik ajanı kullanıcı profiline kopyalar, API anahtarını `secrets.h`'den okuyup oraya yazar ve oturum açılınca başlayan bir görev zamanlayıcı görevi oluşturur. Ajan yalnızca Windows oturumu açıkken çalışır.

Kaldırmak için:

```powershell
Unregister-ScheduledTask -TaskName "PC Uyandirici Ajan" -Confirm:$false
Remove-Item -Recurse "$env:LOCALAPPDATA\PcEspAjan"
```

İsteğe bağlı: Telegram'dan RustDesk servisini başlatabilmek için, RustDesk servisi kuruluyken yönetici PowerShell'de bir kez çalıştır:

```powershell
.\pc_ajan\rustdesk-izin.ps1
```

### 4. Uyku + zamanlayıcı betiği

```powershell
.\uyku-zamanla.ps1 -Dakika 300
```

Önce ESP32'ye zamanlayıcıyı kurar, geri okuyup doğrular, sonra PC'yi uykuya alar. Zamanlayıcı doğrulanamazsa PC'yi **uyutmaz**. Ayrıntılar ve API için [docs/API.md](docs/API.md).

> ESP32'yi PC'nin USB portundan değil, duvar adaptöründen beslemelisin. PC uykuya geçince USB gücü kesilir ve ESP32 PC'yi uyandıramaz.

## Telegram komutları

| Komut | Açıklama |
|---|---|
| `/ac` | PC'yi uyandırır |
| `/durum` | PC açık mı (ping) |
| `/zamanla 120` | 120 dk sonra PC'yi açar |
| `/zamanlakapat 120`, `/zamanlauyku 120` | Süre sonunda kapatır / uyutur |
| `/zamanlayici`, `/iptal` | Zamanlayıcıyı gösterir / iptal eder |
| `/kapat`, `/yenidenbaslat`, `/uyku`, `/kilitle` | PC güç komutları (onay ister) |
| `/rustdesk` | PC'de RustDesk servisini başlatır |
| `/bilgi`, `/gecmis` | ESP32 durumu, son olaylar ve WiFi kopmaları |

## Güvenlik

- `secrets.h` ve ajanın `anahtar.txt` dosyası asla repoya konmaz (`.gitignore`'da).
- Bot yalnızca `CHAT_ID`'ye cevap verir. Telegram hesabına iki adımlı doğrulama aç.
- Yerel API imzalıdır, yalnızca ev ağından kabul edilir. İstekler düz HTTP olduğu için içerik ağ dinleyene görünür ama anahtar ağdan geçmez.
- Modemde port açılmaz, dış erişim sadece Telegram üzerindendir.
- Ayrıntılar: [docs/GUVENLIK.md](docs/GUVENLIK.md)

## Bilinen sınırlar

- Evin elektriği kesilirse PC uyku durumunu kaybeder, taze açılır.
- Tamamen kapalı PC'de Windows oturumu açılmadan ajan çalışmaz.
- ESP32 elektriği kesilirse haber veremez. Bunun için dış izleme servisi kullanılabilir.

## Lisans

[MIT](LICENSE)
