# SPDX-License-Identifier: Apache-2.0
# Run only on a GitHub-hosted Windows runner after azure/login.
function New-ArtifactSigningConfig {
    foreach ($key in 'ENDPOINT','ACCOUNT','CERT_PROFILE','PUBLISHER') {
        if (![Environment]::GetEnvironmentVariable("AZURE_SIGNING_$key")) { throw "Missing AZURE_SIGNING_$key" }
    }
    if ($env:AZURE_SIGNING_ENDPOINT -notmatch '^https://[a-z0-9]+\.codesigning\.azure\.net/?$') {
        throw 'Invalid Artifact Signing endpoint.'
    }
    $dir = Join-Path $env:RUNNER_TEMP ('artifact-signing-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $dir | Out-Null
    $archive = Join-Path $dir 'client.zip'
    $url = 'https://api.nuget.org/v3-flatcontainer/microsoft.artifactsigning.client/1.0.151/microsoft.artifactsigning.client.1.0.151.nupkg'
    Invoke-WebRequest -Uri $url -OutFile $archive
    if ((Get-FileHash -LiteralPath $archive).Hash -ne '35375A4BC4E1102DA729FC3D8D9925F774C3BAAE6B8B7FF6398D948CA9AB0D8A') {
        throw 'Unexpected Artifact Signing client digest.'
    }
    Expand-Archive -LiteralPath $archive -DestinationPath $dir
    $metadata = Join-Path $dir 'metadata.json'
    @{
        Endpoint = $env:AZURE_SIGNING_ENDPOINT
        CodeSigningAccountName = $env:AZURE_SIGNING_ACCOUNT
        CertificateProfileName = $env:AZURE_SIGNING_CERT_PROFILE
        CorrelationId = "$env:GITHUB_REPOSITORY-$env:GITHUB_RUN_ID"
        ExcludeCredentials = @('EnvironmentCredential','WorkloadIdentityCredential','ManagedIdentityCredential',
            'SharedTokenCacheCredential','VisualStudioCredential','VisualStudioCodeCredential',
            'AzurePowerShellCredential','AzureDeveloperCliCredential','InteractiveBrowserCredential')
    } | ConvertTo-Json | Set-Content -LiteralPath $metadata -Encoding utf8NoBOM
    return @{ Dlib = (Join-Path $dir 'bin\x64\Azure.CodeSigning.Dlib.dll'); Metadata = $metadata }
}

function Assert-ReleaseSignature([string]$Path) {
    $signature = Get-AuthenticodeSignature -LiteralPath $Path
    if ($signature.Status -ne 'Valid' -or !$signature.TimeStamperCertificate) {
        throw "Missing or invalid timestamped signature on $Path ($($signature.Status))"
    }
    $publisher = $signature.SignerCertificate.GetNameInfo('SimpleName', $false)
    if ($publisher -cne $env:AZURE_SIGNING_PUBLISHER) { throw "Unexpected publisher: $publisher" }
    Write-Host "Verified $Path signed by $publisher with timestamp"
}
