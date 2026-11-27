# Painel em tempo real da EPS (Nano rodando eps_nano.ino).
# Uso:  powershell -ExecutionPolicy Bypass -File eps_live.ps1 [-Port COM11] [-Periodo 2]
# Teclas: q = sair | p = pausa | v l s f w c = repassa o comando ao Nano (saida aparece em "eventos")
# Grava ../logs/<data-hora>_eps_live.csv (uma linha por bateria por leitura) e _eps_live.log (serial crua).
param([string]$Port = "COM11", [int]$Baud = 115200, [double]$Periodo = 2)

$ErrorActionPreference = "Stop"
$logDir = Join-Path $PSScriptRoot "..\logs"
if (!(Test-Path $logDir)) { New-Item -ItemType Directory $logDir | Out-Null }
$stamp = Get-Date -Format "yyyy-MM-dd-HH-mm-ss"
$csv = Join-Path $logDir "${stamp}_eps_live.csv"
$raw = Join-Path $logDir "${stamp}_eps_live.log"
"hora,bat,vin_mV,vsys_mV,vbatt_mV,ichg_mA,iin_mA,ntc_pct,chg_stat,vin_stat,vsys_stat,max_mV,soc_pct,reg0d" | Set-Content -Encoding ASCII $csv

$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, "None", 8, "One"
$sp.NewLine = "`n"; $sp.ReadTimeout = 50; $sp.DtrEnable = $false; $sp.RtsEnable = $false
try { $sp.Open() } catch { Write-Host "Nao abriu $Port ($($_.Exception.Message)). Feche o Monitor Serial da IDE / outro logger." -ForegroundColor Red; exit 1 }

function NovoBat { @{ ok = $null; vin = $null; vsys = $null; vbatt = $null; ichg = $null; iin = $null; ntc = $null; chg = "-"; vinst = $null;
                      vsysst = $null; r0d = "-"; max = $null; soc = $null; resumo = "-"; t = $null; hist = New-Object System.Collections.ArrayList } }
$bat = @{ 1 = (NovoBat); 2 = (NovoBat) }
$ina41 = "-"; $ina40 = "-"; $presentes = "-"
$eventos = New-Object System.Collections.ArrayList
$cur = 0; $pausa = $false; $prox = [DateTime]::Now; $ultimaRx = $null; $n = 0

function Evento($s) { [void]$eventos.Add((Get-Date -Format "HH:mm:ss") + " " + $s.Trim()); while ($eventos.Count -gt 8) { $eventos.RemoveAt(0) } }
function Spark($h) {
  if ($h.Count -eq 0) { return "" }
  $mx = [Math]::Max(1, ($h | Measure-Object -Maximum).Maximum); $s = ""
  foreach ($v in $h) { $s += [char](0x2581 + [Math]::Min(7, [int][Math]::Floor($v / $mx * 7.999))) }
  return $s
}
function F($v, $u) { if ($null -eq $v) { "   --" + $u } else { ("{0,5}" -f $v) + $u } }

