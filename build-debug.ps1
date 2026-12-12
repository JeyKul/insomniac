$ErrorActionPreference = "Stop"

$projectRoot = $PSScriptRoot
$requiredGradleVersion = "8.9"
$gradleHome = $env:GRADLE_USER_HOME
if ([string]::IsNullOrWhiteSpace($gradleHome)) {
    $gradleHome = Join-Path $HOME ".gradle"
}

function Test-GradleVersion([string]$Executable, [string]$Version) {
    try {
        $output = & $Executable --version 2>&1 | Out-String
        return $output -match "Gradle\s+$([regex]::Escape($Version))"
    } catch {
        return $false
    }
}

$gradleExe = $null
$pathGradle = Get-Command "gradle" -CommandType Application -ErrorAction SilentlyContinue
if ($null -ne $pathGradle) {
    $pathGradleExe = $pathGradle.Path
    if ([string]::IsNullOrWhiteSpace($pathGradleExe)) { $pathGradleExe = $pathGradle.Source }
    if (-not [string]::IsNullOrWhiteSpace($pathGradleExe) -and
        (Test-GradleVersion $pathGradleExe $requiredGradleVersion)) {
        $gradleExe = $pathGradleExe
    }
}

# Reuse an existing Gradle 8.9 distribution when possible.
$distributionRoot = Join-Path $gradleHome "manual-dists"
$distributionDirectory = Join-Path $distributionRoot "gradle-$requiredGradleVersion"
$manualDistribution = Join-Path $distributionDirectory "bin\gradle.bat"
if ($null -eq $gradleExe -and (Test-Path -LiteralPath $manualDistribution -PathType Leaf)) {
    $gradleExe = $manualDistribution
}

$wrapperCache = Join-Path $gradleHome "wrapper\dists\gradle-$requiredGradleVersion-bin"
if ($null -eq $gradleExe -and (Test-Path -LiteralPath $wrapperCache -PathType Container)) {
    $cached = Get-ChildItem -LiteralPath $wrapperCache -Filter "gradle.bat" -File -Recurse -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match "\\gradle-$requiredGradleVersion\\bin\\gradle\.bat$" } |
        Select-Object -First 1
    if ($null -ne $cached) { $gradleExe = $cached.FullName }
}

# This source archive omits binary wrapper files. Download the pinned Gradle
# distribution to the user's Gradle cache instead of assuming a sibling project
# contains gradlew.bat and gradle-wrapper.jar.
if ($null -eq $gradleExe) {
    $archive = Join-Path $distributionRoot "gradle-$requiredGradleVersion-bin.zip"
    New-Item -ItemType Directory -Force -Path $distributionRoot | Out-Null

    if (-not (Test-Path -LiteralPath $archive -PathType Leaf)) {
        Write-Host "Downloading Gradle $requiredGradleVersion..."
        try {
            [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
            Invoke-WebRequest -Uri "https://services.gradle.org/distributions/gradle-$requiredGradleVersion-bin.zip" `
                -OutFile $archive -UseBasicParsing
        } catch {
            Remove-Item -LiteralPath $archive -Force -ErrorAction SilentlyContinue
            throw "Could not download Gradle $requiredGradleVersion. Check the connection or install Gradle $requiredGradleVersion and add it to PATH. Details: $($_.Exception.Message)"
        }
    }

    Write-Host "Extracting Gradle $requiredGradleVersion..."
    Expand-Archive -LiteralPath $archive -DestinationPath $distributionRoot -Force
    if (-not (Test-Path -LiteralPath $manualDistribution -PathType Leaf)) {
        throw "The Gradle distribution was extracted, but gradle.bat was not found at: $manualDistribution"
    }
    $gradleExe = $manualDistribution
}

if (-not (Test-GradleVersion $gradleExe $requiredGradleVersion)) {
    throw "The selected Gradle executable is not version ${requiredGradleVersion}: $gradleExe"
}

# Resolve the Android SDK without requiring the user to carry a machine-specific
# local.properties file in the source archive.
$localProperties = Join-Path $projectRoot "local.properties"
$existingLocalLines = @()
$localSdkDirectory = $null
if (Test-Path -LiteralPath $localProperties -PathType Leaf) {
    $existingLocalLines = @(Get-Content -LiteralPath $localProperties)
    $sdkLine = $existingLocalLines | Where-Object { $_ -match '^\s*sdk\.dir\s*=' } | Select-Object -First 1
    if ($sdkLine) {
        $localSdkDirectory = ($sdkLine -replace '^\s*sdk\.dir\s*=\s*', '').Trim().Trim('"')
        $localSdkDirectory = $localSdkDirectory.Replace('\\', '\').Replace('\:', ':').Replace('\ ', ' ')
    }
}

$sdkDirectory = $null
if (-not [string]::IsNullOrWhiteSpace($localSdkDirectory) -and
    (Test-Path -LiteralPath $localSdkDirectory -PathType Container)) {
    $sdkDirectory = $localSdkDirectory
}
if ([string]::IsNullOrWhiteSpace($sdkDirectory)) {
    foreach ($candidate in @($env:ANDROID_SDK_ROOT, $env:ANDROID_HOME)) {
        if (-not [string]::IsNullOrWhiteSpace($candidate) -and
            (Test-Path -LiteralPath $candidate -PathType Container)) {
            $sdkDirectory = $candidate
            break
        }
    }
}
if ([string]::IsNullOrWhiteSpace($sdkDirectory) -and $env:LOCALAPPDATA) {
    $defaultSdk = Join-Path $env:LOCALAPPDATA "Android\Sdk"
    if (Test-Path -LiteralPath $defaultSdk -PathType Container) { $sdkDirectory = $defaultSdk }
}
if ([string]::IsNullOrWhiteSpace($sdkDirectory)) {
    throw "Android SDK not found. Set ANDROID_SDK_ROOT (or ANDROID_HOME), install it in the standard LocalAppData\Android\Sdk folder, or set sdk.dir in local.properties."
}
$env:ANDROID_SDK_ROOT = $sdkDirectory
$env:ANDROID_HOME = $sdkDirectory
if ([string]::IsNullOrWhiteSpace($localSdkDirectory) -or
    -not (Test-Path -LiteralPath $localSdkDirectory -PathType Container)) {
    $retainedLines = @($existingLocalLines | Where-Object { $_ -notmatch '^\s*sdk\.dir\s*=' })
    $retainedLines += "sdk.dir=$($sdkDirectory.Replace('\', '/'))"
    $utf8NoBom = New-Object -TypeName System.Text.UTF8Encoding -ArgumentList @($false)
    [System.IO.File]::WriteAllLines($localProperties, [string[]]$retainedLines, $utf8NoBom)
}

Write-Host "Building Insomniac 0.9.0 (Debug)..."
Write-Host "Gradle: $gradleExe"
Write-Host "Android SDK: $sdkDirectory"
if ($env:JAVA_HOME) { Write-Host "JAVA_HOME: $env:JAVA_HOME" }

Push-Location $projectRoot
try {
    & $gradleExe --no-daemon :app:assembleDebug
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} finally {
    Pop-Location
}

Write-Host ""
Write-Host "BUILD SUCCESSFUL"
Write-Host "APK: $projectRoot\app\build\outputs\apk\debug\app-debug.apk"
