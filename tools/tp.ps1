# Teleport host A by writing the nav record position: tp.ps1 x y z
param([double]$x,[double]$y,[double]$z,[int]$procId=44180,[string]$rec="0x240113f569e")
$env:TEMP="$PSScriptRoot\..\tmp"; $env:TMP=$env:TEMP
$a = "0x{0:x}" -f ([Convert]::ToInt64($rec,16) + 0x420)
python -I $PSScriptRoot\fr_poke.py $procId $a $x $y $z