function Trata($l) {
  Add-Content -Path $raw -Value ((Get-Date -Format "HH:mm:ss.fff") + " " + $l)
  $script:ultimaRx = [DateTime]::Now
  if ($l -match "MP2733 bateria (\d)") { $script:cur = [int]$matches[1]; $bat[$script:cur].ok = $true; return }
  if ($l -match "MP2733 bat(\d) nao responde") { $b = $bat[[int]$matches[1]]; $b.ok = $false; $b.vbatt = $b.vin = $b.vsys = $b.ichg = $b.iin = $null; return }
  if ($script:cur -gt 0) {
    $b = $bat[$script:cur]
    if ($l -match "REG0C VIN_STAT=(\d).*CHG_STAT=(.+?) NTC_FLOAT.*VSYS_STAT=(\d)") { $b.vinst = [int]$matches[1]; $b.chg = $matches[2]; $b.vsysst = [int]$matches[3]; return }
    if ($l -match "REG0D (.*)") { $b.r0d = $matches[1].Trim(); return }
    if ($l -match "VBATT=(\d+) mV VSYS=(\d+) mV VIN=(\d+) mV ICHG=(\d+) mA IIN=(\d+) mA NTC=([\d.]+)%") {
      $b.vbatt = [int]$matches[1]; $b.vsys = [int]$matches[2]; $b.vin = [int]$matches[3]; $b.ichg = [int]$matches[4]; $b.iin = [int]$matches[5]
      $b.ntc = $matches[6]; $b.t = Get-Date
      [void]$b.hist.Add($b.ichg); while ($b.hist.Count -gt 40) { $b.hist.RemoveAt(0) }
      $r0d = $b.r0d -replace ",", ";"
      "{0},{1},{2},{3},{4},{5},{6},{7},{8},{9},{10},{11},{12},{13}" -f (Get-Date -Format "HH:mm:ss"), $script:cur, $b.vin, $b.vsys, $b.vbatt, $b.ichg, $b.iin,
        $b.ntc, $b.chg, $b.vinst, $b.vsysst, $b.max, $b.soc, $r0d | Add-Content -Encoding ASCII $csv
      $script:cur = 0; return
    }
  }
  if ($l -match "^\s*bat(\d):(.*)$") {
    $b = $bat[[int]$matches[1]]; $resto = $matches[2]
    if ($resto -match "chg=\S+ \(([^)]*)\)") { $b.resumo = $matches[1] } elseif ($resto -match "MP2733 ausente") { $b.resumo = "MP2733 ausente" }
    if ($resto -match "MAX17048 (\d+) mV ([\d.]+)%") { $b.max = [int]$matches[1]; $b.soc = $matches[2] } elseif ($resto -match "MAX17048 ausente") { $b.max = $null; $b.soc = $null }
    return
  }
  if ($l -match "13v8=(.*)\(INA 0x41\)") { $script:ina41 = $matches[1].Trim(); return }
  if ($l -match "INA3221 0x41.*ausente") { $script:ina41 = "ausente"; return }
  if ($l -match "paineis \(INA 0x40.*\): (SP1=.*)") { $script:ina40 = $matches[1].Trim(); return }
  if ($l -match "INA3221 0x40.*ausente") { $script:ina40 = "ausente"; return }
  if ($l -match "eps presentes=\S+ (.*)") { $script:presentes = $matches[1]; return }
  if ($l -match "FALHAS|FAULT|info:|=>|BLOQUEIA|configurado|nao respond|canal \d|principal|linhas em|watchdog|REG0A|telemetria|desconhecido|EPS no Arduino") { Evento $l }
}

