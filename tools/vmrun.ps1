# tools/vmrun.ps1: one headless, muted run on a netlab test VM, started over
# SSH (tools/vm.sh). The game folder is -Game, the host -Exe; the host's own
# arguments are read from <Out>\<Name>.args (one line: quoting through ssh
# mangles them). Output goes to <Out>\<Name>.log (and the --shot and --wav
# files it names); the run is stopped after -Secs whatever happens.
param([string]$Name = 'run', [int]$Secs = 60,
      [string]$Game = 'C:\netlab\fury3game', [string]$Exe = 'C:\netlab\fury3-run\fury3.exe',
      [string]$Out = 'C:\netlab\fury3-run')
$env:PCRECOMP_MUTE = '1'
$log = Join-Path $Out "$Name.log"
$extra = ''
$argFile = Join-Path $Out "$Name.args"
if (Test-Path $argFile) { $extra = (Get-Content $argFile -Raw).Trim() }
$a = "--run --headless --game `"$Game`" $extra"
$p = Start-Process -FilePath $Exe -ArgumentList $a -WorkingDirectory $Out -PassThru -NoNewWindow `
     -RedirectStandardOutput $log -RedirectStandardError "$log.err"
if (-not $p.WaitForExit($Secs * 1000)) {
    Add-Content $log "[vmrun] still running after $Secs s: stopped"
}
# The host and its relaunched children (the headless desktop, the held image).
$base = [IO.Path]::GetFileNameWithoutExtension($Exe)
Get-Process $base -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Add-Content $log "[vmrun] exit $($p.ExitCode)"
