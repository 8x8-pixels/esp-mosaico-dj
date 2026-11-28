# Audio output platform adapter

P4 Mosaico External PCM5102A向けI2S0 TX adapter。48 kHz/16-bit/stereo、
MCLK54/BCLK37/WS49/DATA52、DMA 4×256、PA GPIO45 off。

`app_main`から起動する。
writer taskではログを出さず、別logger taskがwrite error、short write、transition/resync、
最大write時間、stack余裕を5秒周期で出す。埋め込みP4 WAV、timeline、Deck adapterを接続済み。
sample clock実測補正、underrun callbackは未実装。
P5-CでOnboard ES8311 backendとSettingsの非永続出力選択を追加した。
I2C0はGUIの既存busを借用し、48 kHz/16-bit/stereo、初期音量60で開く。
切替はloaderがlifecycle mutex下でaudio taskをblock境界にparkし、I2S/codecを再構成する。
source/tempo/Pauseを保持するが、切替中の無音とDMA primingを伴う。実機受入は未実施。

P5 Step 4a smoke用に`djlink_audio_output_start_external_stream(path)`を持つ。mount済みFatFSの
48 kHz/stereo PCM 16/24-bit WAVをreader task（core 0、priority 5）が2048 frame単位で読み、
24-bitは上位16 bitへ切捨ててSPSC ring（16384 frames、64 KB）へ書く。audio taskはringから読むだけで
file I/Oを行わず、ring半分のprefill後に再生し、不足分は無音で埋めてunderrunとして数える。
Deck timeline/Beat同期は使わず先頭から等速再生し、EOFでdata先頭へ戻る。
