# RustDesk servisini, bu kullanicinin UAC sormadan baslatip durdurabilmesi icin izin verir.
# YONETICI olarak BIR KEZ calistirilir (PowerShell'e sag tikla > Yonetici olarak calistir):
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\rustdesk-izin.ps1
# Sonra PC ajani (Telegram'daki "RustDesk'i Baslat" dugmesi) servisi izinsiz baslatabilir.
# Onkosul: RustDesk servisi bir kez kurulmus olmali (RustDesk'te "Servisi baslat" > Evet).
# RustDesk servisi yeniden kurulursa izin sifirlanabilir, scripti tekrar calistir.

$servis = "RustDesk"

$yonetici = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $yonetici) { Write-Error "Yonetici olarak calistirmalisin."; exit 1 }

if (-not (Get-Service -Name $servis -ErrorAction SilentlyContinue)) {
  Write-Error "'$servis' servisi bulunamadi. Once RustDesk'te 'Servisi baslat' ile kur (bir kez UAC'ye Evet de)."
  exit 1
}

$sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$sddl = ((sc.exe sdshow $servis) | Where-Object { $_ -match '^D:' }) -join ''
if (-not $sddl) { Write-Error "Servis izinleri okunamadi."; exit 1 }

if ($sddl -like "*;;;$sid)*") {
  Write-Host "Bu kullanici icin izin zaten var."
  exit 0
}

# LC: durum sorgula, RP: baslat, WP: durdur, RC: izinleri oku
$ace = "(A;;LCRPWPRC;;;$sid)"
$i = $sddl.IndexOf("S:")
if ($i -ge 0) { $yeni = $sddl.Substring(0, $i) + $ace + $sddl.Substring($i) } else { $yeni = $sddl + $ace }

sc.exe sdset $servis $yeni | Out-Null
if ($LASTEXITCODE -ne 0) { Write-Error "Izin yazilamadi."; exit 1 }
Write-Host "Tamam. Artik $env:USERNAME, '$servis' servisini UAC sormadan baslatip durdurabilir."
