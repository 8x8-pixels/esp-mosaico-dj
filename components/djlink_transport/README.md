# djlink_transport

BLE discovery、GATT v4 HELLO/SESSION（capabilities7）、MTU128/必須123、時刻交換とBeat/Deck Controlを実装。
wire codec/観測検証はdjlink_common、loggerと時刻交換状態はdjlink_time_linkへ分離。
NimBLE依存をこの境界へ隔離する。
djlink_beat_linkはloggerのprojection→長さ1 mailbox→NPL host eventでBeat STATE/INVALIDATEを送る。
250 ms calloutが期限再評価を補助する。Slaveは検証済みframeをprobe所有sync taskへ渡す。
djlink_deck_linkは単一ownerのDeck task、console RX、16件RX/TX queueとclock query/replyを管理する。
clock owner=time_loggerから期限付きcontextを取得し、esp_timer通知で将来のPlay/Pauseを論理適用。
CoreBoard上UUID6はWNRでMaster状態を受け、NotifyでSlave要求/ACKを返す。両CCCD購読がready条件。
GPIOはPauseでも継続。Tempo/Cue等はStep 4まで実行しない。
time sampleログのv2はCSV schemaでありwire version4と別。実機受入はユーザーの両側更新後に行う。
