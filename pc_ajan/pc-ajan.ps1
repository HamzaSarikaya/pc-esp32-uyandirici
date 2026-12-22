# PC ajani: ESP32'ye her 5 saniyede bir "bekleyen komut var mi" diye sorar ve uygular.
# Komutlar: kapat, yeniden, uyku, kilit, iptal, rustdesk.
# Kapatma ve yeniden baslatma ZORLA YAPILMAZ (/f yok): Baslat menusundeki "Bilgisayari kapat"
# ile ayni sekilde acik uygulamalara kapanma istegi gider, kaydedilmemis is varsa kapanmayabilir.
# Kurulum: pc-ajan-kur.ps1 (Gorev Zamanlayici ile oturum acilinca baslar, 5 dk'da bir da kontrol eder).
# Anahtar: %LOCALAPPDATA%\PcEspAjan\anahtar.txt   Gunluk: %LOCALAPPDATA%\PcEspAjan\ajan.log

$espIp = "192.168.1.120"
$klasor = Join-Path $env:LOCALAPPDATA "PcEspAjan"
$anahtarYolu = Join-Path $klasor "anahtar.txt"
$logYolu = Join-Path $klasor "ajan.log"

function Yaz([string]$mesaj) {
  try {
    if ((Test-Path $logYolu) -and ((Get-Item $logYolu).Length -gt 100KB)) { Remove-Item $logYolu -Force }
    Add-Content -Path $logYolu -Value ("{0}  {1}" -f (Get-Date -Format "dd.MM HH:mm:ss"), $mesaj)
  } catch { }
}

if (-not (Test-Path $anahtarYolu)) { Yaz "anahtar.txt yok, cikiliyor"; exit 1 }
$anahtar = (Get-Content $anahtarYolu -Raw).Trim()
if (-not $anahtar) { Yaz "anahtar bos, cikiliyor"; exit 1 }

function Imzali-Istek([string]$yol, [string]$dk = "") {
  $zaman = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
  $veri = "$yol|$zaman|$dk"
  $hmac = New-Object System.Security.Cryptography.HMACSHA256
  $hmac.Key = [System.Text.Encoding]::UTF8.GetBytes($anahtar)
  $bytes = $hmac.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($veri))
  $imza = ($bytes | ForEach-Object { $_.ToString("x2") }) -join ""
  $uri = "http://$espIp$yol"
  if ($dk) { $uri += "?dk=$dk" }
  Invoke-RestMethod -Uri $uri -Headers @{ "X-Zaman" = "$zaman"; "X-Imza" = $imza } -TimeoutSec 8
}

# RustDesk servisini baslatir. Normalde yonetici izni (UAC) ister; rustdesk-izin.ps1 bir kez calistirilinca
# bu kullanici servisi izinsiz baslatabilir.
function RustDesk-Baslat {
  try {
    $s = Get-Service -Name "RustDesk" -ErrorAction Stop
    if ($s.Status -eq "Running") { Yaz "RustDesk servisi zaten calisiyor"; return }
    Start-Service -Name "RustDesk" -ErrorAction Stop
    Yaz "RustDesk servisi baslatildi"
  } catch {
    Yaz "RustDesk servisi baslatilamadi: $($_.Exception.Message)"
  }
}

Yaz "Ajan basladi (PID $PID)"
$hataSayisi = 0

while ($true) {
  try {
    $komut = ("" + (Imzali-Istek "/komut")).Trim()
    if ($hataSayisi -gt 0) { Yaz "ESP'ye tekrar ulasildi"; $hataSayisi = 0 }
    if ($komut -and $komut -ne "yok") { Yaz "Komut: $komut" }
    switch ($komut) {
      "kapat"   { shutdown.exe /s /t 30 /c "ESP32 uzaktan kapatma: 30 saniye icinde kapanacak. Iptal icin Telegram'dan Kapatmayi Iptal Et." }
      "yeniden" { shutdown.exe /r /t 30 /c "ESP32 uzaktan yeniden baslatma: 30 saniye icinde baslayacak. Iptal icin Telegram'dan Kapatmayi Iptal Et." }
      "uyku"    { rundll32.exe powrprof.dll,SetSuspendState 0,1,0 }
      "kilit"   { rundll32.exe user32.dll,LockWorkStation }
      "iptal"   { shutdown.exe /a }
      "rustdesk" { RustDesk-Baslat }
    }
  } catch {
    $hataSayisi++
    if ($hataSayisi -eq 1 -or ($hataSayisi % 60) -eq 0) { Yaz "Hata ($hataSayisi): $($_.Exception.Message)" }
  }
  Start-Sleep -Seconds 5
}
