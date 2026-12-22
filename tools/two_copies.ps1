# Start two fake-headset copies of Lone Echo that talk to each other over localhost.
# 20 fps and reduced resolution: two copies at 30 fps crashed the GPU on this PC.
$env:LONEECHO_FAKEHMD_PPT = "250"
$tools = "$PSScriptRoot"
Set-Location $tools
$env:LONEECHO_MP_HOST = "1"; $env:LONEECHO_MP_NAME = "A"; $env:LONEECHO_MP_PORT = "6800"; $env:LONEECHO_MP_PEER = "127.0.0.1:6801"
python -I boot_story.py 47800 20 --release
$env:BOOT_MENU_WAIT = "25"; $env:LONEECHO_MP_HOST = "0"; $env:LONEECHO_MP_NAME = "B"; $env:LONEECHO_MP_PORT = "6801"; $env:LONEECHO_MP_PEER = "127.0.0.1:6800"
python -I boot_story.py 47801 20 --release
