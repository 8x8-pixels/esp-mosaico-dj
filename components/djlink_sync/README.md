# djlink_sync

SDK非依存・caller所有・非スレッドセーフ。P2契約 と
P3 Deck契約 を参照。

## Existing API ownership

task/transport/timerアダプタはprobe/transport側。現行wire v4/capabilities15。
P2の固定120 BPM・phase slew/lockedとP3の4b Tempo切替は条件付き実機受入済み。
定量結果・未検証事項はP4引継ぎを参照。

- `beat_grid/next/project`は従来固定120 BPMのchecked将来拍とclock逆変換・期限を生成。
- `beat_encode/decode`はSTATE/INVALIDATE。codecで受理できる値とruntimeの採用可能gridは別。
- `reset`は起動時初期化。稼働中の世代変更は`bind_session`で周期/物理riseを保持し、拍対応とstageを破棄。
- `receive/tick`はcallerがconnection/generationを照合してから同一ownerで呼ぶ。時刻はSlave単調時計。
- `acquire/target/follow`は将来候補・提案周期を返すだけでtimer/GPIOを操作しない。
- `correction`は同じ未来拍でも再計算できる副作用なしAPI。`follow`は連続する異なる未来indexごとに一度lockedを評価。
- `commit`は実riseと実採用周期を記録。提案だけではholdover周期を書き換えない。
- `beat_advance`はQ16端数を繰越す。重複index/250 ms未満の実riseを`commit`で拒否する。

reset以外は初期化後に使い、イベントがなくてもtickを周期実行する。失敗時は出力引数を使わない。
発火時の世代/期限/過去予約はadapterが再検証する。acquire探索は8候補まで。
skip/取得gapは別途記録。tests/sync_test.cのホスト回帰と実GATT/ISR/task精度は別の証拠とする。

## Step 4b common APIs

- `djlink_beat_project_grid`はMaster clock ownerからのみ呼ぶ。snapshotのepoch/BPMと有理絶対gridを
  `djlink_deck_projection_target`で選択し、40〜230 BPM・100 ms先〜最大2秒horizonを扱う。
  freshness/品質・Master/Slave双方の短い期限を守り、推定の期限を延長しない。
  時刻差は整数で保持し、浮動小数はclock rateの周期変換に限定する。
- `djlink_sync_stage_grid`は検証済みprevious/nextのTempo変更専用。sessionは接続世代の代用ではない。
  callerはローカルgeneration・clock source・時刻写像を照合し、snapshotと同じ値を渡す。
  旧grid整数拍、revision/epoch+1、異なる有効BPM、100 ms以上先、既予約riseより先を検査する。
  `armed_local_us`はcallerが物理予約ownerから取得する。0で予約を隠して安全扱いしない。
  受信済みprojectionがあれば短い期限へ制限。同じstageの再送は元の期限を延長しない。
  current再同期・session resetのgrid採用は本APIの対象外で、今後のadapter実装に残す。
- `djlink_sync_commit_grid`は実riseの証拠を受け取った同期器の単一ownerが呼ぶ。
  対応session/index・時刻・元の期限・5 msの遅延許容・250100 us最小間隔を再検査する。
  早過ぎはstageを保持、期限切れ/遅延超過は取消す。成功は一度だけ。
  実rise時刻より後のtickを処理済みなら拒否するので、callerは物理イベントを後続tickより先に処理する。
  新epochを明示採用した後、旧projectionを破棄しlockedを解除、新しいprojectionを待つ。
  これはGPIO発火や物理予約の成功を発生させるAPIではない。実周期は別のcommitで記録する。
- `receive`はcodecが許すBPM/epochと、同期器が採用済みのgridを別に検査する。
  future/unknown epoch、別BPM、逆行index・旧seq/modelは拒否し、受信だけでstage/commitしない。
  明示gridでは固定anchorから有理時刻を再計算し、projection同士の丸め誤差を累積しない。
  invalidation・session bind・時計逆行・元の期限到達は未commit stageを取消す。

4bのMaster clock ownerはproject_gridを使用する。実IRQの物理stage/arm/commitは
[probeの独立slot](../djlink_probe/README.md) が担当し、実riseの値コピーを受けてsync taskがgridを採用する。
上のsync_stage_grid/commit_gridはSDK非依存の共通検証APIで、実ISRから共有syncインスタンスへ呼ばない。
clock写像cacheは未知epochでも境界/鮮度を検証して回復に使えるが、phase/period採用とは分離する。
capability15で旧4aとの混在を拒否。Tempo consoleを接続したが、可変Tempo実GPIOは未検証。
