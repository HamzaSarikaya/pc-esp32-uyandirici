# PC'yi uykuya alir ve ESP32'ye "N dakika sonra beni uyandir" der.
# Kullanim:  .\uyku-zamanla.ps1 -Dakika 300
#            .\uyku-zamanla.ps1 -Dakika 300 -SadeceZamanla   (uykuya almadan sadece zamanlayici kurar)
#
# Guvenlik: PC ancak su sartlarin HEPSI saglanirsa uykuya alinir:
#   1) ESP'ye ulasildi ve zamanlayici kuruldu (3 deneme),
#   2) zamanlayici ESP'den geri okunup dogrulandi (kalan sure beklenenle uyumlu).
# Biri basarisiz olursa PC uykuya ALINMAZ ve script hata koduyla (1) cikar.
#
# Istekler HMAC ile imzalanir (anahtar aga cikmaz). PC ve ESP saatleri 60 sn icinde esit olmali.

param(
  [Parameter(Mandatory = $true)][int]$Dakika,
  [switch]$SadeceZamanla,
  [switch]$ESPUsbYoksay
)

$espIp = "192.168.1.120"
$secretsYolu = Join-Path $PSScriptRoot "pc_uyandirici\secrets.h"

# Guvenlik agi: ESP32 PC'nin USB'sine takiliysa PC uyurken ESP'nin gucu kesilebilir ve PC'yi uyandiramaz.
if (-not $SadeceZamanla -and -not $ESPUsbYoksay) {
  $usb = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.FriendlyName -match 'CP210|CH340|USB-SERIAL' })
  if ($usb.Count -gt 0) {
    Write-Error ("ESP32 PC'nin USB'sine takili gorunuyor (" + $usb[0].FriendlyName + "). PC uyuyunca USB gucu kesilir ve ESP uyandiramaz. USB'yi cikarip ESP'yi prize tak. ESP ayrica prizdeyse -ESPUsbYoksay ile zorlayabilirsin. PC uykuya ALINMADI.")
    exit 1
  }
}

if ($Dakika -lt 3) { Write-Error "En az 3 dakika ver (PC'nin uykuya gecmesi icin pay birak)."; exit 1 }
if (-not (Test-Path $secretsYolu)) { throw "secrets.h bulunamadi: $secretsYolu" }
$secrets = Get-Content $secretsYolu -Raw
if ($secrets -notmatch '#define\s+API_KEY\s+"([^"]+)"') { throw "API_KEY secrets.h icinde bulunamadi" }
$anahtar = $Matches[1]

function Imzali-Istek([string]$yol, [string]$dk = "") {
  $zaman = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
  $veri = "$yol|$zaman|$dk"
  $hmac = New-Object System.Security.Cryptography.HMACSHA256
  $hmac.Key = [System.Text.Encoding]::UTF8.GetBytes($anahtar)
  $bytes = $hmac.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($veri))
  $imza = ($bytes | ForEach-Object { $_.ToString("x2") }) -join ""
  $uri = "http://$espIp$yol"
  if ($dk) { $uri += "?dk=$dk" }
  Invoke-RestMethod -Uri $uri -Headers @{ "X-Zaman" = "$zaman"; "X-Imza" = $imza } -TimeoutSec 10
}

# 1) Zamanlayiciyi kur (3 deneme)
$kuruldu = $false
for ($i = 1; $i -le 3 -and -not $kuruldu; $i++) {
  try {
    $cevap = Imzali-Istek "/zamanla" "$Dakika"
    Write-Host "ESP: $cevap"
    $kuruldu = $true
  } catch {
    Write-Warning "Deneme $i basarisiz: $($_.Exception.Message)"
    if ($i -lt 3) { Start-Sleep -Seconds 3 }
  }
}
if (-not $kuruldu) {
  Write-Error "Zamanlayici KURULAMADI (ESP kapali, WiFi yok ya da PC/ESP saat farki 60 sn'den fazla olabilir). PC uykuya ALINMADI."
  exit 1
}

# 2) Geri oku ve dogrula
try {
  $durum = ("" + (Imzali-Istek "/zamanlayici")).Trim()
} catch {
  Write-Error "Zamanlayici dogrulanamadi: $($_.Exception.Message). PC uykuya ALINMADI."
  exit 1
}
if ($durum -notmatch '^kalan_dk=(\d+)$') {
  Write-Error "Beklenmeyen cevap: '$durum'. PC uykuya ALINMADI."
  exit 1
}
$kalan = [int]$Matches[1]
if ([math]::Abs($kalan - $Dakika) -gt 2) {
  Write-Error "Dogrulama tutmadi: istenen $Dakika dk, ESP'de kalan $kalan dk. PC uykuya ALINMADI."
  exit 1
}
Write-Host "Dogrulandi: ESP'de $kalan dk sonrasina zamanlayici kayitli."

if ($SadeceZamanla) { exit 0 }

Write-Host "PC 5 saniye sonra uykuya geciyor..."
Start-Sleep -Seconds 5
rundll32.exe powrprof.dll,SetSuspendState 0,1,0
