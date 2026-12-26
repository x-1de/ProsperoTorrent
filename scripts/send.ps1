<#
.SYNOPSIS
  Sends dist\ProsperoTorrent.elf to the ELF loader on your PS5 (elfldr, port 9021).
.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\send.ps1 -Ps5 192.168.1.50
#>
param([Parameter(Mandatory = $true)][string]$Ps5, [int]$Port = 9021, [string]$Elf = "")
$ErrorActionPreference = "Stop"
if (-not $Elf) { $Elf = Join-Path $PSScriptRoot "..\dist\ProsperoTorrent.elf" }
$bytes = [IO.File]::ReadAllBytes((Resolve-Path $Elf).Path)
if ($bytes.Length -lt 64 -or $bytes[0] -ne 0x7F -or $bytes[1] -ne 0x45) { throw "$Elf is not an ELF file" }
$client = New-Object Net.Sockets.TcpClient
if (-not $client.ConnectAsync($Ps5, $Port).Wait(5000)) { throw "no answer from ${Ps5}:$Port. Is the ELF loader running?" }
$stream = $client.GetStream()
$stream.Write($bytes, 0, $bytes.Length)
$stream.Flush()
$client.Client.Shutdown([Net.Sockets.SocketShutdown]::Send)
Write-Host "Sent $($bytes.Length) bytes. Program output (Ctrl+C stops watching, the program keeps running):"
$buffer = New-Object byte[] 4096
while (($n = $stream.Read($buffer, 0, $buffer.Length)) -gt 0) { [Console]::Write([Text.Encoding]::UTF8.GetString($buffer, 0, $n)) }
$client.Close()
