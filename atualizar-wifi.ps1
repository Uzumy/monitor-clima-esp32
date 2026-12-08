# Compila o monitor-clima e envia para o ESP32 pelo Wi-Fi (sem cabo).
# Uso:  .\atualizar-wifi.ps1                 (usa monitorclima.local)
#       .\atualizar-wifi.ps1 192.168.0.50    (usa o IP informado)
# Requisitos: Arduino IDE 2 (com a placa ESP32 e a biblioteca ArduinoJson instaladas)
# e a senha SEGREDO_OTA_SENHA definida em monitor-clima\segredos.h.
# A placa precisa ter sido gravada antes pelo cabo com essa mesma senha.

param([string]$Endereco = "monitorclima.local")

$ErrorActionPreference = "Stop"
$pasta  = Join-Path $PSScriptRoot "monitor-clima"
$cli    = "$env:LOCALAPPDATA\Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
$espota = Get-ChildItem "$env:LOCALAPPDATA\Arduino15\packages\esp32\hardware\esp32" -Recurse -Filter espota.exe |
          Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
$build  = Join-Path $env:TEMP "monitor-clima-build"
$fqbn   = "esp32:esp32:esp32:PartitionScheme=min_spiffs"   # obrigatório para a atualização pelo Wi-Fi

if (-not (Test-Path $cli))    { throw "Arduino IDE 2 não encontrado em $cli" }
if (-not $espota)             { throw "espota.exe não encontrado: instale a placa ESP32 no Arduino IDE" }
$segredos = Join-Path $pasta "segredos.h"
if (-not (Test-Path $segredos)) { throw "Crie monitor-clima\segredos.h a partir de segredos.exemplo.h" }
$senha = ([regex]::Match((Get-Content $segredos -Raw), '#define\s+SEGREDO_OTA_SENHA\s+"([^"]+)"')).Groups[1].Value
if (-not $senha) { throw "Defina SEGREDO_OTA_SENHA em monitor-clima\segredos.h" }

Write-Host "Compilando..." -ForegroundColor Cyan
& $cli compile --fqbn $fqbn --output-dir $build $pasta
if ($LASTEXITCODE -ne 0) { throw "Erro na compilação" }

$ip = $Endereco
if ($Endereco -notmatch '^\d+\.\d+\.\d+\.\d+$') {
  $ip = (Resolve-DnsName $Endereco -Type A -ErrorAction Stop | Where-Object IPAddress | Select-Object -First 1).IPAddress
}
Write-Host "Enviando para $ip pelo Wi-Fi (não desligue a placa)..." -ForegroundColor Cyan
& $espota -i $ip -p 3232 -a $senha -f (Join-Path $build "monitor-clima.ino.bin") -r -t 30
if ($LASTEXITCODE -ne 0) { throw "Falha no envio. Confira se a placa está ligada e na mesma rede." }
Write-Host "Pronto! A placa reinicia sozinha em alguns segundos." -ForegroundColor Green
