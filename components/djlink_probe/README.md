# djlink_probe

GPIO立上り時刻捕捉、GPTimerによる初期120 BPM/可変40〜230 BPM・3 ms幅の出力、専用loggerとdrop統計を実装。
拍対応付け・位相統計はtools/analyze_phase.pyで後処理する。生ログ形式は measurements。
ISR経路と後段集計を分離する。実OUT時刻と予約時刻を区別する。
P2 Step 3でMaster固定格子、Slave beat_sync task、fall時の将来予約採用・基準周期追従を追加。
clock/Beat失効時も自律継続。P2 Step 4の次予約の1拍先への位相slew/lockedは条件付き実機受入済み。
probe_link/beatはtransportからの世代公開/値コピーだけを行う。GPIOとtimerはprobeのみが所有する。
追加beat v1/state v2/statsは Beat Sync v3 を参照。

## P3 Step 4b physical grid

4bで可変Tempoを接続し、P3を条件付き実機受入。現行契約 §10 / P4引継ぎ。
Masterは絶対有理grid、Slaveは新anchor後のQ16周期。最後の周期でholdoverし、予約rise/fallを取消さない。
実beatはv2（末尾BPM）、state v2のepochも実値。grid_appliedはDeckの論理appliedと別の物理証拠。

SDK非依存のdjlink_probe_gridはprepare/arm/commitの単一slot。callerがsession/generationとclock写像を検証する。
prepareは予定/周期を検査し、同一再送は元の期限・周期を保持。不同の未完了予約は上書きしない。
plan_validのchecked演算はmux外、reserve_validatedは検証済みの同じ不変planにだけ使う。
実adapterはcounter mux内で世代と既予約riseを再取得し、validated予約と値コピーのみ実行する。
armはfallから未予約の次riseを採用する。新周期は実riseのcommit成功後に反映する。
arm後invalidateは予約pulseを取消さず、commitを不採用にして旧周期を保つ。再準備はそのpulse後。
最小rise間隔250100 us、target/期限・世代・5 ms遅延許容をcommitで再検査する。
Master確定gridはローカル時計で保持。Slave期限は元のstage時点から延長しない。

stage_gridはBPM/epochが同じ通常Deck操作では予約を増やさない。
reset/currentによるgrid再取得ではeffective以降の最初の整数拍へ予約する。
grid_readyは実grid一致、またはcurrent再取得の最初の未来pulseが既にarm済みかを返す。
Deck taskの物理確認失敗時は再取得/新sessionへ移り、旧Tempoを再実行しない。
GPIO/timer/slotはprobe専有。同期器そのものをISRから変更せず、counter muxの実rise情報をtaskが読む。
予約コアはtests/probe_grid_test.c、実clock contextとの照合はtests/deck_context_test.c。
SDKの割込み競合・精度・新stack余裕はユーザー更新後の実機確認を要する。
