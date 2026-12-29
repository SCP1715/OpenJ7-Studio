param(
    [Parameter(Mandatory = $true)]
    [string]$LongPath
)

Add-Type -Namespace OpenJ7 -Name NativePath -MemberDefinition '[System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode)] public static extern uint GetShortPathName(string longPath, System.Text.StringBuilder shortPath, uint bufferSize);'

$buffer = New-Object System.Text.StringBuilder 32768
$result = [OpenJ7.NativePath]::GetShortPathName($LongPath, $buffer, [uint32]$buffer.Capacity)
if ($result -eq 0 -or $result -ge $buffer.Capacity) {
    exit 1
}

$buffer.ToString()
