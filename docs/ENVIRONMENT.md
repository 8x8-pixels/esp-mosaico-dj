# Development environment

ESP-Mosaico（ESP32-S31）向け。ESP-IDFは次のcheckoutに固定する。

| 項目 | 値 |
|---|---|
| ESP-IDF | `C:\Espressif\frameworks\esp-idf-mosaico` |
| SDK commit | `26dd2948925d44f41e3bb614fb044b7a0839a242`（v6.2.0、S31はpreview target） |
| Mosaico BSP | `C:\Espressif\frameworks\esp-mosaico-bsp` |
| BSP commit | `a4bfb426afcf2911c01fdd9b6d6f024019f00f8f`（esp-mosaico-bsp 0.2.0） |
| Python環境 | `%USERPROFILE%\.espressif\python_env\idf6.2_mosaico_py3.10_env`（Python 3.10.11） |
| RISC-V compiler | riscv32-esp-elf-gcc 16.1.0（esp-16.1.0_20260609） |
| CMake / Ninja | 4.0.3 / 1.12.1（ESP-IDF管理版） |

パスが異なる環境では `scripts/build.ps1` の `$idfPath` と `$pythonPath` を変更する。
build入口はSDKのcommit不一致とtracked変更を検出すると停止する。

## 起動条件

`scripts/build.ps1` は次の手順で環境を整える。

1. 専用Pythonで `tools/idf_tools.py export --format key-value` を実行し、環境変数を取り込む。
2. `IDF_PYTHON_ENV_PATH` を専用venvに設定する。
3. `MSYSTEM` を除去し、`PYTHONUTF8=1`、target `esp32s31`、`idf.py --preview` を使う。

システムのCMakeは使わず、ESP-IDF管理版を使う。

## ハードウェア構成

- Mosaicoの表示: BSPのpin表と480×480パネル初期化値を参照して実装（Apache-2.0）。BSPの全体初期化は呼ばない。
- 固定したmanaged component: CO5300 2.2.0、CST9220 0.1.1、LVGL 9.5.0、esp_audio_codec 2.6.2。
  各パッケージ同梱のライセンスに従う。
- PSRAM: octal、200 MHz、XIPなし、caps allocator、boot memtestを有効にする。
  PSRAMが見つからなくても起動は続けるが、MP3再生は開始しない。
- 確認済みの個体: flash 16 MB、PSRAM 16 MB。
