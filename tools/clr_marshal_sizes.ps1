# clr_marshal_sizes.ps1 -- the oracle for wet_clilayout: every non-generic, non-enum value
# type in an assembly, with the size the CLR gives it. Marshal.SizeOf answers the *marshalled*
# question, so the comparison only uses structs with no bool/char field (the C side flags those
# with marshal_differs and skips them), where the two answers coincide.
param(
    [string]$Assembly = 'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
)
$a = [Reflection.Assembly]::LoadFrom($Assembly)
$mi = [Runtime.InteropServices.Marshal].GetMethod('SizeOf', [Type[]]@([Type]))
foreach ($t in $a.GetTypes()) {
    if (-not $t.IsValueType) { continue }
    if ($t.IsEnum) { continue }
    if ($t.ContainsGenericParameters) { continue }
    try {
        $s = $mi.Invoke($null, @($t))
        "{0}`t{1}" -f $t.FullName, $s
    } catch { }
}
