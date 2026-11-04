# Güvenlik notları

## Gizli bilgiler

`pc_uyandirici/secrets.h` WiFi şifresini, bot tokenini, chat ID'yi, OTA şifresini ve API anahtarını içerir. Bu dosya `.gitignore`'dadır ve repoya konmamalıdır. Repoda yalnızca `secrets.h.example` bulunur.

Bir bilgi yanlışlıkla paylaşılırsa:

- Bot tokeni: BotFather'da `/revoke` ile yenile.
- WiFi şifresi: modemden değiştir.
- API anahtarı: `secrets.h`'de değiştirip karta yükle, `pc-ajan-kur.ps1`'i yeniden çalıştır.

## Tehdit modeli

- **En zayıf halka Telegram hesabıdır.** Hesap ele geçirilirse bot da ele geçirilmiş olur. İki adımlı doğrulama aç. Zarar verebilecek komutlar (kapat, yeniden başlat) onay ister.
- Bot yalnızca `CHAT_ID`'ye cevap verir. Başkası yazarsa sahibine bildirim gider (10 dakikada bir), yazana cevap verilmez.
- Spam koruması: 20 saniyede 5'ten fazla komut yok sayılır.
- Yerel API yalnızca `192.168.1.x` ağından ve geçerli HMAC imzasıyla çalışır. İmza 60 sn geçerlidir, ikinci kez kullanılamaz. İstekler düz HTTP'dir; içerik görünür ama anahtar ağdan geçmez.
- Ajan, komut cevabını imza ile doğrulamaz. Aynı ağda ARP sahteciliği yapabilen biri sahte komut enjekte edebilir. Güvenmediğin bir ağda kullanma.
- OTA şifrelidir ve yalnızca yerel ağda çalışır.
- Modemde port açılmaz.

## Telegram sertifikası

ESP32, Telegram'ın kök sertifikasını kütüphaneden alır. Sertifika zinciri değişirse bağlantı sessizce kopabilir. ESP32 15 dakika Telegram'a ulaşamaz ama sunucuya TCP bağlantısı kurabilirse geçici olarak doğrulamasız moda geçer ve bunu bildirir. Yeniden başlayınca doğrulama tekrar denenir. Kalıcı çözüm `UniversalTelegramBot` kütüphanesini güncellemektir.

## Otomatik Windows girişi

Elektrik kesintisinden sonra PC taze açılırsa kilit ekranında kalır ve ajan başlamaz. Otomatik giriş bunu çözer ama bilgisayara fiziksel erişimi olan herkesin girmesine izin verir. Önerilmez. Uykudan dönüşte oturum zaten sürer.
