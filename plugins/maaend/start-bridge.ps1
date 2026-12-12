[CmdletBinding()]
param(
    [ValidateRange(1, 65535)][int]$UpstreamPort = 12701,
    [string]$CatalogDirectory
)

$ErrorActionPreference = 'Stop'
$manifestPath = Join-Path $PSScriptRoot '.pudding-plugin/manifest.json'
$entry = (Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json).entry
$endpoint = [Uri]$entry.run
if ($endpoint.Scheme -ne 'http' -or $endpoint.Host -ne '127.0.0.1' -or $endpoint.AbsolutePath -ne '/mcp') {
    throw 'Expected a local HTTP MCP endpoint in entry.run.'
}
if ($entry.headers.'X-Pudding-Token' -cnotmatch '^\$\{ENV:([A-Za-z_][A-Za-z0-9_]*)\}$') {
    throw 'Expected an environment variable reference for X-Pudding-Token.'
}
$tokenVariable = $Matches[1]
if (-not [Environment]::GetEnvironmentVariable($tokenVariable)) {
    throw "Missing process environment: $tokenVariable"
}
$bridge = Join-Path $PSScriptRoot 'bridge\maaend-bridge.exe'
if (-not (Test-Path -LiteralPath $bridge -PathType Leaf)) {
    throw "Bridge payload is missing: $bridge"
}
if ($CatalogDirectory) {
    $previous = $env:MAAEND_CATALOG_DIR
    try {
        $env:MAAEND_CATALOG_DIR = (Resolve-Path -LiteralPath $CatalogDirectory).ProviderPath
        & $bridge --offline --token-env $tokenVariable --port $endpoint.Port
    } finally {
        $env:MAAEND_CATALOG_DIR = $previous
    }
} else {
    & $bridge --upstream-port $UpstreamPort --token-env $tokenVariable --port $endpoint.Port
}
exit $LASTEXITCODE
