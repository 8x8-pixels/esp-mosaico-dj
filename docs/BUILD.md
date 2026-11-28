# Build

環境の前提は [ENVIRONMENT](ENVIRONMENT.md) を参照。アプリのルートは `apps/sync_probe/`、
Windows PowerShellから実行する。

## ビルド

```powershell
.\scripts\build.ps1                      # 既定: Mosaico
.\scripts\build_mosaico.ps1
```

| 出力先 | 内容 |
|---|---|
| `build/mosaico/` | Mosaico |

成果物は `djlink_sync_probe.bin`、`bootloader/bootloader.bin`、`partition_table/partition-table.bin` と
flash引数（`flash_args` / `flasher_args.json`）。

- 設定は `boards/<board>/sdkconfig*.defaults` とアプリ直下のdefaultsで管理する。
  生成された `sdkconfig` はdefaultsの内容のhashごとに分かれる。menuconfigで手編集しない。
- 依存componentは生成される `dependencies.lock` で固定する。

### オプション

| オプション | 内容 |
|---|---|
| `-LoadDiagnostics` | 曲LOADの区間診断ログを有効にする |
| `-GuiCostSampling` | GUI描画コストのサンプリング（`diag cpu`）を有効にする |
| `-SyncFixedRate` | SYNCの固定rate実験版 |

## 書込み

```powershell
.\scripts\flash_mosaico.ps1 -Port COM4
```

bootloader・partition table・appをまとめて書き込む。Mosaicoのpartitionはfactory 8 MiB
（[partitions.csv](../boards/mosaico/partitions.csv)）。app binだけ書き込むと古いpartition tableが残るので、
必ず一式を書き込む。

BLEで同期する2台には同じファームを書き込む。版の違う相手とは接続できない。

## 内蔵NANDの初回フォーマット

```powershell
.\scripts\build_mosaico_storage_format.ps1
.\scripts\flash_mosaico_storage_format.ps1 -ConfirmErase
```

マウントに失敗すると内蔵NAND全体をDhara + FatFSで初期化する、破壊的な専用ファームウェア。
完了したら通常のビルドと書込みに戻す。

## 起動

- 入力がなければGUIで起動する（先頭のMP3をPauseでLOAD）。
- 起動直後5秒間のUART入力で起動モードを選べる: `m`=USB MSC、`s`=WAV、`p`=MP3、`g`=GUI、`d`=旧DJ probe。
- SETTINGSからMSC MODEへ入り、PCで取り外した後に COMMIT & RETURN TO DECK でDeckに戻る。

## 構成メモ

- Mosaico: NimBLE、USB MSC（esp_tinyusb 3.0.0）、内蔵NAND（spi_nand_flash 1.4.4）、PSRAM、MP3（esp_audio_codec）。
- 日本語フォントはNoto Sans JP Medium 20 px。生成済みのCを同梱しているので、通常のビルドにNode/npmは不要。
  再生成の手順は [assets/fonts/noto-sans-jp/README.md](../assets/fonts/noto-sans-jp/README.md) を参照。
- GUI描画のhot pathは `components/djlink_gui/gui_hotpath.lf` で内部SRAMに配置する。
