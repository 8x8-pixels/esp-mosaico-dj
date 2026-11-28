# ESP Mosaico DJ

<img width="2174" height="1631" alt="image" src="https://github.com/user-attachments/assets/0a29aa12-1a16-4536-9926-cd4e63b89db3" />


ESP-Mosaico（ESP32-S31）で動く、組込みDJ Deckアプリ。
BLEを使って複数Deck間で時刻とBeatを同期する。

## Layout

| Path | 内容 |
|------|------|
| `apps/sync_probe/` | ESP-IDFアプリ本体 |
| `components/` | 共通コンポーネント（audio, clock, deck, gui, rekordbox, storage, sync, transport など） |
| `boards/` | ボード別の `sdkconfig.defaults` とパーティション |
| `assets/fonts/` | 同梱フォント（Noto Sans JP, OFL） |
| `tools/fonts/` | フォント生成ツール |
| `scripts/` | build / flash スクリプト（PowerShell） |
| `docs/` | 環境構築・ビルド・ライブラリ準備の資料 |

## Build

環境構築は [docs/ENVIRONMENT.md](docs/ENVIRONMENT.md)、ビルドの詳細は [docs/BUILD.md](docs/BUILD.md) を参照。

```powershell
.\scripts\build_mosaico.ps1
.\scripts\flash_mosaico.ps1
```

`scripts/build.ps1` は SDK のパスと commit を固定して検証する。自分の環境に合わせて `$idfPath` などを調整すること。

楽曲ライブラリの準備は [docs/LIBRARY_PREPARATION.md](docs/LIBRARY_PREPARATION.md) を参照。

## License

[Apache License 2.0](LICENSE)

同梱物のうち次は個別のライセンスに従う。

- `assets/fonts/noto-sans-jp/`: SIL Open Font License 1.1（[OFL.txt](assets/fonts/noto-sans-jp/OFL.txt)）
- `components/djlink_rekordbox/`: MIT（[LICENSE](components/djlink_rekordbox/LICENSE)）。rekordbox の PDB/ANLZ パーサーは [Pajoniiir](https://github.com/dvucinozd/Pajoniiir) からの移植
