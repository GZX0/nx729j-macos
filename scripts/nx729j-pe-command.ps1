param(
    [ValidateSet('status', 'window', 'messages', 'slots', 'wcn', 'touch', 'fastboot')]
    [string]$Command = 'status',
    [string]$Address = '172.16.42.1',
    [int]$Port = 2222
)

$ErrorActionPreference = 'Stop'
$client = [System.Net.Sockets.TcpClient]::new()
try {
    $client.Connect($Address, $Port)
    $stream = $client.GetStream()
    $writer = [System.IO.StreamWriter]::new($stream, [System.Text.Encoding]::ASCII, 4096, $true)
    $writer.NewLine = "`n"
    $writer.AutoFlush = $true

    # Read the greeting before issuing a command. The PE socket is intentionally
    # a small, unauthenticated, read-only diagnostic endpoint on the USB link.
    $line = [System.Text.StringBuilder]::new()
    $one = New-Object byte[] 1
    while ($stream.Read($one, 0, 1) -eq 1 -and $one[0] -ne 10) {
        if ($one[0] -ne 13) { [void]$line.Append([char]$one[0]) }
    }
    if ($line.Length) { Write-Output $line.ToString() }
    $writer.WriteLine($Command)
    $stream.ReadTimeout = 1000
    $buffer = New-Object byte[] 4096
    $response = [System.IO.MemoryStream]::new()
    try {
        do {
            $count = $stream.Read($buffer, 0, $buffer.Length)
            if ($count -gt 0) {
                $response.Write($buffer, 0, $count)
            }
        } while ($count -gt 0)
    } catch [System.IO.IOException] {
        # The PE keeps the connection open for the next command. A one-second
        # idle timeout marks the end of this response.
    }
    $bytes = $response.ToArray()
    if ($Command -in @('slots', 'wcn', 'touch')) {
        # Keep the binary report lossless. The ASCII header remains visible in
        # the base64 payload and can be decoded with [Convert]::FromBase64String.
        [Convert]::ToBase64String($bytes)
    } else {
        [System.Text.Encoding]::ASCII.GetString($bytes).TrimEnd("`r", "`n")
    }
} finally {
    if ($response) { $response.Dispose() }
    if ($writer) { $writer.Dispose() }
    if ($stream) { $stream.Dispose() }
    if ($client) { $client.Dispose() }
}
