# Publica a pasta dashboard/ no AWS Amplify Hosting (app epaer-dashboard, us-east-2).
#
# Uso (PowerShell, na pasta raiz do repositorio, com o login da AWS CLI feito):
#     .\nuvem\publicar_dashboard.ps1
#
# Se o PowerShell recusar rodar scripts, use:
#     powershell -ExecutionPolicy Bypass -File .\nuvem\publicar_dashboard.ps1
#
# O que faz:
#   1. Monta um .zip so com os arquivos da pagina (index.html, estilo.css, js/).
#   2. Reaplica os cabecalhos de nuvem/amplify-cabecalhos.yml no app.
#   3. Cria uma implantacao no Amplify, envia o .zip e espera terminar.

param(
    [string]$AppId = "dw0xmioifo49q",
    [string]$Branch = "main",
    [string]$Perfil = "utfpr-projeto",
    [string]$Regiao = "us-east-2"
)

$ErrorActionPreference = "Stop"
$raiz = Split-Path -Parent $PSScriptRoot
$pasta = Join-Path $raiz "dashboard"
$zip = Join-Path ([IO.Path]::GetTempPath()) "epaer-dashboard.zip"
$opcoes = @("--profile", $Perfil, "--region", $Regiao)

# A AWS CLI imprime textos com acento: sem isto o Windows quebra com "charmap codec"
$env:PYTHONUTF8 = "1"

function Invoke-Aws {
    $saida = & aws @args 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "Falha no comando 'aws $($args -join ' ')':`n$saida`nSe for erro de credencial, rode: aws login --profile $Perfil"
    }
    return $saida
}

Write-Host "1/4 Montando o pacote com os arquivos da pagina..."
if (Test-Path $zip) { Remove-Item $zip }
# tar do Windows (bsdtar) grava os caminhos com "/", como o Amplify espera.
# O Compress-Archive do PowerShell 5 grava com "\" e quebra a pasta js/.
tar -a -c -f $zip -C $pasta index.html estilo.css js
if ($LASTEXITCODE -ne 0) { throw "Nao foi possivel criar o .zip" }

Write-Host "2/4 Aplicando os cabecalhos (cache e seguranca)..."
$cabecalhos = Get-Content (Join-Path $PSScriptRoot "amplify-cabecalhos.yml") -Raw
Invoke-Aws amplify update-app --app-id $AppId --custom-headers $cabecalhos @opcoes --query "app.appId" --output text | Out-Null

Write-Host "3/4 Enviando o pacote..."
$implantacao = Invoke-Aws amplify create-deployment --app-id $AppId --branch-name $Branch @opcoes --output json | ConvertFrom-Json
curl.exe --fail --silent --show-error -T $zip $implantacao.zipUploadUrl
if ($LASTEXITCODE -ne 0) { throw "Falha ao enviar o .zip para o Amplify" }
Invoke-Aws amplify start-deployment --app-id $AppId --branch-name $Branch --job-id $implantacao.jobId @opcoes --query "jobSummary.status" --output text | Out-Null

Write-Host "4/4 Aguardando o Amplify publicar (job $($implantacao.jobId))..."
do {
    Start-Sleep -Seconds 3
    $status = Invoke-Aws amplify get-job --app-id $AppId --branch-name $Branch --job-id $implantacao.jobId @opcoes --query "job.summary.status" --output text
    Write-Host "    $status"
} while ($status -in @("PENDING", "PROVISIONING", "RUNNING"))

Remove-Item $zip -ErrorAction SilentlyContinue
if ($status -ne "SUCCEED") {
    throw "A publicacao terminou com status $status. Veja no console: Amplify > epaer-dashboard > $Branch."
}
Write-Host ""
Write-Host "Publicado: https://$Branch.$AppId.amplifyapp.com"
