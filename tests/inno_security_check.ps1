# Static regression check for the elevated installer's obsolete-file cleanup.
# Inno Setup Pascal Script cannot be unit tested from the C++ harness, so verify the safety
# invariants in the installer source itself. No files are created or deleted by this check.
param([string]$Installer = (Join-Path (Split-Path -Parent $PSScriptRoot) 'installer\CHARONOS.iss'))

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $Installer)) { throw "Installer script not found: $Installer" }
$src = Get-Content -LiteralPath $Installer -Raw
$fail = 0
function Check([bool]$ok, [string]$what) {
    if ($ok) { Write-Host "PASS  $what" } else { Write-Host "FAIL  $what"; $script:fail++ }
}

Check ($src -match 'CHARONOS_REPARSE_ATTR\s*=\s*\$400') 'reparse-point constant defined'
Check ($src -match 'function IsUserDataPath') 'user-data paths are recognised'
$userFn = [regex]::Match($src, '(?s)function IsUserDataPath.*?\r?\nend;')
if ($userFn.Success) {
    foreach ($p in @('portable.ini', 'settings', 'projects', 'downloads')) {
        Check ($userFn.Value -match [regex]::Escape($p)) "user-data exclusion present: $p"
    }
} else { Check $false 'user-data function body found' }

# Extract the implementation body (the forward declaration ends with "forward;").
$bodyMatch = [regex]::Match($src, '(?s)procedure RemoveOrphanedFilesInDir\(Dir, RelDir: String; var Keep: TArrayOfString\);\r?\nvar.*?\r?\nend;')
Check $bodyMatch.Success 'cleanup procedure body found'
if ($bodyMatch.Success) {
    $body = $bodyMatch.Value
    $reparseIdx = $body.IndexOf('(Rec.Attributes and CHARONOS_REPARSE_ATTR) = 0')
    $userIdx = $body.IndexOf('not IsUserDataPath(Rel)')
    $dirIdx = $body.IndexOf('(Rec.Attributes and ATTR_DIRECTORY) <> 0')
    $deleteIdx = $body.IndexOf('DeleteFile(Child)')
    Check ($reparseIdx -ge 0) 'reparse points detected during cleanup'
    Check ($userIdx -ge 0 -and $userIdx -lt $dirIdx) 'user-data paths excluded before recursion/deletion'
    Check ($reparseIdx -ge 0 -and $reparseIdx -lt $dirIdx -and $dirIdx -lt $deleteIdx) `
          'directory recursion and deletion are inside the reparse-point guard'
}

Check ($src -match 'if not IsSafeRelativePath\(line\) then Exit') 'tampered manifest aborts cleanup'
Check ($src -match 'GetArrayLength\(Keep\)\s*=\s*0\s+then Exit') 'empty manifest deletes nothing'
Check ($src -match 'Length\(Data\)\s*>\s*4\s*\*\s*1024\s*\*\s*1024') 'manifest size bounded'

if ($fail -gt 0) { Write-Host "inno_security_check: $fail failure(s)"; exit 1 }
Write-Host 'inno_security_check: all checks passed'
exit 0
