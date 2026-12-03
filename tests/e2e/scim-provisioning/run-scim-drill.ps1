param(
    [string]$BaseUrl = "http://127.0.0.1:5555",
    [string]$ClientId = "scim-drill-client",
    [string]$ClientSecret = "scim-drill-secret-2026"
)

$ErrorActionPreference = "Stop"

function Assert-Eq($Actual, $Expected, $Message) {
    if ($Actual -ne $Expected) {
        throw "ASSERTION FAILED: $Message (expected '$Expected', got '$Actual')"
    }
}

function Invoke-ScimRequest {
    param(
        [string]$Method,
        [string]$Url,
        [string]$Token = "",
        [object]$Body = $null
    )
    $headers = @{ "Accept" = "application/scim+json" }
    if ($Token) {
        $headers["Authorization"] = "Bearer $Token"
    }
    $params = @{
        Method = $Method
        Uri = $Url
        Headers = $headers
        UseBasicParsing = $true
    }
    if ($null -ne $Body) {
        $params["ContentType"] = "application/scim+json"
        $params["Body"] = ($Body | ConvertTo-Json -Depth 10 -Compress)
    }
    $status = 0
    $content = ""
    try {
        $resp = Invoke-WebRequest @params
        $status = [int]$resp.StatusCode
        if ($resp.Content -is [byte[]]) {
            $content = [Text.Encoding]::UTF8.GetString($resp.Content)
        } else {
            $content = [string]$resp.Content
        }
    } catch {
        $webResp = $_.Exception.Response
        if ($null -eq $webResp) { throw }
        $status = [int]$webResp.StatusCode
        $stream = $webResp.GetResponseStream()
        if ($null -ne $stream) {
            $reader = New-Object System.IO.StreamReader($stream)
            $content = $reader.ReadToEnd()
        }
    }
    $json = $null
    if ($content -and $content.Trim().StartsWith("{")) {
        $json = $content | ConvertFrom-Json
    }
    return [PSCustomObject]@{
        Status = $status
        Body = $json
        Raw = $content
    }
}

Write-Host "=== SCIM 2.0 Joiner-Mover-Leaver Drill ($BaseUrl) ==="

# 1. Discovery endpoints (public)
$spc = Invoke-ScimRequest -Method GET -Url "$BaseUrl/scim/v2/ServiceProviderConfig"
Assert-Eq $spc.Status 200 "ServiceProviderConfig status"
Assert-Eq $spc.Body.patch.supported $true "ServiceProviderConfig patch.supported"
Assert-Eq $spc.Body.filter.supported $true "ServiceProviderConfig filter.supported"

$rt = Invoke-ScimRequest -Method GET -Url "$BaseUrl/scim/v2/ResourceTypes"
Assert-Eq $rt.Status 200 "ResourceTypes status"
Assert-Eq $rt.Body.totalResults 2 "ResourceTypes totalResults"

$schemas = Invoke-ScimRequest -Method GET -Url "$BaseUrl/scim/v2/Schemas"
Assert-Eq $schemas.Status 200 "Schemas status"
Write-Host "[PASS] 1. Discovery endpoints"

# 2. Unauthenticated request blocked with 401
$unauth = Invoke-ScimRequest -Method GET -Url "$BaseUrl/scim/v2/Users"
Assert-Eq $unauth.Status 401 "Unauthenticated /scim/v2/Users must return 401"
Write-Host "[PASS] 2. AuthN gate (401 without Bearer token)"

# 3. Acquire client_credentials tokens (read-only vs read+write)
$pair = [Convert]::ToBase64String([Text.Encoding]::ASCII.GetBytes("${ClientId}:${ClientSecret}"))
$readTokenResp = Invoke-RestMethod -Method Post -Uri "$BaseUrl/oauth2/token" `
    -Headers @{ Authorization = "Basic $pair" } `
    -ContentType "application/x-www-form-urlencoded" `
    -Body "grant_type=client_credentials&scope=scim:read"
$readToken = $readTokenResp.access_token
if (-not $readToken) { throw "Failed to acquire scim:read token" }

$rwTokenResp = Invoke-RestMethod -Method Post -Uri "$BaseUrl/oauth2/token" `
    -Headers @{ Authorization = "Basic $pair" } `
    -ContentType "application/x-www-form-urlencoded" `
    -Body "grant_type=client_credentials&scope=scim:read%20scim:write"
$rwToken = $rwTokenResp.access_token
if (-not $rwToken) { throw "Failed to acquire scim:read scim:write token" }

# Read-only token must get 403 on write
$forbid = Invoke-ScimRequest -Method POST -Url "$BaseUrl/scim/v2/Users" -Token $readToken -Body @{
    userName = "blocked@contoso.com"
}
Assert-Eq $forbid.Status 403 "scim:read token must be rejected with 403 on POST /Users"
Write-Host "[PASS] 3. Resource-scope gate (scim:read -> 403 on write, scim:write -> allowed)"

# 4. Joiner: create user
$suffix = [Guid]::NewGuid().ToString("N").Substring(0, 8)
$extId = "entra-oid-$suffix"
$userName = "alice.$suffix@contoso.com"
$createUser = Invoke-ScimRequest -Method POST -Url "$BaseUrl/scim/v2/Users" -Token $rwToken -Body @{
    schemas = @("urn:ietf:params:scim:schemas:core:2.0:User")
    externalId = $extId
    userName = $userName
    displayName = "Alice Joiner"
    active = $true
    emails = @(@{ value = $userName; type = "work"; primary = $true })
}
Assert-Eq $createUser.Status 201 "Create user status"
$userId = $createUser.Body.id
if (-not $userId) { throw "Created user missing id" }

