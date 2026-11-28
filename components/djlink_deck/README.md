# Deck common logic (P3 Step 2)

SDK非依存、固定容量、caller所有・非スレッドセーフ。Deck State v4契約。
P3 Step 1〜6を条件付き受入。4b Tempo/物理予約とStep 5定量を確認、現行wire v4/capabilities15。
実測・未検証事項と次工程の利用契約はP4引継ぎ。
旧capabilities7とは混在不可。実機受入条件はDeck契約§10を参照。

`reject_staged`はACCEPTEDを外へ公開する前の物理準備失敗専用。同じ履歴へTOO_LATEを保存しpendingを取消す。
公開後の失敗をこのAPIで書き換えない。世代切替/再同期で処理する。
clock写像は音楽epoch/BPMと独立に検証する。未知epochのclock cache利用はgrid採用の許可ではない。

## API ownership / sequencing

- `encode/decode`は予定v4のBeat/Invalidate/Request/Snapshot/Result/ACK専用。
  HELLO/Clock/GATTもStep 3でv4へ切替。decodeは成功時だけ出力を書き換える。
- `period`はBPM milli、drift **ppb**（±500000=±500 ppm）、slew整数us（±1000）。
  Q16周期を1回丸めで算出。float/128-bit型に依存しない。
- `grid_at/next`は有理周期から絶対拍時刻を丸める。整数周期の単純加算はしない。
  `transition_at`は旧gridと新epochの共有anchorを検証し、同じindexに1つの予定時刻を返す。
- `projection_target`は100 ms以上先の次拍を最大2秒horizon内・clock期限未満で選ぶ。
  40 BPMの1.5秒周期に対応。clock期限を延ばすfallbackはない。
- `position`はMaster時間軸でQ32.32位置を評価。anchor生成で下位1 LSB未満を切捨てる。
  同revisionの再anchor検証ではplaying位置のみ1 LSB差を許容し、Cue/paused位置は完全一致。
- `effective`で候補Master時刻を求め、clock ownerがSlaveへ逆変換する。
  callerは`context`に同じ候補・変換先・両時計の期限/現在時刻・予約済みrise・世代を明示し、
  `request/reset_plan/current`へ渡す。候補不一致・期限不足・予約取消しが必要なら確定しない。
  generationは各ボード固有の接続世代で、Master/Slaveの数値一致は要求しない。
  自ボードの予約済みriseは対応するmaster/slave欄へ入れる。非所有側の欄は0とし、他時計のtickを混ぜない。
- `context`は信頼するadapter入力。共通処理自身はclock品質や逆変換の正しさを生成/検証できない。
  clock ownerによる世代/品質/捕捉境界の検証と値コピーが必要。ISRから推定器を呼ばない。
- coordinator初期化後は`reset_plan`→ローカル`apply`とpeerのapplied ACKを経て操作可能。
  accepted時のstagedを配信する。RESULT再送とSNAPSHOT再配信はadapterの責務。
  原子的同時適用は保証しない。coordinatorの`apply`は確定anchorの論理状態反映でGPIOを操作しない。
- followerは`stage`→期限/世代を毎回与えて`apply`。100 ms先行guard、期限等号を拒否。
  stage時の期限も保持し、新clockの期限延長で旧stageを復活させない。
  予定時刻から5000 us超の遅延はstage破棄・resync_required。
  同一snapshot再送は既存staged/appliedへのACKであり、操作を再実行しない。
- `current`は同revisionを未来へ再anchorする再同期用。新currentのACKまで後続操作はbusy。
  古いapplied時刻のACKを新しいcurrentへのACKと誤認しない。
- `disconnect`は未実行stageを破棄しactiveを保持。`bind`は新session/generationへ履歴/seqを初期化し、
  activeの自律状態/gridを保持。新sessionの`reset_plan`で未来境界に120 BPM/pausedを予約する。
  `init`は起動時専用。稼働中に呼んで拍原点を巻き戻さない。

## Step 3 adapters / remaining integration

console parser、送信再試行、GATT/CCCD/接続世代、task/queue、snapshot転送をStep 3で追加。
`djlink_deck_clock.h`のMaster context生成はtime_loggerのみで呼ぶ。Slave contextは受理済みprojectionから生成する。
期限端点はto_slaveの外挿上限を越えて変換せず、現在時刻の逆変換＋残り期限を短いSlave制限へcapする。
新sessionはbindで未実行stageを破棄し、120 BPMの未来境界でreset同期。
通常Play/Pauseの実機結果と残る拒否/即応性制約は実測記録を参照。
Tempo/epochのtimer切替・Cue/Quantize/leaderの実機操作は未接続。
`rise_safe`は純粋な予約ガードで、割込み競合・物理的な二重発火防止を実機検証したものではない。
timer ownerは実採用時の時刻・世代・既存予約を再検証する必要がある。

## P4 application adapter

`djlink_deck_app.h`はSDK非依存の値コピー契約を定義する。公開viewはsession/generation、
active snapshot、future staged snapshotとlocal effective time、同期状態、publish sequence/time、
queue drop・late・resync counterを含む。requestはPlay/Pause/Cue/Quantize/Tempo/Masterを検証し、
deck taskがrequest sequenceとactive revisionを付与する。

runtime APIは`djlink_transport.h`の`djlink_deck_link_app_view/request/result`。
request/result queueは各4件で非blocking。queue fullはfalseとdrop counter、受理後の結果はtoken付きで返す。
Mosaico Clock Master/Deck A向けの初期契約であり、audio/ISR callbackからcoordinatorやclock estimatorを直接触らない。
