# ライブラリ準備と保存索引

曲を高速にLOADするため、起動時（GUI表示後）とUSB MSCからの復帰時に全MP3のフレーム索引を準備し、
内蔵NANDに保存する。準備が終わるまでLOADはできない。

## 流れ

1. GUIを表示した後、loaderが準備ジョブを1件起動する（UNPREPARED → PREPARING → READY / FAILED）。
2. 対象は、catalogが再生対象として採用しているMP3。
3. 変更があった曲・まだ検証していない曲だけ索引を生成し、全フレームを検証する。
4. 保存が終わったら先頭の曲をPauseでLOADする。
5. 失敗したら準備画面でRETRYするか、USBで曲を入れ替えて復旧する。失敗した曲を黙って除外することはない。

MSCから戻ったときは、回収 → catalog再構築 → 準備 → 初回LOAD → Deck の順に進む。

## 保存形式

- 保存先: NAND FATの `/dj/.mosaico/index/`。音源やPIONEER配下には書き込まない。
- 索引: `DJMP3I01` version 1（64-byte header、frames+1個のLE32 offset、header/table CRC、MP3全体のCRC）。
  ID3/Xing/Infoの除外規則はPC用の索引生成ツールと同じで、出力はbyte単位で一致する。
- ファイル名: 正規化した相対UTF-8パスのSHA-256 hex + 世代番号。
- `manifest.json`（version 1、canonical JSON）
  - 全体: `version`, `generator_version`, `generation`, `tracks`
  - 各曲: `path`, `file_bytes`, `file_crc32`, `mtime`, `index_file`, `index_bytes`, `index_sha256`
  - 上限: 1024曲、manifest 1 MiB、パス256 byte

## 再利用の判定

NVSの `djlink_lib` / `trust_v1` に信頼情報（48 byte: version、CLEAN/DIRTY、generation、manifestのSHA-256）を保存する。

| 状況 | 処理 |
|---|---|
| CLEANで、manifestと世代が一致 | 全索引のdigestと形式を検査する。MP3本体は読み直さない |
| 新しい曲、サイズ変更、索引の欠落や破損 | その曲を走査して索引を再生成する |
| DIRTY、初回、不一致、信頼情報なし | 全曲の内容CRCを照合し、変わった曲だけ再生成する |
| 削除された曲 | manifestから外し、参照されなくなった索引を回収する |

USB MSCでNANDを書込み可能にする前、format utilityがNANDに書き込む前、準備でRW操作をする前には、
必ずDIRTYをcommitする。NANDを外部から直接書き換えた場合は、NVSの信頼情報を消して準備をやり直させる。

## 保存手順

1. USBとaudioを止め、すべてのファイルを閉じてから、FATをRWで再マウントする。
2. 索引とmanifestは一時ファイルに書き、読み戻して検証してから完成名へrenameする。
3. unmount → sync → ROで再マウントし、もう一度検証する。
4. 最後にNVSをCLEANにcommitする。

途中で電源が切れたり失敗したりした場合はDIRTYのまま残り、次回は内容照合から復旧する。

## LOAD

- LOADは管理索引だけを読む（サイズ・SHA-256・形式を検査し、MP3本体のCRC走査はしない）。
- RAM上のtoken（generation、file_bytes、パスのSHA-256、索引のSHA-256）で世代が一致しているかを確認する。
  workerが再openするときも、同じ索引を共有する。
- 索引の欠落・破損・世代不一致を見つけたらREADYを取り消し、FAILED画面に戻る。
  遅い従来の経路へ黙って切り替えることはしない。