function Desenha {
  $w = [Math]::Max(80, [Console]::WindowWidth - 1)
  $o = New-Object System.Collections.ArrayList
  $estado = if ($pausa) { "PAUSADO" } else { "lendo a cada ${Periodo}s" }
  $rx = if ($ultimaRx) { "{0:N1}s" -f ([DateTime]::Now - $ultimaRx).TotalSeconds } else { "nunca" }
  [void]$o.Add("EPS ao vivo  $Port  $(Get-Date -Format 'HH:mm:ss')  [$estado]  ultima resposta do Nano: ha $rx   leituras: $n")
  [void]$o.Add("q sair | p pausa | v falhas  s varre I2C  l registradores  f BATTFET  w watchdog")
  [void]$o.Add("")
  [void]$o.Add("                     Bateria 1 (canal 0)            Bateria 2 (canal 1)")
  [void]$o.Add(("-" * 78))
  $lin = @(
    @("VIN", "vin", " mV"), @("VSYS", "vsys", " mV"), @("VBATT (MP2733)", "vbatt", " mV"), @("ICHG (carga)", "ichg", " mA"),
    @("IIN (entrada)", "iin", " mA"), @("VBATT (MAX17048)", "max", " mV"))
  foreach ($r in $lin) { [void]$o.Add(("  {0,-18} {1,-30} {2}" -f $r[0], (F $bat[1][$r[1]] $r[2]), (F $bat[2][$r[1]] $r[2]))) }
  $soc = foreach ($i in 1, 2) { if ($bat[$i].soc) { "$($bat[$i].soc) %" } else { "--" } }
  [void]$o.Add(("  {0,-18} {1,-30} {2}" -f "SOC (MAX17048)", $soc[0], $soc[1]))
  $ntc = foreach ($i in 1, 2) { if ($bat[$i].ntc) { "$($bat[$i].ntc) %" } else { "--" } }
  [void]$o.Add(("  {0,-18} {1,-30} {2}" -f "NTC", $ntc[0], $ntc[1]))
  [void]$o.Add(("  {0,-18} {1,-30} {2}" -f "CHG_STAT", $bat[1].chg, $bat[2].chg))
  $vs = foreach ($i in 1, 2) { if ($null -eq $bat[$i].vsysst) { "--" } elseif ($bat[$i].vsysst -eq 1) { "1 (normal)" } else { "0 (em VSYS_MIN)" } }
  [void]$o.Add(("  {0,-18} {1,-30} {2}" -f "VSYS_STAT", $vs[0], $vs[1]))
  [void]$o.Add(("  {0,-18} {1,-30} {2}" -f "ICHG historico", (Spark $bat[1].hist), (Spark $bat[2].hist)))
  [void]$o.Add("")
  foreach ($i in 1, 2) {
    $b = $bat[$i]; $ok = if ($b.ok -eq $false) { "MP2733 NAO RESPONDE" } else { $b.resumo }
    [void]$o.Add("  bat${i}: $ok")
    [void]$o.Add("        REG0D: $($b.r0d)")
  }
  [void]$o.Add("")
  [void]$o.Add("  INA 0x41 (13V8/5V): $ina41")
  [void]$o.Add("  INA 0x40 (paineis): $ina40")
  [void]$o.Add("  presentes: $presentes")
  [void]$o.Add("")
  [void]$o.Add("  eventos:")
  foreach ($e in $eventos) { [void]$o.Add("    $e") }
  for ($i = $eventos.Count; $i -lt 8; $i++) { [void]$o.Add("") }
  [void]$o.Add("")
  [void]$o.Add("  csv: $csv")
  [Console]::SetCursorPosition(0, 0)
  foreach ($s in $o) { if ($s.Length -gt $w) { $s = $s.Substring(0, $w) }; [Console]::Write($s.PadRight($w) + "`n") }
}

[Console]::OutputEncoding = [Text.Encoding]::UTF8
[Console]::CursorVisible = $false
Clear-Host
$buf = ""; $ultimoDesenho = [DateTime]::MinValue
try {
  while ($true) {
    try { $buf += $sp.ReadExisting() } catch { Evento "erro na serial: $($_.Exception.Message)"; Start-Sleep -Milliseconds 500 }
    while (($i = $buf.IndexOf("`n")) -ge 0) { $l = $buf.Substring(0, $i).TrimEnd("`r"); $buf = $buf.Substring($i + 1); if ($l.Trim()) { Trata $l } }
    if (!$pausa -and [DateTime]::Now -ge $prox) { $sp.Write("at"); $n++; $prox = [DateTime]::Now.AddSeconds($Periodo) }
    while ([Console]::KeyAvailable) {
      $k = [Console]::ReadKey($true).KeyChar
      if ($k -eq 'q') { return }
      elseif ($k -eq 'p') { $pausa = !$pausa }
      elseif ("vlsfwc".Contains([string]$k)) { $sp.Write([string]$k); Evento ">> $k" }
    }
    if (([DateTime]::Now - $ultimoDesenho).TotalMilliseconds -ge 300) { Desenha; $ultimoDesenho = [DateTime]::Now }
    Start-Sleep -Milliseconds 30
  }
} finally {
  $sp.Close(); [Console]::CursorVisible = $true
  Write-Host "`nfechado. csv: $csv"
}
