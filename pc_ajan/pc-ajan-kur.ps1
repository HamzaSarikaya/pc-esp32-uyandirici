# PC ajanini kurar (ya da gunceller): scripti ve anahtari kullanici profiline kopyalar,
# Gorev Zamanlayici gorevi olusturur:
#   - oturum acilinca baslar,
#   - her 5 dakikada bir kontrol eder ve ajan kapanmissa yeniden baslatir (ayni anda tek kopya),
#   - pencere acmaz (conhost --headless), yani kazara kapatilamaz.
# Yonetici izni GEREKMEZ (sadece senin kullanici hesabin icin).
# Kaldirmak icin:
#   Unregister-ScheduledTask -TaskName "PC Uyandirici Ajan" -Confirm:$false
#   Remove-Item -Recurse "$env:LOCALAPPDATA\PcEspAjan"

$hedef = Join-Path $env:LOCALAPPDATA "PcEspAjan"
New-Item -ItemType Directory -Force $hedef | Out-Null

$secretsYolu = Join-Path $PSScriptRoot "..\pc_uyandirici\secrets.h"
if (-not (Test-Path $secretsYolu)) { throw "secrets.h bulunamadi: $secretsYolu" }
$secrets = Get-Content $secretsYolu -Raw
if ($secrets -notmatch '#define\s+API_KEY\s+"([^"]+)"') { throw "API_KEY secrets.h icinde bulunamadi" }
Set-Content -Path (Join-Path $hedef "anahtar.txt") -Value $Matches[1] -NoNewline -Encoding ascii

$script = Join-Path $hedef "pc-ajan.ps1"
Copy-Item (Join-Path $PSScriptRoot "pc-ajan.ps1") $script -Force

# Eski ajan calisiyorsa durdur (yeni surum devralsin)
Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" |
  Where-Object { $_.CommandLine -match 'PcEspAjan' } |
  ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }

$action = New-ScheduledTaskAction -Execute "conhost.exe" `
  -Argument "--headless powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$script`""

$tetik1 = New-ScheduledTaskTrigger -AtLogOn -User "$env:USERDOMAIN\$env:USERNAME"
$tetik2 = New-ScheduledTaskTrigger -Once -At (Get-Date).AddMinutes(1) `
  -RepetitionInterval (New-TimeSpan -Minutes 5) -RepetitionDuration (New-TimeSpan -Days 3650)

$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
  -StartWhenAvailable -MultipleInstances IgnoreNew -ExecutionTimeLimit ([TimeSpan]::Zero)

Register-ScheduledTask -TaskName "PC Uyandirici Ajan" -Action $action -Trigger @($tetik1, $tetik2) `
  -Settings $settings -Description "ESP32'den gelen kapat/uyku/kilit komutlarini uygular" -Force | Out-Null
Start-ScheduledTask -TaskName "PC Uyandirici Ajan"

Write-Host "Ajan kuruldu ve baslatildi. 10 saniye sonra Telegram'da Bilgi'ye bas: 'PC ajani: aktif' yazmali."
Write-Host "Gunluk: $hedef\ajan.log"
