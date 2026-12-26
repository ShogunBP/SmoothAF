[CmdletBinding()]
param(
    [switch]$Build,
    [switch]$TestOnly,
    [switch]$ArmVerify,
    [switch]$Clean,
    [switch]$Release,
    [switch]$PromoteVersion,
    [switch]$ValidateOnly,
    [switch]$NonInteractive,
    [string]$FromRelease = '',
    [int]$TargetMajor = -1,
    [string]$ArtifactsRoot = '',
    [string]$LegacyRoot = $env:SMOOTHAF_LEGACY_ROOT,
    [string]$SymbolSource = $env:SMOOTHAF_SYMBOL_SOURCE,
    [string]$ArmVerifyDestination = $env:SMOOTHAF_ARM_VERIFY_DESTINATION
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$script:SmoothAfInteractive = -not $NonInteractive -and -not ($Build -or $TestOnly -or $ArmVerify -or $Clean -or $Release -or $PromoteVersion -or $ValidateOnly)
$script:SmoothAfTranscriptStarted = $false
$script:SmoothAfLogPath = $null
try {
    # Use a unique local report; never overwrite a previous diagnostic log.
    $logRoot = if ([string]::IsNullOrWhiteSpace($ArtifactsRoot)) {
        Join-Path $PSScriptRoot 'artifacts'
    } elseif ([IO.Path]::IsPathRooted($ArtifactsRoot)) { $ArtifactsRoot } else { Join-Path $PSScriptRoot $ArtifactsRoot }
    $logDir = Join-Path $logRoot 'reports\build-logs'
    New-Item -ItemType Directory -Path $logDir -Force | Out-Null
    $logName = 'build-{0}-{1}.log' -f (Get-Date -Format 'yyyyMMdd-HHmmss'), ([guid]::NewGuid().ToString('N').Substring(0, 8))
    $script:SmoothAfLogPath = Join-Path $logDir $logName
    Start-Transcript -LiteralPath $script:SmoothAfLogPath -ErrorAction Stop | Out-Null
    $script:SmoothAfTranscriptStarted = $true
    Write-Host "Log desta execucao: $script:SmoothAfLogPath"
} catch {
    Write-Warning "Nao foi possivel iniciar o log: $($_.Exception.Message)"
}
try {

$actionCount = @($Build, $TestOnly, $ArmVerify, $Clean, $Release, $PromoteVersion, $ValidateOnly | Where-Object { $_ }).Count
if ($actionCount -gt 1 -and -not ($Build -and $Clean) -and -not ($Build -and $Release)) {
    throw 'Incompatible options: choose one primary action (-Build, -Release, -ArmVerify, -TestOnly, -Clean, -PromoteVersion, or -ValidateOnly).'
}
if (-not $PromoteVersion -and (-not [string]::IsNullOrWhiteSpace($FromRelease) -or $TargetMajor -ge 0)) {
    throw '-FromRelease and -TargetMajor can only be used together with -PromoteVersion.'
}

$ProjectRoot = (Resolve-Path -LiteralPath $PSScriptRoot).Path
$Dockerfile = Join-Path $ProjectRoot 'docker\Dockerfile'
$Image = 'smoothaf-legacy-build:bookworm'
$OutputRoot = if ([string]::IsNullOrWhiteSpace($ArtifactsRoot)) {
    Join-Path $ProjectRoot 'artifacts'
} elseif ([IO.Path]::IsPathRooted($ArtifactsRoot)) {
    [IO.Path]::GetFullPath($ArtifactsRoot)
} else {
    [IO.Path]::GetFullPath((Join-Path $ProjectRoot $ArtifactsRoot))
}
if (-not [string]::IsNullOrWhiteSpace($ArmVerifyDestination) -and
    -not [IO.Path]::IsPathRooted($ArmVerifyDestination)) {
    throw "-ArmVerifyDestination must be an absolute path: $ArmVerifyDestination"
}
$ArmVerifyRoot = if ([string]::IsNullOrWhiteSpace($ArmVerifyDestination)) {
    Join-Path $OutputRoot 'arm-verify'
} elseif (Test-Path -LiteralPath $ArmVerifyDestination) {
    (Resolve-Path -LiteralPath $ArmVerifyDestination).Path
} else {
    [IO.Path]::GetFullPath($ArmVerifyDestination)
}
$ArmVerifyRoot = [IO.Path]::GetFullPath($ArmVerifyRoot)
if ((Split-Path -Leaf $ArmVerifyRoot) -ne 'arm-verify') {
    throw "-ArmVerifyDestination must name an arm-verify directory: $ArmVerifyRoot"
}
$ArmVerifyModulePath = Join-Path $ArmVerifyRoot 'smoothaf.mo'
$ArmVerifyArtifactsRoot = Split-Path -Parent $ArmVerifyRoot
$ShortCommit = (& git -c core.autocrlf=true -C $ProjectRoot rev-parse --short=12 HEAD).Trim()
if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($ShortCommit)) { throw 'Unable to determine source commit for Build ID.' }
$Dirty = (& git -c core.autocrlf=true -C $ProjectRoot status --porcelain)
$BuildSuffix = if ($Dirty) { '-dirty' } else { '' }

if ([string]::IsNullOrWhiteSpace($LegacyRoot)) {
    $legacyCandidates = @(
        (Join-Path $ProjectRoot 'docs\references\magic-lantern-branch-lua_fix'),
        (Join-Path $ProjectRoot 'docs\references\magic-lantern')
    )
    foreach ($candidate in $legacyCandidates) {
        if (Test-Path -LiteralPath $candidate -PathType Container) {
            $LegacyRoot = $candidate
            break
        }
    }
}

if ([string]::IsNullOrWhiteSpace($SymbolSource)) {
    $symbolCandidates = @()
    if (-not [string]::IsNullOrWhiteSpace($LegacyRoot)) {
        $symbolCandidates += Join-Path $LegacyRoot '600D_102.SYM'
    }
    $symbolCandidates += Join-Path $ProjectRoot 'docs\references\600D_102.SYM'
    foreach ($candidate in $symbolCandidates) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            $SymbolSource = $candidate
            break
        }
    }
}

function Require-Command([string]$Name) {
    if (-not (Get-Command $Name -ErrorAction SilentlyContinue)) { throw "Command not found: $Name" }
}

function Run-Docker([string[]]$Arguments) {
    & docker @Arguments
    if ($LASTEXITCODE -ne 0) { throw "Docker failed with exit code $LASTEXITCODE." }
}

function Invoke-ArtifactsValidation([string]$ArtifactsRoot = $OutputRoot) {
    Require-Command 'python'
    & python -B (Join-Path $ProjectRoot 'tools\validate_artifacts.py') --artifacts-root $ArtifactsRoot --repo-root $ProjectRoot
    if ($LASTEXITCODE -ne 0) { throw "Artifacts policy validation failed for $ArtifactsRoot." }
}

