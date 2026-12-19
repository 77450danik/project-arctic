# The access list a program gives a file is the one it reads back (ntos,
# kernel/drivers/ntos/io/file.c). G HUB's installer makes a folder for
# SYSTEM, Administrators and Everyone and stops when it reads another list.
$sid = { param($k) [Security.Principal.SecurityIdentifier]::new([Security.Principal.WellKnownSidType]$k, $null) }
$rule = { param($k, $r, $i = 'ContainerInherit,ObjectInherit') [Security.AccessControl.FileSystemAccessRule]::new((& $sid $k), $r, $i, 'None', 'Allow') }
$show = { param($p) (Get-Acl $p).Sddl -replace '^.*?(?=D:)' }
# without what the parent folder adds, as Windows adds it to a list that is not protected
$own = { param($p) (& $show $p) -replace '^D:AI', 'D:' -replace '\(A;[A-Z]*ID;[^)]*\)' }
$bad = 0
function Check($what, $want, $got) {
    if ($want -eq $got) { "ok    $what" } else { $script:bad++; "FAIL  $what`n      want $want`n      got  $got" }
}
$root = Join-Path $env:TEMP "acl-$(Get-Random)"
[void](New-Item -ItemType Directory $root)
$plain = & $show $root

$sd = [Security.AccessControl.DirectorySecurity]::new()
'BuiltinAdministratorsSid', 'LocalSystemSid' | ForEach-Object { $sd.AddAccessRule((& $rule $_ FullControl)) }
$sd.AddAccessRule((& $rule WorldSid ReadAndExecute))
$want = $sd.GetSecurityDescriptorSddlForm('Access')
$dir = Join-Path $root secured
[void][IO.FileSystemAclExtensions]::CreateDirectory($sd, $dir)
Check 'a folder made with a list' $want (& $show $dir)
$rules = (Get-Acl $dir).GetAccessRules($true, $true, [Security.Principal.NTAccount])
Check 'its rules, as the installer counts them' 3 $rules.Count
Check 'Administrators among them' 1 @($rules | Where-Object { "$($_.IdentityReference)" -match 'Administrators|Адмін' }).Count
Set-Content (Join-Path $dir f.txt) 'x'
Check 'its owner still writes in it' 'x' (Get-Content (Join-Path $dir f.txt))

$later = Join-Path $root later
[void](New-Item -ItemType Directory $later)
Check 'a folder made without one' $plain (& $show $later)
[IO.FileSystemAclExtensions]::SetAccessControl([IO.DirectoryInfo]::new($later), $sd)
Check 'a list set afterwards' $want (& $own $later)
$before = & $show $later
1..3 | ForEach-Object { Set-Acl $later (Get-Acl $later) }
Check 'read and written back three times' $before (& $show $later)
$sd.SetAccessRuleProtection($true, $false)
[IO.FileSystemAclExtensions]::SetAccessControl([IO.DirectoryInfo]::new($later), $sd)
Check 'a protected one, nothing added' $sd.GetSecurityDescriptorSddlForm('Access') (& $show $later)
Check 'and it says it is protected' $true (Get-Acl $later).AreAccessRulesProtected

$file = Join-Path $root file.txt
Set-Content $file 'y'
$fs = [Security.AccessControl.FileSecurity]::new()
$fs.AddAccessRule((& $rule BuiltinAdministratorsSid FullControl None))
$fs.AddAccessRule((& $rule WorldSid Read None))
[IO.FileSystemAclExtensions]::SetAccessControl([IO.FileInfo]::new($file), $fs)
Check 'a list set on a file' $fs.GetSecurityDescriptorSddlForm('Access') (& $own $file)
Move-Item $file (Join-Path $root moved.txt)
Check 'and after it is renamed' $fs.GetSecurityDescriptorSddlForm('Access') (& $own (Join-Path $root moved.txt))

Remove-Item -Recurse -Force $root
Check 'all of it deleted' $false (Test-Path $root)
"acl-roundtrip: $(if ($bad) { "$bad FAILED" } else { 'all ok' })"