# Uniqueness conflict -> 409
$dupUser = Invoke-ScimRequest -Method POST -Url "$BaseUrl/scim/v2/Users" -Token $rwToken -Body @{
    userName = $userName
    externalId = "other-$suffix"
}
Assert-Eq $dupUser.Status 409 "Duplicate userName must return 409"

# Filter query by externalId
$filterEnc = [Uri]::EscapeDataString("externalId eq `"$extId`"")
$listRes = Invoke-ScimRequest -Method GET -Url "$BaseUrl/scim/v2/Users?filter=$filterEnc" -Token $readToken
Assert-Eq $listRes.Status 200 "Filter users status"
Assert-Eq $listRes.Body.totalResults 1 "Filter users totalResults"
Assert-Eq $listRes.Body.Resources[0].id $userId "Filtered user id match"
Write-Host "[PASS] 4. Joiner (POST 201, 409 uniqueness, filter lookup)"

# 5. Group provisioning & membership
$groupName = "Engineering-$suffix"
$createGroup = Invoke-ScimRequest -Method POST -Url "$BaseUrl/scim/v2/Groups" -Token $rwToken -Body @{
    schemas = @("urn:ietf:params:scim:schemas:core:2.0:Group")
    displayName = $groupName
    externalId = "grp-$suffix"
}
Assert-Eq $createGroup.Status 201 "Create group status"
$groupId = $createGroup.Body.id

$addMember = Invoke-ScimRequest -Method PATCH -Url "$BaseUrl/scim/v2/Groups/$groupId" -Token $rwToken -Body @{
    schemas = @("urn:ietf:params:scim:api:messages:2.0:PatchOp")
    Operations = @(
        @{ op = "Add"; path = "members"; value = @(@{ value = $userId }) }
    )
}
Assert-Eq $addMember.Status 200 "Add member PATCH status"
Assert-Eq $addMember.Body.members.Count 1 "Group member count after Add"

$getUser = Invoke-ScimRequest -Method GET -Url "$BaseUrl/scim/v2/Users/$userId" -Token $readToken
Assert-Eq $getUser.Status 200 "Get user status"
Assert-Eq $getUser.Body.groups.Count 1 "User groups back-reference"
Write-Host "[PASS] 5. Group creation + member add + User.groups back-reference"

# 6. Mover: Entra capitalized Replace + Okta member removal
$mover = Invoke-ScimRequest -Method PATCH -Url "$BaseUrl/scim/v2/Users/$userId" -Token $rwToken -Body @{
    schemas = @("urn:ietf:params:scim:api:messages:2.0:PatchOp")
    Operations = @(
        @{ op = "Replace"; path = "displayName"; value = "Alice Mover" },
        @{ op = "Replace"; path = 'emails[type eq "work"].value'; value = "alice.moved.$suffix@contoso.com" }
    )
}
Assert-Eq $mover.Status 200 "Mover PATCH status"
Assert-Eq $mover.Body.displayName "Alice Mover" "Mover displayName updated"

$rmMember = Invoke-ScimRequest -Method PATCH -Url "$BaseUrl/scim/v2/Groups/$groupId" -Token $rwToken -Body @{
    schemas = @("urn:ietf:params:scim:api:messages:2.0:PatchOp")
    Operations = @(
        @{ op = "remove"; path = "members[value eq `"$userId`"]" }
    )
}
Assert-Eq $rmMember.Status 200 "Remove member PATCH status"
Assert-Eq $rmMember.Body.members.Count 0 "Group member count after remove"
Write-Host "[PASS] 6. Mover (Entra Replace + Okta filtered member remove)"

# 7. Leaver: deactivate -> re-enable -> soft-delete -> 404
$leaver = Invoke-ScimRequest -Method PATCH -Url "$BaseUrl/scim/v2/Users/$userId" -Token $rwToken -Body @{
    schemas = @("urn:ietf:params:scim:api:messages:2.0:PatchOp")
    Operations = @(
        @{ op = "Replace"; path = "active"; value = "False" }
    )
}
Assert-Eq $leaver.Status 200 "Leaver deactivate status"
Assert-Eq $leaver.Body.active $false "User active=false after deprovision"

$rehire = Invoke-ScimRequest -Method PATCH -Url "$BaseUrl/scim/v2/Users/$userId" -Token $rwToken -Body @{
    schemas = @("urn:ietf:params:scim:api:messages:2.0:PatchOp")
    Operations = @(
        @{ op = "replace"; value = @{ active = $true } }
    )
}
Assert-Eq $rehire.Status 200 "Re-enable status"
Assert-Eq $rehire.Body.active $true "User active=true after re-enable"

$delUser = Invoke-ScimRequest -Method DELETE -Url "$BaseUrl/scim/v2/Users/$userId" -Token $rwToken
Assert-Eq $delUser.Status 204 "Delete user status"

$goneUser = Invoke-ScimRequest -Method GET -Url "$BaseUrl/scim/v2/Users/$userId" -Token $readToken
Assert-Eq $goneUser.Status 404 "Deleted user must return 404"

$delGroup = Invoke-ScimRequest -Method DELETE -Url "$BaseUrl/scim/v2/Groups/$groupId" -Token $rwToken
Assert-Eq $delGroup.Status 204 "Delete group status"

Write-Host "[PASS] 7. Leaver (deactivate, re-enable, DELETE 204, 404 verify, group cleanup)"
Write-Host "=== ALL SCIM 2.0 DRILL CHECKS PASSED ==="
