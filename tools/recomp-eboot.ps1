# tradução do eboot fora da sessão, com vigia de memória (8 GB de RAM: passar de ~5 GB derruba a máquina)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $PSScriptRoot
$dump = Join-Path $here '..\sfxt-dump'
$log  = Join-Path $dump 'recomp-eboot.log'
$env:PYTHONPATH = (Resolve-Path (Join-Path $here 'vitarecomp')).Path  # a cópia do sfxt-android (com as mudanças)
$env:PYTHONIOENCODING = 'utf-8'
Remove-Item -Recurse -Force (Join-Path $dump 'gen\eboot') -ErrorAction SilentlyContinue
$p = Start-Process python -ArgumentList '-P','tools/vr.py','recomp','--link','../sfxt-dump/sfxt-link.json','--module','eboot','-o','../sfxt-dump/gen/eboot' `
     -WorkingDirectory $here -RedirectStandardOutput $log -RedirectStandardError "$log.err" -PassThru -WindowStyle Hidden
$p.PriorityClass = 'BelowNormal'
$pico = 0
while (-not $p.HasExited) {
  Start-Sleep 5; $p.Refresh()
  $mb = [int]($p.PrivateMemorySize64/1MB); if ($mb -gt $pico) { $pico = $mb }
  "$(Get-Date -f HH:mm:ss) privado=$mb MB pico=$pico MB" | Set-Content "$log.mem"
  if ($mb -gt 5000) { Stop-Process -Id $p.Id -Force; "MORTO pelo vigia: $mb MB" | Add-Content "$log.mem"; break }
}
"fim codigo=$($p.ExitCode) pico=$pico MB" | Add-Content "$log.mem"