function Get-FileSha256([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Get-CurrentMajorVersion([string]$ArtifactsRoot = $OutputRoot) {
    $versionFile = Join-Path $ArtifactsRoot 'VERSION'
    if (-not (Test-Path -LiteralPath $versionFile -PathType Leaf)) {
        throw "VERSION file not found: $versionFile"
    }
    $raw = (Get-Content -LiteralPath $versionFile -Raw).Trim()
    if ($raw -notmatch '^[0-9]+$') {
        throw "Invalid VERSION content '$raw' in $versionFile (expected non-negative integer)."
    }
    return [int]$raw
}

function Get-NextReleaseTag([string]$ArtifactsRoot, [int]$Major) {
    $releasesRoot = Join-Path $ArtifactsRoot 'releases'
    $maxSeq = 0
    if (Test-Path -LiteralPath $releasesRoot -PathType Container) {
        $pattern = "^v$Major\.(\d{2,})$"
        foreach ($dir in Get-ChildItem -LiteralPath $releasesRoot -Directory) {
            if ($dir.Name -match $pattern) {
                $seq = [int]$Matches[1]
                if ($seq -gt $maxSeq) { $maxSeq = $seq }
            }
        }
    }
    $nextSeq = $maxSeq + 1
    return ('v{0}.{1:D2}' -f $Major, $nextSeq)
}

function Write-Sha256Manifest([string]$Directory, [string]$Sha256) {
    $shaPath = Join-Path $Directory 'SHA256.txt'
    Set-Content -LiteralPath $shaPath -Value "$Sha256  smoothaf.mo" -Encoding ascii
}

function Publish-SequentialRelease(
    [string]$SourceModule,
    [string]$BuildId,
    [string]$Commit,
    [string]$Obs,
    [string]$Status,
    [string]$ArtifactsRoot = $OutputRoot
) {
    $sourceFullPath = (Resolve-Path -LiteralPath $SourceModule).Path
    if (-not (Test-Path -LiteralPath $sourceFullPath -PathType Leaf)) {
        throw "Build output not found: $SourceModule"
    }
    $menuTemp = [IO.Path]::GetTempFileName()
    try {
        & python -B (Join-Path $ProjectRoot 'tools\generate_menu.py') $menuTemp
        if ($LASTEXITCODE -ne 0) { throw 'Falha ao gerar simulador do menu.' }
        $menuHtml = [IO.File]::ReadAllBytes($menuTemp)
    } finally {
        Remove-Item -LiteralPath $menuTemp -Force -ErrorAction SilentlyContinue
    }
    $sourceBytes = [IO.File]::ReadAllBytes($sourceFullPath)
    $sourceSha = Get-FileSha256 $sourceFullPath
    $sourceSize = $sourceBytes.Length
    $major = Get-CurrentMajorVersion $ArtifactsRoot
    $tag = Get-NextReleaseTag -ArtifactsRoot $ArtifactsRoot -Major $major
    $releaseDir = Join-Path $ArtifactsRoot (Join-Path 'releases' $tag)
    if (Test-Path -LiteralPath $releaseDir) {
        throw "Refusing to overwrite existing release directory: $releaseDir"
    }
    New-Item -ItemType Directory -Path $releaseDir -Force | Out-Null
    [IO.File]::WriteAllBytes((Join-Path $releaseDir 'smoothaf-menu.html'), $menuHtml)
    $destModule = Join-Path $releaseDir 'smoothaf.mo'
    Copy-Item -LiteralPath $sourceFullPath -Destination $destModule
    $publishedSha = Get-FileSha256 $destModule
    if ($publishedSha -ne $sourceSha) {
        throw "Published release artifact hash mismatch: $publishedSha != $sourceSha"
    }
    Write-Sha256Manifest -Directory $releaseDir -Sha256 $publishedSha
    Write-ArtifactMetadata -ArtifactPath $destModule -BuildId $BuildId -Commit $Commit -Target 'Canon 600D / 600D.102' -Obs $Obs -Size $sourceSize -Sha256 $publishedSha -Status $Status
    return @{ Tag = $tag; Dir = $releaseDir; Path = $destModule; Size = $sourceSize; Sha256 = $publishedSha }
}

function Get-ValidPromotableReleases(
    [string]$ArtifactsRoot = $OutputRoot,
    [int]$FilterMajor = -1
) {
    $releasesRoot = Join-Path $ArtifactsRoot 'releases'
    $valid = @()
    $skippedDirty = 0
    $skippedInvalid = 0

    if (-not (Test-Path -LiteralPath $releasesRoot -PathType Container)) {
        return @{ Valid = $valid; SkippedDirty = 0; SkippedInvalid = 0 }
    }

    foreach ($dir in Get-ChildItem -LiteralPath $releasesRoot -Directory) {
        if ($dir.Name -notmatch '^v(\d+)\.(\d{2,})$') {
            $skippedInvalid++
            continue
        }
        $relMajor = [int]$Matches[1]
        $relSeq = [int]$Matches[2]
        if ($FilterMajor -ge 0 -and $relMajor -ne $FilterMajor) {
            continue
        }

        $modulePath = Join-Path $dir.FullName 'smoothaf.mo'
        $metaPath = Join-Path $dir.FullName 'ARTIFACT_METADATA.md'
        $shaPath = Join-Path $dir.FullName 'SHA256.txt'
        if (-not ((Test-Path -LiteralPath $modulePath -PathType Leaf) -and
                  (Test-Path -LiteralPath $metaPath -PathType Leaf) -and
                  (Test-Path -LiteralPath $shaPath -PathType Leaf))) {
            $skippedInvalid++
            continue
        }

        $metaText = Get-Content -LiteralPath $metaPath -Raw
        if ($metaText -match '(?i)(?:^|\b)-?dirty\b') {
            $skippedDirty++
            continue
        }

        $actualSha = Get-FileSha256 $modulePath
        $actualSize = (Get-Item -LiteralPath $modulePath).Length
        $shaText = Get-Content -LiteralPath $shaPath -Raw
        if ($shaText -notmatch '([0-9a-fA-F]{64})' -or $Matches[1].ToLowerInvariant() -ne $actualSha) {
            $skippedInvalid++
            continue
        }
        if ($metaText -match '(?i)Size\s*[:|]\s*`?([0-9]+)' -and ([int]$Matches[1] -ne $actualSize)) {
            $skippedInvalid++
            continue
        }
        if ($metaText -match '(?i)SHA-256\s*[:|]\s*`?([0-9a-f]{64})' -and ($Matches[1].ToLowerInvariant() -ne $actualSha)) {
            $skippedInvalid++
            continue
        }

        $commit = 'unknown'
        $obs = 'unknown'
        $buildId = 'unknown'
        if ($metaText -match '(?m)^-\s*Commit:\s*(.+)$') { $commit = $Matches[1].Trim() }
        if ($metaText -match '(?m)^-\s*OBS:\s*(.+)$') { $obs = $Matches[1].Trim() }
        if ($metaText -match '(?m)^-\s*Build ID:\s*(.+)$') { $buildId = $Matches[1].Trim() }

        $valid += [PSCustomObject]@{
            Tag       = $dir.Name
            Major     = $relMajor
            Seq       = $relSeq
            Commit    = $commit
            Obs       = $obs
            Size      = $actualSize
            Sha256    = $actualSha
            BuildId   = $buildId
            UpdatedAt = (Get-Item -LiteralPath $modulePath).LastWriteTime.ToString('yyyy-MM-dd HH:mm')
        }
    }

    $sorted = @($valid | Sort-Object Major, Seq)
    return @{
        Valid          = $sorted
        SkippedDirty   = $skippedDirty
        SkippedInvalid = $skippedInvalid
    }
}

function Select-InteractivePromotion(
    [int]$RequestedMajor = -1,
    [string]$ArtifactsRoot = $OutputRoot
) {
    $currentMajor = Get-CurrentMajorVersion $ArtifactsRoot
    $nextMajor = if ($RequestedMajor -ge 0) { $RequestedMajor } else { $currentMajor + 1 }
    $versionTag = "v$nextMajor.0"
    $versionDir = Join-Path $ArtifactsRoot (Join-Path 'versions' $versionTag)
    if (Test-Path -LiteralPath $versionDir) {
        throw "A versão final $versionTag já existe em $versionDir."
    }

    $scan = Get-ValidPromotableReleases -ArtifactsRoot $ArtifactsRoot -FilterMajor $currentMajor
    $candidates = @($scan.Valid)
    if ($candidates.Count -eq 0) {
        $allScan = Get-ValidPromotableReleases -ArtifactsRoot $ArtifactsRoot -FilterMajor -1
        $candidates = @($allScan.Valid)
        $skippedDirty = $allScan.SkippedDirty
    } else {
        $skippedDirty = $scan.SkippedDirty
    }

    Write-Host ''
    Write-Host "=== Promover Release para Versão Final ($versionTag) ===" -ForegroundColor Cyan
    if ($skippedDirty -gt 0) {
        Write-Host "  (Nota: $skippedDirty release(s) '-dirty' ocultado(s) - versoes finais exigem commit limpo)" -ForegroundColor Yellow
    }

    if ($candidates.Count -eq 0) {
        Write-Host "Nenhum release limpo e válido encontrado em $(Join-Path $ArtifactsRoot 'releases')." -ForegroundColor Yellow
        Write-Host 'Gere um release com o repositório limpo primeiro antes de promover.' -ForegroundColor Yellow
        return $null
    }

    for ($i = 0; $i -lt $candidates.Count; $i++) {
        $c = $candidates[$i]
        $idx = $i + 1
        $latestLabel = if ($i -eq ($candidates.Count - 1)) { '  [mais recente]' } else { '' }
        Write-Host ("  [{0}] {1,-7} | Commit: {2,-12} | OBS: {3,-3} | {4,7} bytes | {5}{6}" -f $idx, $c.Tag, $c.Commit, $c.Obs, $c.Size, $c.UpdatedAt, $latestLabel)
    }
    Write-Host '  [0] Cancelar'
    Write-Host ''

    $defaultCandidate = $candidates[$candidates.Count - 1]
    $rawChoice = Read-Host "Escolha o release para virar $versionTag (número ou tag, Enter = $($defaultCandidate.Tag))"
    if ($null -eq $rawChoice) { return $null }
    $choice = $rawChoice.Trim()

    if ($choice -eq '0' -or $choice -ieq 'q' -or $choice -ieq 'sair' -or $choice -ieq 'cancelar') {
        Write-Host 'Promoção cancelada.' -ForegroundColor Yellow
        return $null
    }

    $selectedTag = $null
    if ([string]::IsNullOrWhiteSpace($choice)) {
        $selectedTag = $defaultCandidate.Tag
    } elseif ($choice -match '^\d+$') {
        $num = [int]$choice
        if ($num -lt 1 -or $num -gt $candidates.Count) {
            throw "Opção inválida: $choice"
        }
        $selectedTag = $candidates[$num - 1].Tag
    } else {
        $matched = @($candidates | Where-Object { $_.Tag -ieq $choice })
        if ($matched.Count -eq 0) {
            throw "Release '$choice' não está na lista de releases válidos para promoção."
        }
        $selectedTag = $matched[0].Tag
    }

    $confirmRaw = Read-Host "Confirmar promoção de $selectedTag -> versions/$versionTag (próximos releases irão para v$nextMajor.01)? [S/n]"
    $confirm = if ($null -eq $confirmRaw) { 'n' } else { $confirmRaw.Trim() }
    if (-not ([string]::IsNullOrWhiteSpace($confirm) -or $confirm -ieq 's' -or $confirm -ieq 'sim' -or $confirm -ieq 'y' -or $confirm -ieq 'yes')) {
        Write-Host 'Promoção cancelada.' -ForegroundColor Yellow
        return $null
    }

    return $selectedTag
}

function Invoke-PromoteVersion(
    [string]$FromReleaseTag = '',
    [int]$RequestedMajor = -1,
    [string]$ArtifactsRoot = $OutputRoot
) {
    $currentMajor = Get-CurrentMajorVersion $ArtifactsRoot
    $nextMajor = if ($RequestedMajor -ge 0) { $RequestedMajor } else { $currentMajor + 1 }
    if ($nextMajor -lt 1) {
        throw "Target major version must be >= 1, got $nextMajor."
    }
    $versionTag = "v$nextMajor.0"
    $versionDir = Join-Path $ArtifactsRoot (Join-Path 'versions' $versionTag)
    if (Test-Path -LiteralPath $versionDir) {
        throw "Refusing to overwrite existing version directory: $versionDir"
    }

    $releasesRoot = Join-Path $ArtifactsRoot 'releases'
    if (-not (Test-Path -LiteralPath $releasesRoot -PathType Container)) {
        throw "Releases directory not found: $releasesRoot"
    }

    $sourceTag = $FromReleaseTag.Trim()
    if ([string]::IsNullOrWhiteSpace($sourceTag)) {
        $pattern = "^v$currentMajor\.(\d{2,})$"
        $bestSeq = -1
        foreach ($dir in Get-ChildItem -LiteralPath $releasesRoot -Directory) {
            if ($dir.Name -match $pattern) {
                $seq = [int]$Matches[1]
                if ($seq -gt $bestSeq) {
                    $bestSeq = $seq
                    $sourceTag = $dir.Name
                }
            }
        }
        if ([string]::IsNullOrWhiteSpace($sourceTag)) {
            throw "No release found for major v$currentMajor in $releasesRoot. Pass -FromRelease explicitly."
        }
    }

    $sourceDir = Join-Path $releasesRoot $sourceTag
    $sourceModule = Join-Path $sourceDir 'smoothaf.mo'
    $sourceMeta = Join-Path $sourceDir 'ARTIFACT_METADATA.md'
    if (-not (Test-Path -LiteralPath $sourceModule -PathType Leaf)) {
        throw "Source release module not found: $sourceModule"
    }
    if (-not (Test-Path -LiteralPath $sourceMeta -PathType Leaf)) {
        throw "Source release metadata not found: $sourceMeta"
    }

    $metaText = Get-Content -LiteralPath $sourceMeta -Raw
    if ($metaText -match '(?i)(?:^|\b)-?dirty\b') {
        throw "Refusing to promote a dirty build ($sourceTag) to final version $versionTag."
    }

    $buildId = 'unknown'
    $commit = 'unknown'
    $obs = 'unknown'
    $target = 'Canon 600D / 600D.102'
    if ($metaText -match '(?m)^-\s*Build ID:\s*(.+)$') { $buildId = $Matches[1].Trim() }
    if ($metaText -match '(?m)^-\s*Commit:\s*(.+)$') { $commit = $Matches[1].Trim() }
    if ($metaText -match '(?m)^-\s*OBS:\s*(.+)$') { $obs = $Matches[1].Trim() }
    if ($metaText -match '(?m)^-\s*Target:\s*(.+)$') { $target = $Matches[1].Trim() }

    $sourceSha = Get-FileSha256 $sourceModule
    $sourceSize = (Get-Item -LiteralPath $sourceModule).Length

    New-Item -ItemType Directory -Path $versionDir -Force | Out-Null
    $sourceMenu = Join-Path $sourceDir 'smoothaf-menu.html'
    if (Test-Path -LiteralPath $sourceMenu -PathType Leaf) {
        Copy-Item -LiteralPath $sourceMenu -Destination (Join-Path $versionDir 'smoothaf-menu.html')
    } else {
        Write-Warning "Release antiga sem simulador: $sourceTag"
    }
    $destModule = Join-Path $versionDir 'smoothaf.mo'
    Copy-Item -LiteralPath $sourceModule -Destination $destModule
    $destSha = Get-FileSha256 $destModule
    if ($destSha -ne $sourceSha) {
        throw "Promoted version artifact hash mismatch: $destSha != $sourceSha"
    }
    Write-Sha256Manifest -Directory $versionDir -Sha256 $destSha
    Write-ArtifactMetadata -ArtifactPath $destModule -BuildId $buildId -Commit $commit -Target $target -Obs $obs -Size $sourceSize -Sha256 $destSha -Status "Authorized final version $versionTag (promoted from $sourceTag)"

    [IO.File]::WriteAllText((Join-Path $ArtifactsRoot 'VERSION'), "$nextMajor`n", [System.Text.UTF8Encoding]::new($false))
    Invoke-ArtifactsValidation $ArtifactsRoot

    Write-Output "PROMOTED_VERSION=$versionTag"
    Write-Output "PROMOTED_FROM=$sourceTag"
    Write-Output "PROMOTED_PATH=$destModule"
    Write-Output "PROMOTED_SHA256=$destSha"
    Write-Output "NEXT_RELEASE_BASE=v$nextMajor"
}

# Publishing is optional and only runs after a successful local promotion.
function Invoke-GitHubCommand([string[]]$CommandArgs, [string]$Stage) {
    Write-Host "GitHub: $Stage"
    $oldPreference = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'
        $lines = @(& gh @CommandArgs 2>&1)
        $code = $LASTEXITCODE
    } finally { $ErrorActionPreference = $oldPreference }
    $outputText = ($lines | ForEach-Object { "$_" }) -join "`n"
    if ($code -ne 0) { throw "GitHub: $Stage falhou (codigo $code).`n$outputText" }
    return $outputText
}

function Publish-GitHubVersion([string]$VersionTag, [string]$VersionDir) {
    if (-not (Get-Command gh -ErrorAction SilentlyContinue)) {
        throw 'GitHub CLI (gh) nao encontrado. Instale-o e execute gh auth login.'
    }
    $metaPath = Join-Path $VersionDir 'ARTIFACT_METADATA.md'
    $module = Join-Path $VersionDir 'smoothaf.mo'
    $manifest = Join-Path $VersionDir 'SHA256.txt'
    foreach ($file in @($metaPath, $module, $manifest)) {
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Arquivo ausente: $file" }
    }
    $meta = Get-Content -LiteralPath $metaPath -Raw
    if ($meta -match '(?i)(?:^|\b)-?dirty\b') { throw 'Build dirty nao pode ser publicado como versao final.' }
    $shaText = Get-Content -LiteralPath $manifest -Raw
    if ($shaText -notmatch '([0-9a-fA-F]{64})') { throw 'Manifesto SHA256 invalido.' }
    $expectedSha = $Matches[1].ToLowerInvariant()
    if ((Get-FileSha256 $module) -ne $expectedSha) { throw 'O SHA256 do modulo nao corresponde ao manifesto.' }
    if ($meta -notmatch '(?i)SHA-256\s*[:|]\s*`?([0-9a-f]{64})' -or $Matches[1].ToLowerInvariant() -ne $expectedSha) {
        throw 'O SHA256 dos metadados nao corresponde ao modulo.'
    }
    if ($meta -notmatch '(?m)^-\s*Commit:\s*([0-9a-fA-F]{7,40})\s*$') {
        throw 'O commit de origem nao foi encontrado nos metadados.'
    }
    $commit = $Matches[1]
    $repo = (Invoke-GitHubCommand @('repo', 'view', '--json', 'nameWithOwner', '--jq', '.nameWithOwner') 'Identificar repositorio').Trim()
    if ($LASTEXITCODE -ne 0 -or $repo -notmatch '^[^/\s]+/[^/\s]+$') {
        throw "Nao foi possivel identificar o repositorio ou a conta GitHub. $repo"
    }
    $fullCommit = (Invoke-GitHubCommand @('api', "repos/$repo/commits/$commit", '--jq', '.sha') 'Verificar commit').Trim()
    if ($LASTEXITCODE -ne 0 -or $fullCommit -notmatch '^[0-9a-fA-F]{40}$') {
        throw "O commit $commit nao foi encontrado no GitHub. $fullCommit"
    }
    # Refuse an existing tag, even when no release exists for it.
    $existingTag = (& git -C $ProjectRoot ls-remote --tags origin "refs/tags/$VersionTag" 2>&1 | Out-String).Trim()
    if ($LASTEXITCODE -ne 0) { throw "Nao foi possivel verificar a tag remota. $existingTag" }
    if ($existingTag) { throw "A tag $VersionTag ja existe no remoto. Nenhuma release foi criada." }
    $notes = "SmoothAF $VersionTag. Compilacao a partir do commit $fullCommit. Consulte ARTIFACT_METADATA.md e SHA256.txt para detalhes."
    $releaseAssets = @($module, $manifest, $metaPath)
    $menuPath = Join-Path $VersionDir 'smoothaf-menu.html'
    if (Test-Path -LiteralPath $menuPath -PathType Leaf) { $releaseAssets += $menuPath }
    $createArgs = @('release', 'create', $VersionTag) + $releaseAssets + @('--repo', $repo, '--target', $fullCommit, '--title', "SmoothAF $VersionTag", '--notes', $notes)
    try { $result = Invoke-GitHubCommand $createArgs "Publicar $VersionTag"; if ($result) { Write-Host $result } }
    catch { throw "Falha ao publicar $VersionTag. Verifique releases e tags antes de tentar novamente.`n$($_.Exception.Message)" }
    Write-Host "Release $VersionTag publicada em $repo." -ForegroundColor Green
}

function Show-GitHubVersions([string]$ArtifactsRoot) {
    if (-not (Get-Command gh -ErrorAction SilentlyContinue)) {
        Write-Warning 'Instale o GitHub CLI (gh) e execute gh auth login.'
        return
    }
    $root = Join-Path $ArtifactsRoot 'versions'
    if (-not (Test-Path -LiteralPath $root -PathType Container)) {
        Write-Host 'Nenhuma pasta artifacts/versions encontrada.'
        return
    }
    $versions = @(Get-ChildItem -LiteralPath $root -Directory | Where-Object { $_.Name -match '^v[1-9][0-9]*\.0$' } | Sort-Object { [int]($_.Name.Substring(1).Split('.')[0]) })
    if ($versions.Count -eq 0) { Write-Host 'Nenhuma versao final local encontrada.'; return }
    $repo = (Invoke-GitHubCommand @('repo', 'view', '--json', 'nameWithOwner', '--jq', '.nameWithOwner') 'Identificar repositorio').Trim()
    if ($LASTEXITCODE -ne 0 -or $repo -notmatch '^[^/\s]+/[^/\s]+$') {
        Write-Warning "Nao foi possivel identificar o repositorio: $repo"
        return
    }
    # A failed query is unknown, never evidence that a release is missing.
    $releaseJson = Invoke-GitHubCommand @('api', '--paginate', '--slurp', "repos/$repo/releases?per_page=100") 'Consultar releases'
    $releaseStatus = @{}
    try {
        $pages = ConvertFrom-Json -InputObject $releaseJson -ErrorAction Stop
        foreach ($page in $pages) {
            foreach ($release in $page) {
                if ($null -eq $release.tag_name) { throw 'Resposta sem tag_name.' }
                $releaseStatus[$release.tag_name] = if ($release.draft) { 'RASCUNHO' } elseif ($release.prerelease) { 'PRE-RELEASE' } else { 'PUBLICADO' }
            }
        }
    } catch { throw "Nao foi possivel interpretar as releases: $($_.Exception.Message)" }
    Write-Host "`nVersoes locais em $root - GitHub $repo"
    Write-Host 'Git indica se os tres arquivos estao rastreados no repositorio local.'
    $items = @()
    foreach ($dir in $versions) {
        $tracked = $true
        foreach ($name in @('smoothaf.mo', 'SHA256.txt', 'ARTIFACT_METADATA.md')) {
            $file = Join-Path $dir.FullName $name
            if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { $tracked = $false; continue }
            $trackedLines = @(& git -C $ProjectRoot ls-files -- "$file" 2>$null)
            if ($LASTEXITCODE -ne 0 -or $trackedLines.Count -eq 0) { $tracked = $false }
        }
        $status = if ($releaseStatus.ContainsKey($dir.Name)) { $releaseStatus[$dir.Name] } else { 'NAO PUBLICADO' }
        $items += [PSCustomObject]@{ Tag = $dir.Name; Path = $dir.FullName; Status = $status; Tracked = $tracked }
        $gitState = if ($tracked) { 'rastreado' } else { 'nao rastreado/incompleto' }
        Write-Host ("  [{0}] {1} | Git local: {2} | GitHub: {3}" -f $items.Count, $dir.Name, $gitState, $status)
    }
    Write-Host '  [T] Publicar todas as nao publicadas'
    Write-Host '  [0] Voltar'
    $choice = (Read-Host 'Escolha uma versao, T ou 0').Trim()
    if ($choice -eq '0' -or [string]::IsNullOrWhiteSpace($choice)) { return }
    $selected = @()
    if ($choice -match '^(?i:t|todos|todas)$') {
        $selected = @($items | Where-Object { $_.Status -eq 'NAO PUBLICADO' })
    } else {
        $number = 0
        if (-not [int]::TryParse($choice, [ref]$number) -or $number -lt 1 -or $number -gt $items.Count) {
            Write-Warning 'Selecao invalida.'; return
        }
        $item = $items[$number - 1]
        if ($item.Status -ne 'NAO PUBLICADO') { Write-Warning "A versao $($item.Tag) ja possui release ($($item.Status))."; return }
        $selected = @($item)
    }
    if ($selected.Count -eq 0) { Write-Host 'Nenhuma versao pendente para publicar.'; return }
    $names = ($selected | ForEach-Object { $_.Tag }) -join ', '
    if ((Read-Host "Publicar $names em ${repo}? [s/N]").Trim() -notmatch '^(?i:s|sim|y|yes)$') { return }
    foreach ($item in $selected) {
        try { Publish-GitHubVersion -VersionTag $item.Tag -VersionDir $item.Path }
        catch { Write-Warning "Falha em $($item.Tag): $($_.Exception.Message)" }
    }
}

function Publish-ArmVerifyArtifact([string]$SourceModule, [string]$BuildId, [string]$Commit) {
    $sourceFullPath = (Resolve-Path -LiteralPath $SourceModule).Path
    if (-not (Test-Path -LiteralPath $sourceFullPath -PathType Leaf)) {
        throw "ARM build output not found: $SourceModule"
    }
    $sourceBytes = [IO.File]::ReadAllBytes($sourceFullPath)
    $sourceSha = Get-FileSha256 $sourceFullPath
    $sourceSize = $sourceBytes.Length
    New-Item -ItemType Directory -Path $ArmVerifyRoot -Force | Out-Null
    New-Item -ItemType Directory -Path $ArmVerifyArtifactsRoot -Force | Out-Null

    Copy-Item -LiteralPath $sourceFullPath -Destination $ArmVerifyModulePath -Force
    $publishedSha = Get-FileSha256 $ArmVerifyModulePath
    if ($publishedSha -ne $sourceSha) { throw "Published ARM artifact hash mismatch: $publishedSha != $sourceSha" }
    Write-ArtifactMetadata -ArtifactPath $ArmVerifyModulePath -BuildId $BuildId -Commit $Commit -Target 'Canon 600D / 600D.102' -Obs 'ON' -Size $sourceSize -Sha256 $publishedSha -Status 'ARM verification build; physical execution not established; not a public release'
    return @{ Size = $sourceSize; Sha256 = $publishedSha; Path = $ArmVerifyModulePath }
}

function Write-ArtifactMetadata(
    [string]$ArtifactPath,
    [string]$BuildId,
    [string]$Commit,
    [string]$Target,
    [string]$Obs,
    [int]$Size,
    [string]$Sha256,
    [string]$Status
) {
    $metadataPath = Join-Path (Split-Path -Parent $ArtifactPath) 'ARTIFACT_METADATA.md'
    Set-Content -LiteralPath $metadataPath -Encoding utf8 -Value @(
        '# Artifact metadata',
        '',
        "- Build ID: $BuildId",
        "- Commit: $Commit",
        "- Target: $Target",
        "- OBS: $Obs",
        "- Size: $Size",
        "- SHA-256: $Sha256",
        "- Status: $Status"
    )
}

$hasExplicitAction = $Build -or $TestOnly -or $ArmVerify -or $Clean -or $Release -or $PromoteVersion -or $ValidateOnly

if (-not $hasExplicitAction -and -not $NonInteractive) {
    $currentMajor = Get-CurrentMajorVersion $OutputRoot
    $nextMajor = $currentMajor + 1
    $nextReleaseTag = Get-NextReleaseTag -ArtifactsRoot $OutputRoot -Major $currentMajor
    $validScan = Get-ValidPromotableReleases -ArtifactsRoot $OutputRoot -FilterMajor $currentMajor
    $validCount = @($validScan.Valid).Count
    $treeState = if ($Dirty) { 'MODIFICADO (dirty)' } else { 'limpo' }
    $baseLabel = if ($currentMajor -eq 0) { 'v0 (pré-v1.0)' } else { "v$currentMajor.0" }

    Write-Host ''
    Write-Host '============================================================' -ForegroundColor Cyan
    Write-Host '  SmoothAF — Gerenciador Interativo de Builds e Versões' -ForegroundColor Cyan
    Write-Host '============================================================' -ForegroundColor Cyan
    Write-Host "  Versão base atual : $baseLabel (próxima versão final: v$nextMajor.0)"
    Write-Host "  Próximo release   : $nextReleaseTag"
    Write-Host "  Releases válidos  : $validCount disponível(is) para promoção"
    Write-Host "  Commit atual      : $ShortCommit ($treeState)"
    Write-Host '------------------------------------------------------------'
    Write-Host "  [1] Gerar novo Release sequencial (OBS OFF) -> $nextReleaseTag"
    Write-Host "  [2] Gerar novo Release ARM Verify (OBS ON)  -> $nextReleaseTag"
    Write-Host '  [3] Rodar apenas Testes (-TestOnly)'
    Write-Host "  [4] Promover um Release para Versão Final   -> v$nextMajor.0"
    Write-Host '  [5] Validar pasta artifacts/ (validate_artifacts.py)'
    Write-Host '  [6] Verificar e publicar versoes no GitHub'
    Write-Host '  [7] Gerar simulador HTML do menu (sem compilar)'
    Write-Host '  [0] Sair'
    Write-Host '============================================================' -ForegroundColor Cyan
    $menuRaw = Read-Host 'Escolha uma opção [1]'
    if ($null -eq $menuRaw) {
        Write-Host 'Nenhuma opção informada. Saindo.' -ForegroundColor Yellow
        exit 0
    }
    $menuChoice = $menuRaw.Trim()
    if ([string]::IsNullOrWhiteSpace($menuChoice)) { $menuChoice = '1' }

    switch ($menuChoice) {
        '1' { $Build = $true }
        '2' { $ArmVerify = $true }
        '3' { $TestOnly = $true }
        '4' { $PromoteVersion = $true }
        '5' { $ValidateOnly = $true }
        '6' { Show-GitHubVersions -ArtifactsRoot $OutputRoot; if (-not [Console]::IsInputRedirected) { [void](Read-Host 'Pressione Enter para fechar') }; exit 0 }
        '7' {
            Require-Command 'python'
            $menuDir = Join-Path $OutputRoot 'reports\menu-preview'
            New-Item -ItemType Directory -Path $menuDir -Force | Out-Null
            $menuName = 'smoothaf-menu-{0}{1}-{2}-{3}.html' -f $ShortCommit, $BuildSuffix, (Get-Date -Format 'yyyyMMdd-HHmmss'), ([guid]::NewGuid().ToString('N').Substring(0, 8))
            $menuPath = Join-Path $menuDir $menuName
            & python -B (Join-Path $ProjectRoot 'tools\generate_menu.py') $menuPath
            if ($LASTEXITCODE -ne 0) { throw "Falha ao gerar HTML do menu (codigo $LASTEXITCODE)." }
            Invoke-ArtifactsValidation $OutputRoot
            Write-Host "Simulador HTML criado: $menuPath" -ForegroundColor Green
            Write-Host "Fonte: $ShortCommit$BuildSuffix. Abra o arquivo no navegador."
            if (-not [Console]::IsInputRedirected) { [void](Read-Host 'Pressione Enter para fechar') }
            exit 0
        }
        '0' { Write-Host 'Saindo.'; exit 0 }
        'q' { Write-Host 'Saindo.'; exit 0 }
        default { throw "Opção inválida: '$menuChoice'." }
    }
}

if ($ValidateOnly) {
    Invoke-ArtifactsValidation $OutputRoot
    exit 0
}

if ($PromoteVersion) {
    $selectedFromRelease = $FromRelease
    if ([string]::IsNullOrWhiteSpace($selectedFromRelease) -and -not $NonInteractive) {
        $selectedFromRelease = Select-InteractivePromotion -RequestedMajor $TargetMajor -ArtifactsRoot $OutputRoot
        if ([string]::IsNullOrWhiteSpace($selectedFromRelease)) {
            exit 0
        }
    }
    $promotedMajor = if ($TargetMajor -ge 0) { $TargetMajor } else { (Get-CurrentMajorVersion $OutputRoot) + 1 }
    $promotedTag = "v$promotedMajor.0"
    Invoke-PromoteVersion -FromReleaseTag $selectedFromRelease -RequestedMajor $TargetMajor -ArtifactsRoot $OutputRoot
    if (-not $NonInteractive) {
        $answer = (Read-Host "Publicar $promotedTag como GitHub Release agora? [s/N]").Trim()
        if ($answer -match '^(?i:s|sim|y|yes)$') {
            try {
                Publish-GitHubVersion -VersionTag $promotedTag -VersionDir (Join-Path $OutputRoot (Join-Path 'versions' $promotedTag))
            } catch {
                Write-Warning "Versao local criada, mas publicacao no GitHub falhou: $_"
                Write-Warning "Confira releases e tags existentes no GitHub antes de tentar novamente."
            }
        }
    }
    exit 0
}

if ([string]::IsNullOrWhiteSpace($ArmVerifyDestination)) {
    Invoke-ArtifactsValidation $OutputRoot
}
Require-Command 'docker'
& docker info --format '{{.ServerVersion}}' *> $null
if ($LASTEXITCODE -ne 0) { throw 'Docker Desktop is not running.' }

Run-Docker @('build', '-t', $Image, '-f', $Dockerfile, $ProjectRoot)

if ($TestOnly) {
    $mount = "type=bind,source=$ProjectRoot,target=/src"
    Run-Docker @('run', '--rm', '--mount', $mount, '--workdir', '/tmp', $Image, 'sh', '-c', 'gcc -std=c99 -Wall -Wextra -Werror -O2 -o /tmp/test_smoothaf_presets /src/tests/test_smoothaf_presets.c && /tmp/test_smoothaf_presets && gcc -std=c99 -Wall -Wextra -Werror -O2 -o /tmp/test_smoothaf_authorization /src/tests/test_smoothaf_authorization.c && /tmp/test_smoothaf_authorization && gcc -std=c99 -Wall -Wextra -Werror -O2 -o /tmp/test_smoothaf_start_af_presentation /src/tests/test_smoothaf_start_af_presentation.c && /tmp/test_smoothaf_start_af_presentation && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_runtime /src/tests/test_smoothaf_runtime.c && /tmp/test_smoothaf_runtime && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_d1 /src/tests/test_smoothaf_d1.c && /tmp/test_smoothaf_d1 && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_production_seams /src/tests/test_smoothaf_production_seams.c && /tmp/test_smoothaf_production_seams && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_core /src/tests/test_smoothaf_core.c && /tmp/test_smoothaf_core && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_algorithm /src/tests/test_smoothaf_algorithm.c && /tmp/test_smoothaf_algorithm && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_monitor /src/tests/test_smoothaf_monitor.c && /tmp/test_smoothaf_monitor && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_episode /src/tests/test_smoothaf_episode.c && /tmp/test_smoothaf_episode && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/test_smoothaf_diagnostics /src/tests/test_smoothaf_diagnostics.c && /tmp/test_smoothaf_diagnostics && gcc -std=c99 -Wall -Wextra -Werror -O2 -o /tmp/test_smoothaf_overlay /src/tests/test_smoothaf_overlay.c && /tmp/test_smoothaf_overlay && gcc -std=c99 -Wall -Wextra -Werror -O2 -I/src/src -o /tmp/test_smoothaf_observability /src/tests/test_smoothaf_observability.c /src/src/smoothaf_observability.c && /tmp/test_smoothaf_observability && gcc -std=c99 -Wall -Wextra -Werror -O2 -I/src/src -o /tmp/test_smoothaf_observability_wire /src/tests/test_smoothaf_observability_wire.c /src/src/smoothaf_observability.c && python3 -B /src/tests/check_smoothaf_observability_wire.py /tmp/test_smoothaf_observability_wire && gcc -std=c99 -Wall -Wextra -Werror -O2 -I/src/src -o /tmp/test_smoothaf_observability_identity /src/tests/test_smoothaf_observability_identity.c /src/src/smoothaf_observability.c && /tmp/test_smoothaf_observability_identity && gcc -std=c99 -Wall -Wextra -O2 -pthread -DSMOOTHAF_HOST_TEST -I/src/src -o /tmp/test_smoothaf_logger /src/tests/test_smoothaf_logger.c /src/src/smoothaf_logger.c /src/src/smoothaf_logger_fio.c && /tmp/test_smoothaf_logger && gcc -std=c99 -Wall -Wextra -Werror -O2 -DSMOOTHAF_HOST_TEST -I/src/src -o /tmp/test_smoothaf_logger_tsv /src/tests/test_smoothaf_logger_tsv.c /src/src/smoothaf_logger.c /src/src/smoothaf_logger_fio.c && /tmp/test_smoothaf_logger_tsv > /tmp/smoothaf_c_tsv.log && python3 -B /src/tests/check_smoothaf_logger_tsv.py /tmp/smoothaf_c_tsv.log && gcc -std=c99 -Wall -Wextra -O2 -I/src/src -o /tmp/test_smoothaf_fio_layout /src/tests/test_smoothaf_fio_layout.c && /tmp/test_smoothaf_fio_layout && gcc -std=c99 -Wall -Wextra -O2 -o /tmp/benchmark_smoothaf /src/tests/benchmark_smoothaf.c && /tmp/benchmark_smoothaf && python3 -B /src/tests/test_tracking_task.py && python3 -B /src/tests/test_smoothaf_menu_regression.py && python3 -B /src/tests/test_smoothaf_loader_contract.py && python3 -B /src/tests/test_smoothaf_log_fixtures.py && python3 -B /src/tests/test_smoothaf_b1.py && python3 -B /src/tests/test_smoothaf_b2a.py --out /src/tests/fixtures/SMTH001.b2a.out && python3 -B /src/tests/test_smoothaf_d1.py && python3 -B -m unittest discover -s /src/tests -p test_*.py')
    exit 0
}

if ($ArmVerify) {
    if ([string]::IsNullOrWhiteSpace($LegacyRoot)) { throw 'Set -LegacyRoot to a compatible Magic Lantern Legacy Lua Fix tree.' }
    if ([string]::IsNullOrWhiteSpace($SymbolSource)) { throw 'Set -SymbolSource to the private 600D_102.SYM file.' }
    if (-not (Test-Path -LiteralPath $LegacyRoot -PathType Container)) { throw "Legacy tree not found: $LegacyRoot" }
    if (-not (Test-Path -LiteralPath $SymbolSource -PathType Leaf)) { throw "Symbol table not found: $SymbolSource" }

    $stage = Join-Path ([IO.Path]::GetTempPath()) ('smoothaf-arm-verify-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $stage | Out-Null
    try {
        $legacyStage = Join-Path $stage 'legacy'
        Copy-Item -LiteralPath $LegacyRoot -Destination $legacyStage -Recurse -Force
        $integration = Join-Path $legacyStage 'modules\smoothaf'
        New-Item -ItemType Directory -Path $integration -Force | Out-Null
        $sourceFiles = @(
            'smoothaf.c', 'smoothaf_core.h', 'smoothaf_algorithm.h', 'smoothaf_controller.h', 'smoothaf_direction.h',
            'smoothaf_recovery.h', 'smoothaf_af_lifecycle.h', 'smoothaf_build_id.h', 'smoothaf_logger.h', 'smoothaf_logger.c',
            'smoothaf_observability.h', 'smoothaf_observability.c', 'smoothaf_logger_fio.h',
            'smoothaf_logger_fio.c', 'smoothaf_menu_toggle.h', 'smoothaf_task_lifecycle.h',
            'smoothaf_d1.h', 'smoothaf_stage.h', 'smoothaf_measurement.h', 'smoothaf_measure_task.h',
            'smoothaf_start_af_presentation.h', 'smoothaf_overlay.h', 'smoothaf_presets.h',
            'smoothaf_diagnostics.h', 'smoothaf_monitor.h', 'smoothaf_episode.h', 'smoothaf_authorization.h'
        )
        foreach ($sourceFile in $sourceFiles) {
            Copy-Item (Join-Path $ProjectRoot ("src\$sourceFile")) $integration -Force
        }
        Copy-Item (Join-Path $ProjectRoot 'integration\Makefile') $integration -Force
        Copy-Item (Join-Path $ProjectRoot 'integration\README.rst') $integration -Force
        Copy-Item (Join-Path $ProjectRoot 'docker\generate-strings.py') $integration -Force
        Copy-Item (Join-Path $ProjectRoot 'docker\checkdep_py3.py') (Join-Path $legacyStage 'modules') -Force
        $buildId = "${ShortCommit}${BuildSuffix}-600D.102-obs-on"
        Set-Content -LiteralPath (Join-Path $integration 'smoothaf_build_id.h') -Value @(
            '#ifndef SMOOTHAF_BUILD_ID_H', '#define SMOOTHAF_BUILD_ID_H',
            "#define SMOOTHAF_BUILD_ID `"$buildId`"",
            '#define SMOOTHAF_BUILD_CONFIG "600D.102"',
            'static inline const char *smoothaf_build_id_value(void)', '{',
            '    return SMOOTHAF_BUILD_ID;', '}', '#endif'
        ) -Encoding ascii
        Copy-Item -LiteralPath $SymbolSource -Destination (Join-Path $legacyStage 'platform\600D.102\magiclantern.sym') -Force
        $mount = "type=bind,source=$stage,target=/src"
        Run-Docker @('run', '--rm', '--mount', $mount, '--workdir', '/src/legacy/modules/smoothaf', $Image, 'sh', '-c', 'make clean all PYTHON=python3 V=1 CFLAG_USER=-DSMOOTHAF_OBSERVABILITY_ENABLED=1')
        $built = Join-Path $integration 'smoothaf.mo'
        if (-not (Test-Path -LiteralPath $built -PathType Leaf)) { throw 'ARM verification completed without producing smoothaf.mo.' }
        if ([string]::IsNullOrWhiteSpace($ArmVerifyDestination)) {
            $published = Publish-SequentialRelease -SourceModule $built -BuildId $buildId -Commit $ShortCommit -Obs 'ON' -Status 'ARM verification release (OBS ON); physical execution not established' -ArtifactsRoot $OutputRoot
            Invoke-ArtifactsValidation $OutputRoot
            Write-Output "ARM_VERIFY_RELEASE_TAG=$($published.Tag)"
            Write-Output "ARM_VERIFY_SIZE=$($published.Size)"
            Write-Output "ARM_VERIFY_SHA256=$($published.Sha256)"
            Write-Output "ARM_VERIFY_BUILD_ID=$buildId"
            Write-Output "ARM_VERIFY_PATH=$($published.Path)"
            Write-Output "ARM_VERIFY_ARTIFACTS_ROOT=$OutputRoot"
        } else {
            $published = Publish-ArmVerifyArtifact -SourceModule $built -BuildId $buildId -Commit $ShortCommit
            Write-Output "ARM_VERIFY_SIZE=$($published.Size)"
            Write-Output "ARM_VERIFY_SHA256=$($published.Sha256)"
            Write-Output "ARM_VERIFY_BUILD_ID=$buildId"
            Write-Output "ARM_VERIFY_PATH=$($published.Path)"
            Write-Output "ARM_VERIFY_ARTIFACTS_ROOT=$ArmVerifyArtifactsRoot"
        }
        Write-Output 'ARM_VERIFY=PASS'
    }
    finally {
        if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
    }
    exit 0
}

if ([string]::IsNullOrWhiteSpace($LegacyRoot)) { throw 'Set -LegacyRoot to a compatible Magic Lantern Legacy Lua Fix tree.' }
if ([string]::IsNullOrWhiteSpace($SymbolSource)) { throw 'Set -SymbolSource to the private 600D_102.SYM file.' }
if (-not (Test-Path -LiteralPath $LegacyRoot -PathType Container)) { throw "Legacy tree not found: $LegacyRoot" }
if (-not (Test-Path -LiteralPath $SymbolSource -PathType Leaf)) { throw "Symbol table not found: $SymbolSource" }

if ($Clean -and (Test-Path -LiteralPath $OutputRoot)) {
    Get-ChildItem -LiteralPath $OutputRoot -Filter '*.tmp' -File -ErrorAction SilentlyContinue | Remove-Item -Force
}

$stage = Join-Path ([IO.Path]::GetTempPath()) ('smoothaf-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    $legacyStage = Join-Path $stage 'legacy'
    Copy-Item -LiteralPath $LegacyRoot -Destination $legacyStage -Recurse -Force

    $integration = Join-Path $legacyStage 'modules\smoothaf'
    New-Item -ItemType Directory -Path $integration -Force | Out-Null
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf.c') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_core.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_algorithm.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_controller.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_direction.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_recovery.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_af_lifecycle.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_build_id.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_logger.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_logger.c') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_observability.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_observability.c') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_logger_fio.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_logger_fio.c') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_menu_toggle.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_task_lifecycle.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_d1.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_stage.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_measurement.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_measure_task.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_authorization.h') $integration -Force
    $commit = $ShortCommit
    $buildId = "${commit}${BuildSuffix}-600D.102"
    Set-Content -LiteralPath (Join-Path $integration 'smoothaf_build_id.h') -Value @("#ifndef SMOOTHAF_BUILD_ID_H", "#define SMOOTHAF_BUILD_ID_H", "#define SMOOTHAF_BUILD_ID `"$buildId`"", "#define SMOOTHAF_BUILD_CONFIG `"600D.102`"", "static inline const char *smoothaf_build_id_value(void)", "{", "    return SMOOTHAF_BUILD_ID;", "}", "#endif") -Encoding ascii
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_start_af_presentation.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_overlay.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_diagnostics.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_monitor.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_episode.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'src\smoothaf_authorization.h') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'integration\Makefile') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'integration\README.rst') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'docker\generate-strings.py') $integration -Force
    Copy-Item (Join-Path $ProjectRoot 'docker\checkdep_py3.py') (Join-Path $legacyStage 'modules') -Force

    $symbolTarget = Join-Path $legacyStage 'platform\600D.102\magiclantern.sym'
    $symbolDir = Split-Path -Parent $symbolTarget
    if (-not (Test-Path -LiteralPath $symbolDir -PathType Container)) { throw "Legacy symbol directory not found: $symbolDir" }
    Copy-Item -LiteralPath $SymbolSource -Destination $symbolTarget -Force

    $mount = "type=bind,source=$stage,target=/src"
    Run-Docker @('run', '--rm', '--mount', $mount, '--workdir', '/src/legacy/modules/smoothaf', $Image, 'sh', '-c', 'make clean all PYTHON=python3 V=1')

    $built = Join-Path $integration 'smoothaf.mo'
    if (-not (Test-Path -LiteralPath $built -PathType Leaf)) { throw 'Legacy build completed without producing smoothaf.mo.' }
    $published = Publish-SequentialRelease -SourceModule $built -BuildId $buildId -Commit $ShortCommit -Obs 'OFF' -Status 'Sequential release build; physical execution not established; not a final version' -ArtifactsRoot $OutputRoot
    $size = $published.Size
    $sha = $published.Sha256
    Write-Output "RELEASE_TAG=$($published.Tag)"
    Write-Output "RELEASE_PATH=$($published.Path)"
    Write-Output "SIZE=$size"
    Write-Output "SHA256=$sha"
    Write-Output "BUILD_ID=$buildId"
    $elf = Join-Path $integration 'smoothaf.elf'
    if (Test-Path -LiteralPath $elf -PathType Leaf) {
        $fileInfo = & docker @('run', '--rm', '--mount', $mount, $Image, 'sh', '-c', 'file /src/legacy/modules/smoothaf/smoothaf.elf')
        Write-Output "ELF=$fileInfo"
        $undefined = & docker @('run', '--rm', '--mount', $mount, $Image, 'sh', '-c', 'arm-none-eabi-nm -u /src/legacy/modules/smoothaf/smoothaf.elf')
        Write-Output 'UNDEFINED_SYMBOLS_BEGIN'
        $undefined | Write-Output
        Write-Output 'UNDEFINED_SYMBOLS_END'
    } else {
        Write-Output 'ELF=NOT_EMITTED_BY_LEGACY_BUILD'
        Write-Output 'UNDEFINED_SYMBOLS=NOT_AVAILABLE'
    }
    $strings = & docker @('run', '--rm', '--mount', $mount, $Image, 'sh', '-c', "strings -a /src/legacy/modules/smoothaf/smoothaf.mo | grep -F '$buildId'")
    if ($LASTEXITCODE -ne 0 -or -not ($strings -match [regex]::Escape($buildId))) { throw 'Final module does not contain the expected Build ID.' }
    $depPath = Join-Path $integration 'smoothaf.dep'
    if (-not (Test-Path -LiteralPath $depPath -PathType Leaf)) {
        throw "ARM build completed without producing smoothaf.dep."
    }
    $depCount = @(
        Get-Content -LiteralPath $depPath |
            Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
    ).Count
    Write-Output "DEP=$depCount"

    Invoke-ArtifactsValidation
}
finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
}

} catch {
    Write-Host "`nERRO: $($_.Exception.Message)" -ForegroundColor Red
    if ($_.InvocationInfo -and $_.InvocationInfo.PositionMessage) {
        Write-Host $_.InvocationInfo.PositionMessage -ForegroundColor DarkYellow
    }
    if ($script:SmoothAfLogPath) { Write-Host "Log: $script:SmoothAfLogPath" }
    if ($script:SmoothAfInteractive -and -not [Console]::IsInputRedirected) {
        [void](Read-Host 'Pressione Enter para fechar')
    }
    exit 1
} finally {
    if ($script:SmoothAfTranscriptStarted) { Stop-Transcript | Out-Null }
}
