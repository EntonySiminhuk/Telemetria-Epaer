@echo off
rem Ponte do receptor LoRa para a AWS: dois cliques e ligue o receptor no USB.
rem Acha a porta COM sozinha, publica no IoT Core e, sem internet, guarda os pacotes
rem em dados_ponte\pendentes.jsonl para enviar quando a conexao voltar.
rem Com o certificado do AWS IoT em certificados\ envia por MQTT, sem login.
title Ponte do receptor - Telemetria Epaer
cd /d "%~dp0"

where uv >nul 2>nul
if errorlevel 1 (
    echo O "uv" nao esta instalado. Instale com:
    echo   powershell -ExecutionPolicy ByPass -c "irm https://astral.sh/uv/install.ps1 | iex"
    echo e abra este arquivo de novo.
    pause
    exit /b 1
)

rem Com certificado nao precisa do login da AWS CLI
if exist "certificados\*private*" goto rodar

where aws >nul 2>nul
if errorlevel 1 (
    echo [aviso] Sem certificado em certificados\ e sem AWS CLI: os pacotes vao ficar
    echo         guardados no disco ate um dos dois ser configurado.
    goto rodar
)
aws sts get-caller-identity --profile utfpr-projeto >nul 2>nul
if errorlevel 1 (
    echo Login da AWS vencido ou ausente. Abrindo o login no navegador...
    aws login --profile utfpr-projeto
)

:rodar
uv run nuvem\ponte_serial.py %*
echo.
pause
