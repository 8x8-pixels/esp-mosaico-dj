# djlink_clock

SDK非依存のoffset/drift推定、1秒最小RTT/128秒窓、MAD残差除外、品質判定と原点付き時刻変換を実装。
caller所有、動的確保なし。同じownerで直列利用する。
正本: CLOCK_ESTIMATOR。ホストテスト済み、実機精度は未検証。
