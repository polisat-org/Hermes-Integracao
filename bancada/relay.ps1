# Ponte de uma porta COM do Windows para o testa_par.mjs no WSL (o WSL não enxerga portas COM).
# Iniciada pelo próprio testa_par.mjs; sai quando a porta some (reset da USB do OBC) ou quando o script fecha a
# conexão, e o script abre de novo. Uso manual (testa_par.mjs --sem-ponte):
#   powershell -ExecutionPolicy Bypass -File bancada\relay.ps1 -Port COM7 -Baud 115200 -TcpPort 8790 -Dtr 1
# -Dtr 1 na porta USB do OBC (o --monitor-usb espera o DTR para começar a imprimir); -Dtr 0 nos ESP32, que
# reiniciam ou entram em modo de gravação com DTR/RTS.
param([string]$Port = "COM7", [int]$Baud = 115200, [string]$TcpHost = "127.0.0.1", [int]$TcpPort = 8790, [int]$Dtr = 0)

$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, "None", 8, "One"
$sp.DtrEnable = ($Dtr -ne 0); $sp.RtsEnable = $false; $sp.ReadTimeout = 50
try { $sp.Open() } catch { Write-Host "[ponte $Port] nao abriu: $($_.Exception.Message)"; exit 2 }

$tcp = New-Object System.Net.Sockets.TcpClient
$tcp.NoDelay = $true
try { $tcp.Connect($TcpHost, $TcpPort) } catch { Write-Host "[ponte $Port] sem script em ${TcpHost}:${TcpPort}"; $sp.Close(); exit 3 }
$ns = $tcp.GetStream()
Write-Host "[ponte $Port] aberta a $Baud"

$buf = New-Object byte[] 4096
try {
  while ($tcp.Connected -and $sp.IsOpen) {
    $idle = $true
    if ($sp.BytesToRead -gt 0) { $n = $sp.Read($buf, 0, $buf.Length); $ns.Write($buf, 0, $n); $idle = $false }
    if ($ns.DataAvailable) { $n = $ns.Read($buf, 0, $buf.Length); if ($n -le 0) { break }; $sp.Write($buf, 0, $n); $idle = $false }
    if ($tcp.Client.Poll(0, [System.Net.Sockets.SelectMode]::SelectRead) -and $tcp.Client.Available -eq 0) { break }
    if ($idle) { Start-Sleep -Milliseconds 5 }
  }
} catch { Write-Host "[ponte $Port] $($_.Exception.Message)" }
try { $tcp.Close() } catch {}
try { $sp.Close() } catch {}
Write-Host "[ponte $Port] fechada"
