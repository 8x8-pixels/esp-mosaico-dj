# sync_probe

P0–P2の両ボード共通ESP-IDFアプリ。120 BPM GPIOパルスと入力捕捉、heartbeat、最小BLE handshakeを実装。
BLE接続、RTT/Clock推定、ローカル拍生成、相互GPIO計測、非同期ログを段階追加する。
構成の組立のみを所有し、共通演算はcomponentsへ分離する。
